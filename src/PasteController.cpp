#include "ClipSoul/PasteController.h"

#include "ClipSoul/ClipboardMonitor.h"
#include "ClipSoul/Hotkey.h"
#include "ClipSoul/PasteModel.h"
#include "ClipSoul/TextUtil.h"

#include <filesystem>
#include <fstream>
#include <shlobj_core.h>
#include <shellapi.h>
#include <system_error>
#include <vector>

namespace ClipSoul {
namespace {

// Upper bound for a cached image payload. Anything larger is a corrupt or hostile cache file, and
// reading it would only throw bad_alloc on the UI thread.
constexpr size_t kMaxPayloadBytes = 256u * 1024u * 1024u;

HGLOBAL AllocMoveableBytes(const void* data, size_t size) {
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!handle) {
        return nullptr;
    }
    void* target = GlobalLock(handle);
    if (!target) {
        GlobalFree(handle);
        return nullptr;
    }
    memcpy(target, data, size);
    GlobalUnlock(handle);
    return handle;
}

HGLOBAL AllocWideText(std::wstring_view text) {
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!handle) {
        return nullptr;
    }
    auto* target = static_cast<wchar_t*>(GlobalLock(handle));
    if (!target) {
        GlobalFree(handle);
        return nullptr;
    }
    memcpy(target, text.data(), text.size() * sizeof(wchar_t));
    target[text.size()] = L'\0';
    GlobalUnlock(handle);
    return handle;
}

// The clipboard may be briefly held by another process (source app, other clipboard tools,
// remote desktop...). Retry a few times instead of failing the paste immediately.
bool OpenClipboardWithRetry(HWND owner) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            return true;
        }
        Sleep(10);
    }
    return false;
}

} // namespace

PasteController::PasteController(ClipboardMonitor& monitor) : monitor_(monitor) {}

bool PasteController::RestoreToClipboard(const HistoryItem& item, HWND owner) {
    return RestoreToClipboard(item, owner, nullptr);
}

bool PasteController::RestoreToClipboard(
    const HistoryItem& item, HWND owner,
    const std::function<std::optional<HistoryItem>(int64_t)>& load_full_item) {
    // 列表查询不再带 html 列；真正粘贴 HTML 时才把这一行完整读出来。
    std::optional<HistoryItem> full_item;
    if (item.kind == ClipboardKind::Html && item.html.empty() && load_full_item) {
        full_item = load_full_item(item.id);
    }
    const HistoryItem& source = full_item && !full_item->html.empty() ? *full_item : item;

    if (!OpenClipboardWithRetry(owner)) {
        return false;
    }

    EmptyClipboard();
    bool ok = false;
    switch (source.kind) {
    case ClipboardKind::Text:
    case ClipboardKind::Html:
    case ClipboardKind::Link:
        ok = SetText(source);
        break;
    case ClipboardKind::Files:
        ok = SetFiles(source);
        break;
    case ClipboardKind::Image:
        ok = SetImage(source);
        break;
    }
    CloseClipboard();
    monitor_.RecordSelfWrite({source.content_hash});
    return ok;
}

bool PasteController::RestoreMultipleToClipboard(const std::vector<HistoryItem>& items, HWND owner) {
    if (items.empty()) {
        return false;
    }

    if (!OpenClipboardWithRetry(owner)) {
        return false;
    }

    EmptyClipboard();
    const auto payload = BuildMultiPastePayload(items);
    bool ok = false;
    if (!payload.text.empty()) {
        ok = SetText(payload.text) || ok;
    }
    if (!payload.files.empty()) {
        ok = SetFiles(payload.files) || ok;
    }
    if (!ok && payload.first_image) {
        ok = SetImage(*payload.first_image);
    }

    CloseClipboard();
    std::vector<std::wstring> hashes;
    hashes.reserve(items.size() + 1);
    for (const auto& item : items) {
        hashes.push_back(item.content_hash);
    }
    if (!payload.text.empty()) {
        hashes.push_back(StableHash(payload.text));
    }
    monitor_.RecordSelfWrite(std::move(hashes));
    return ok;
}

bool PasteController::SendPaste(HWND target) const {
    if (!target || !IsWindow(target)) return false;
    if (ShouldActivatePasteTarget(target, GetForegroundWindow())) {
        SetForegroundWindow(target);
    }
    // SetForegroundWindow commonly fails because of the foreground lock. Injecting Ctrl+V anyway
    // would paste into whatever window happens to be in front, so check where the input will land
    // before sending anything.
    if (GetForegroundWindow() != target) {
        return false;
    }
    std::vector<INPUT> inputs;
    inputs.reserve(16);
    const auto add_key = [&inputs](WORD vk, DWORD flags = 0) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.dwFlags = flags;
        if (vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN)
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        input.ki.dwExtraInfo = kClipSoulInjectedInputExtraInfo;
        inputs.push_back(input);
    };

    // Keep a held Ctrl untouched. Restore the exact side of each released key.
    const bool ctrl_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    constexpr WORD modifiers[] = {VK_LMENU, VK_RMENU, VK_LSHIFT, VK_RSHIFT, VK_LWIN, VK_RWIN};
    for (const WORD vk : modifiers) {
        if (ShouldReleaseModifierForPaste(vk, (GetAsyncKeyState(vk) & 0x8000) != 0)) {
            add_key(vk, KEYEVENTF_KEYUP);
        }
    }
    const size_t released = inputs.size();
    if (!ctrl_down) add_key(VK_CONTROL);
    add_key('V');
    add_key('V', KEYEVENTF_KEYUP);
    if (!ctrl_down) add_key(VK_CONTROL, KEYEVENTF_KEYUP);
    const size_t restore_start = inputs.size();
    for (size_t i = 0; i < released; ++i) {
        add_key(inputs[i].ki.wVk);
    }

    const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    if (sent == inputs.size()) return true;
    if (!sent) return false;
    // Only undo keys actually changed by a partially delivered batch.
    const size_t v_down = released + (ctrl_down ? 0 : 1);
    if (sent == v_down + 1) SendInput(1, &inputs[v_down + 1], sizeof(INPUT));
    if (!ctrl_down && sent > released && sent < restore_start)
        SendInput(1, &inputs[restore_start - 1], sizeof(INPUT));
    for (size_t i = 0; i < released && i < sent; ++i) {
        if (restore_start + i >= sent) SendInput(1, &inputs[restore_start + i], sizeof(INPUT));
    }
    return false;
}

bool PasteController::SetText(const HistoryItem& item) const {
    const std::wstring text = !item.text.empty() ? item.text : item.search_text;
    if (!SetText(text)) {
        return false;
    }

    // item.html 只有 Get(id) 才会填充（列表查询为了省内存不再带这列）。
    // 粘贴 HTML 前由调用方补齐，见 EnsureHtmlLoaded()。
    if (item.kind == ClipboardKind::Html && !item.html.empty()) {
        const UINT html_format = RegisterClipboardFormatW(L"HTML Format");
        HGLOBAL html_handle = AllocMoveableBytes(item.html.data(), item.html.size() + 1);
        if (html_handle && !SetClipboardData(html_format, html_handle)) {
            GlobalFree(html_handle);
        }
    }
    return true;
}

bool PasteController::SetText(std::wstring_view text) const {
    HGLOBAL text_handle = AllocWideText(text);
    if (!text_handle) {
        return false;
    }
    if (!SetClipboardData(CF_UNICODETEXT, text_handle)) {
        GlobalFree(text_handle);
        return false;
    }
    return true;
}

bool PasteController::SetFiles(const HistoryItem& item) const {
    return SetFiles(item.files);
}

bool PasteController::SetFiles(const std::vector<std::wstring>& files) const {
    if (files.empty()) {
        return false;
    }
    size_t path_chars = 1;
    for (const auto& file : files) {
        // Guard the running total: DROPFILES offsets are 32-bit and the allocation is bounded by
        // what the clipboard can realistically carry.
        if (file.size() > kMaxPayloadBytes / sizeof(wchar_t) ||
            path_chars > kMaxPayloadBytes / sizeof(wchar_t) - file.size() - 1) {
            return false;
        }
        path_chars += file.size() + 1;
    }
    const size_t bytes = sizeof(DROPFILES) + path_chars * sizeof(wchar_t);
    if (bytes > kMaxPayloadBytes) {
        return false;
    }
    HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!handle) {
        return false;
    }

    auto* drop = static_cast<DROPFILES*>(GlobalLock(handle));
    if (!drop) {
        GlobalFree(handle);
        return false;
    }
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    auto* cursor = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(drop) + sizeof(DROPFILES));
    for (const auto& file : files) {
        memcpy(cursor, file.c_str(), file.size() * sizeof(wchar_t));
        cursor += file.size() + 1;
    }
    *cursor = L'\0';
    GlobalUnlock(handle);

    if (!SetClipboardData(CF_HDROP, handle)) {
        GlobalFree(handle);
        return false;
    }
    return true;
}

bool PasteController::SetImage(const HistoryItem& item) const {
    if (item.payload_path.empty()) {
        return false;
    }
    std::ifstream file(item.payload_path, std::ios::binary | std::ios::ate);
    if (!file) {
        return false;
    }
    const auto end = file.tellg();
    // tellg() reports -1 on failure; casting that to size_t would ask for ~18 EB of memory.
    if (end <= 0) {
        return false;
    }
    const auto size = static_cast<size_t>(end);
    if (size < sizeof(BITMAPINFOHEADER) || size > kMaxPayloadBytes) {
        return false;
    }
    file.seekg(0);
    std::vector<char> bytes(size);
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        return false;
    }

    // Cached payloads may be either CF_DIB or CF_DIBV5 data; restore them in their original format
    // so the header (and alpha / color masks) is interpreted correctly by the receiving app.
    const auto* header = reinterpret_cast<const BITMAPINFOHEADER*>(bytes.data());
    // Validate the header before trusting biSize: a truncated or corrupt cache file would otherwise
    // put garbage on the clipboard under a format that claims a valid DIB.
    if (header->biSize < sizeof(BITMAPINFOHEADER) || header->biSize > bytes.size()) {
        return false;
    }
    const UINT format = header->biSize >= sizeof(BITMAPV5HEADER) ? CF_DIBV5 : CF_DIB;

    HGLOBAL handle = AllocMoveableBytes(bytes.data(), bytes.size());
    if (!handle) {
        return false;
    }
    if (!SetClipboardData(format, handle)) {
        GlobalFree(handle);
        return false;
    }
    return true;
}

} // namespace ClipSoul
