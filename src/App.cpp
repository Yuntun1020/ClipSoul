#include "ClipSoul/App.h"

#include "ClipSoul/Hotkey.h"
#include "ClipSoul/ProcessElevation.h"
#include "ClipSoul/Win32Util.h"
#include "ClipSoul/Update.h"

#include <commctrl.h>

#include <exception>
#include <fstream>
#include <string_view>

namespace ClipSoul {
namespace {
// Chromium sees a lone Alt when the hook consumes the chord's letter.
// Mark the chord without swallowing the physical Alt release.
void MaskChromiumMenuAlt(HWND target, unsigned modifiers) {
    if (!target || !HotkeyUsesOnlyAlt(modifiers)) return;
    wchar_t name[64]{};
    if (!GetClassNameW(target, name, 64) || std::wstring_view(name) != L"Chrome_WidgetWin_1") return;
    if (GetForegroundWindow() != target || !(GetAsyncKeyState(VK_MENU) & 0x8000)) return;
    INPUT keys[2]{};
    for (auto& key : keys) {
        key.type = INPUT_KEYBOARD;
        key.ki.wVk = 0xE8; // Unassigned virtual key.
        key.ki.dwExtraInfo = kClipSoulInjectedInputExtraInfo;
    }
    keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(2, keys, sizeof(INPUT)) == 1) SendInput(1, &keys[1], sizeof(INPUT));
}

constexpr wchar_t kAppWindowClass[] = L"ClipSoul.HiddenAppWindow";
constexpr UINT_PTR kClipboardCaptureTimer = 1;
constexpr UINT_PTR kTrayRetryTimer = 2;
constexpr UINT kTrayRetryDelayMs = 2000;
// Wait a moment after WM_CLIPBOARDUPDATE before reading: many apps (Office, browsers, IDEs) fire
// several updates per copy and keep the clipboard open while still rendering formats.
constexpr UINT kClipboardCaptureDelayMs = 30;
constexpr UINT kClipboardRetryDelayMs = 50;
constexpr int kClipboardMaxRetries = 10;

std::wstring WidenAscii(std::string_view value) {
    return std::wstring(value.begin(), value.end());
}

bool DebugHotkeyLoggingEnabled() {
    wchar_t value[8]{};
    if (GetEnvironmentVariableW(L"CLIPSOUL_DEBUG_HOTKEY", value, static_cast<DWORD>(std::size(value))) > 0 &&
        value[0] == L'1') {
        return true;
    }
    return std::filesystem::exists(ExecutableDir() / L"clipsoul.debug");
}

std::wstring HexWindow(HWND hwnd) {
    wchar_t buffer[32]{};
    swprintf_s(buffer, L"0x%p", hwnd);
    return buffer;
}
}

App* App::keyboard_hook_app_ = nullptr;

void App::ExitForUpdate() {
    KillTimer(hwnd_, kTrayRetryTimer);
    tray_.Remove();
    PostQuitMessage(0);
}

App::App(HINSTANCE instance)
    : instance_(instance),
      paste_controller_(monitor_) {}

App::~App() {
    UninstallKeyboardHook();
    if (com_initialized_) {
        CoUninitialize();
        com_initialized_ = false;
    }
}

int App::Run(int) {
    if (!Initialize()) {
        std::wstring message = L"ClipSoul 初始化失败";
        if (!initialization_error_.empty()) {
            message += L"\n\n";
            message += initialization_error_;
        }
        // Initialize() may have got as far as creating the window, the tray icon or the hook. Release
        // them before the message box so a retry does not collide with a half-alive instance.
        Shutdown();
        MessageBoxW(nullptr, message.c_str(), L"ClipSoul", MB_ICONERROR);
        return 1;
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    const int exit_code = static_cast<int>(message.wParam);
    Shutdown();
    return exit_code;
}

bool App::Initialize() {
    initialization_error_.clear();
    debug_log_enabled_ = DebugHotkeyLoggingEnabled();
    auto fail = [this](std::wstring step) {
        const DWORD error = GetLastError();
        initialization_error_ = std::move(step);
        if (error != ERROR_SUCCESS) {
            initialization_error_ += L": ";
            initialization_error_ += FormatWin32Error(error);
        }
        return false;
    };

    try {
        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_DATE_CLASSES};
        InitCommonControlsEx(&icc);
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // RPC_E_CHANGED_MODE means another component already initialised COM differently; we can
        // still use COM, but we must not call CoUninitialize for it.
        com_initialized_ = SUCCEEDED(com_result);

        WNDCLASSW wc{};
        wc.lpfnWndProc = App::WindowProc;
        wc.hInstance = instance_;
        wc.lpszClassName = kAppWindowClass;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return fail(L"注册后台窗口类失败");
        }

        // A hidden top-level window (not HWND_MESSAGE): message-only windows never receive broadcast
        // messages such as TaskbarCreated (tray icon recovery after Explorer restarts),
        // WM_SETTINGCHANGE or WM_THEMECHANGED.
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kAppWindowClass, L"ClipSoul", WS_POPUP, 0, 0, 0, 0, nullptr,
                                nullptr, instance_, this);
        if (!hwnd_) {
            return fail(L"创建后台消息窗口失败");
        }
        taskbar_created_message_ = RegisterWindowMessageW(L"TaskbarCreated");
        if (taskbar_created_message_ != 0) {
            // Explorer is normally unelevated; allow its recovery broadcast in administrator mode.
            ChangeWindowMessageFilterEx(hwnd_, taskbar_created_message_, MSGFLT_ALLOW, nullptr);
        }

        storage_dir_ = LoadStorageDir();
        store_.Open(storage_dir_ / L"clipsoul.db");
        settings_ = store_.LoadSettings();
        // The registry/task is the source of truth for autostart: an uninstaller or another tool may
        // have removed the entry behind our back. Only write when it actually differs, so a normal
        // start no longer rewrites the settings table (and runs a trim) on every launch.
        const auto start_with_windows = GetStartWithWindows();
        ApplyAppSettingsDefaults(settings_);
        if (start_with_windows && settings_.start_with_windows != *start_with_windows) {
            settings_.start_with_windows = *start_with_windows;
            store_.SaveSettings(settings_);
        }
        if (start_with_windows.value_or(false) && IsProcessElevated()) {
            // 自启项存在、而且这次是以管理员身份运行：顺手把它升级成「最高权限」的计划任务。
            // 否则它会继续以普通权限开机启动，用户就还得每次手动以管理员身份运行。
            // 失败也不影响本次运行，只是自启仍是普通权限。
            if (!SetStartWithWindows(true)) DebugLog(L"autostart task upgrade failed; previous entry retained");
        }

        capture_ = std::make_unique<ClipboardCapture>(storage_dir_ / L"cache");
        popup_ = std::make_unique<PopupWindow>(instance_, store_, paste_controller_);
        if (debug_log_enabled_) {
            popup_->SetDebugLogger([this](std::wstring_view message) { DebugLog(message); });
        }
        if (!popup_->Create(nullptr)) {
            return fail(L"创建历史弹窗失败");
        }

        if (!monitor_.Start(hwnd_)) {
            return fail(L"注册剪贴板监听失败");
        }
        InstallKeyboardHook();
        RefreshHotkeyRegistration();
        DebugLog(L"app initialized");
        EnsureTrayIcon();
        CompleteUpdateStartup();
        return true;
    } catch (const std::exception& ex) {
        initialization_error_ = L"初始化异常: ";
        initialization_error_ += WidenAscii(ex.what());
        return false;
    } catch (...) {
        initialization_error_ = L"初始化异常: unknown exception";
        return false;
    }
}

bool App::RegisterHotkey() {
    UnregisterHotKey(hwnd_, HOTKEY_ID_POPUP);
    UnregisterHotKey(hwnd_, HOTKEY_ID_CONTINUOUS_PASTE);
    const bool popup_registered =
        RegisterHotKey(hwnd_, HOTKEY_ID_POPUP, RegisteredHotkeyModifiers(settings_.hotkey_modifiers),
                       settings_.hotkey_vk) == TRUE;
    RegisterHotKey(hwnd_, HOTKEY_ID_CONTINUOUS_PASTE,
                   RegisteredHotkeyModifiers(settings_.continuous_paste_hotkey_modifiers),
                   settings_.continuous_paste_hotkey_vk);
    return popup_registered;
}

bool App::RefreshHotkeyRegistration() {
    UnregisterHotKey(hwnd_, HOTKEY_ID_POPUP);
    UnregisterHotKey(hwnd_, HOTKEY_ID_CONTINUOUS_PASTE);
    const bool keyboard_hook_installed = keyboard_hook_ != nullptr;
    if (!HotkeyShouldRegisterSystemHotkeys(keyboard_hook_installed)) {
        DebugLog(L"keyboard hook active; system hotkeys disabled");
        return true;
    }
    DebugLog(keyboard_hook_installed ? L"system hotkeys enabled with keyboard hook fallback"
                                     : L"system hotkeys enabled as fallback");
    const bool popup_registered = RegisterHotkey();
    if (!popup_registered) {
        DebugLog(L"popup hotkey registration failed");
    }
    return popup_registered;
}

bool App::InstallKeyboardHook() {
    UninstallKeyboardHook();
    keyboard_hook_app_ = this;
    keyboard_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, App::KeyboardProc, instance_, 0);
    DebugLog(keyboard_hook_ ? L"keyboard hook installed" : L"keyboard hook install failed");
    return keyboard_hook_ != nullptr;
}

void App::DebugLog(std::wstring_view message) const {
    if (!debug_log_enabled_) {
        return;
    }
    std::wofstream file(StorageDirectory() / L"clipsoul-debug.log", std::ios::app);
    if (!file) {
        return;
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    file << L'[' << time.wYear << L'-' << time.wMonth << L'-' << time.wDay << L' '
         << time.wHour << L':' << time.wMinute << L':' << time.wSecond << L'.' << time.wMilliseconds
         << L"] " << message << L'\n';
}

void App::UninstallKeyboardHook() {
    if (keyboard_hook_) {
        UnhookWindowsHookEx(keyboard_hook_);
        keyboard_hook_ = nullptr;
    }
    if (keyboard_hook_app_ == this) {
        keyboard_hook_app_ = nullptr;
    }
}

void App::Shutdown() {
    UninstallKeyboardHook();
    if (hwnd_) {
        KillTimer(hwnd_, kTrayRetryTimer);
        UnregisterHotKey(hwnd_, HOTKEY_ID_POPUP);
        UnregisterHotKey(hwnd_, HOTKEY_ID_CONTINUOUS_PASTE);
    }
    tray_.Remove();
    monitor_.Stop();
    settings_window_.reset();
    popup_.reset();
    capture_.reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void App::TogglePaused() {
    settings_.paused = !settings_.paused;
    store_.SaveSettings(settings_);
}

bool App::SaveSettings(const AppSettings& settings) {
    if (!SetStartWithWindows(settings.start_with_windows)) {
        // A partial cleanup or denied registration must not be displayed as a successful save.
        if (const auto actual = GetStartWithWindows()) {
            settings_.start_with_windows = *actual;
            store_.SaveSettings(settings_);
        }
        return false;
    }
    settings_ = settings;
    store_.SaveSettings(settings_);
    if (!RefreshHotkeyRegistration()) {
        // Registration can fail when another program owns the chord. The keyboard hook still works
        // in most cases, but the user deserves to know why their shortcut may not respond first.
        MessageBoxW(hwnd_,
                    L"热键注册失败：可能已被其它程序占用。\n\n"
                    L"如果快捷键在部分程序里没有反应，请改用其它组合。",
                    L"ClipSoul", MB_OK | MB_ICONWARNING);
    }
    RefreshPopupTheme();
    return true;
}

void App::EnsureTrayIcon() {
    if (tray_.Add(hwnd_, WM_CLIPSOUL_TRAY)) {
        KillTimer(hwnd_, kTrayRetryTimer);
    } else {
        SetTimer(hwnd_, kTrayRetryTimer, kTrayRetryDelayMs, nullptr);
    }
}

void App::ClearHistory() {
    store_.Clear();
}

void App::ShowSettings() {
    if (!settings_window_) {
        settings_window_ = std::make_unique<SettingsWindow>(instance_, *this);
        settings_window_->Create(nullptr);
    }
    settings_window_->Show();
}

AppSettings App::Settings() const {
    return settings_;
}

std::filesystem::path App::StorageDirectory() const {
    return storage_dir_.empty() ? DefaultStorageDir() : storage_dir_;
}

bool App::SaveStorageDirectory(const std::filesystem::path& storage_dir) {
    if (!SaveStorageDir(storage_dir)) {
        return false;
    }
    storage_dir_ = storage_dir;
    return true;
}

bool App::HotkeyAvailable(unsigned modifiers, unsigned vk) const {
    if (settings_.hotkey_modifiers == modifiers && settings_.hotkey_vk == vk) {
        return true;
    }
    if (settings_.continuous_paste_hotkey_modifiers == modifiers &&
        settings_.continuous_paste_hotkey_vk == vk) {
        return true;
    }
    constexpr int probe_id = 9171;
    if (RegisterHotKey(hwnd_, probe_id, RegisteredHotkeyModifiers(modifiers), vk) != TRUE) {
        return false;
    }
    UnregisterHotKey(hwnd_, probe_id);
    return true;
}

void App::RefreshPopupTheme() {
    if (popup_) {
        // Settings may have just been saved; make the popup re-read them instead of using its cache.
        popup_->InvalidateSettingsCache();
        popup_->UpdateBehaviorFromSettings();
        popup_->Refresh();
    }
    if (settings_window_) {
        settings_window_->RefreshTheme();
    }
}

void App::RefreshThemeForSystemChange() {
    // The system preference may have changed; drop the cached registry answer before anything repaints.
    InvalidateSystemDarkTheme();
    if (!ThemeChangeShouldRefreshPalette(settings_.theme_mode)) {
        if (popup_) {
            popup_->RefreshTheme();
        }
        if (settings_window_) {
            settings_window_->RefreshTheme();
        }
        return;
    }
    if (popup_) {
        popup_->RefreshTheme();
    }
    if (settings_window_) {
        settings_window_->RefreshTheme();
    }
}

void App::ResetPopupSize() {
    if (popup_) {
        popup_->ResetManualSize();
        popup_->Refresh();
    }
}

void App::OnClipboardUpdate() {
    // Debounce: restart the timer on every update so bursts of notifications for one copy
    // result in a single capture once the source application is done writing.
    clipboard_retry_count_ = 0;
    SetTimer(hwnd_, kClipboardCaptureTimer, kClipboardCaptureDelayMs, nullptr);
}

void App::CaptureClipboard() {
    KillTimer(hwnd_, kClipboardCaptureTimer);
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence != 0 && sequence == last_captured_sequence_) {
        return;
    }
    if (monitor_.IsSelfWrite()) {
        last_captured_sequence_ = sequence;
        return;
    }
    if (settings_.paused || !capture_) {
        last_captured_sequence_ = sequence;
        return;
    }

    bool clipboard_busy = false;
    try {
        if (auto content = capture_->Capture(hwnd_, &clipboard_busy)) {
            last_captured_sequence_ = sequence;
            // Pasting from history must not reorder it, even if another program re-wrote the
            // clipboard right after our paste (which gives it a new sequence number).
            if (monitor_.IsRecentSelfWriteContent(content->content_hash)) {
                return;
            }
            if (store_.Add(*content)) {
                // Only accepted external copies restart the sequence; self-writes return above.
                continuous_paste_.RestartFromCopy(content->content_hash);
                if (popup_) {
                    popup_->Refresh();
                }
            }
            return;
        }
    } catch (const std::exception& ex) {
        // Never let a single failed capture (locked database, disk full, bad data...) take the
        // whole app down; log it and keep listening.
        DebugLog(L"clipboard capture failed: " + WidenAscii(ex.what()));
        last_captured_sequence_ = sequence;
        return;
    }

    if (clipboard_busy && clipboard_retry_count_ < kClipboardMaxRetries) {
        ++clipboard_retry_count_;
        SetTimer(hwnd_, kClipboardCaptureTimer, kClipboardRetryDelayMs, nullptr);
        return;
    }
    if (clipboard_busy) {
        DebugLog(L"clipboard capture gave up: clipboard stayed locked by another process");
    }
    last_captured_sequence_ = sequence;
}

void App::OnHotkey(HWND target) {
    if (popup_) {
        if (popup_->IsVisible()) {
            popup_->Hide(L"hotkey-toggle");
        } else {
            continuous_paste_.Reset();
            popup_->SetKeyboardInvocation(hotkey_keyboard_invocation_);
            popup_->Show(target);
        }
    }
}

std::optional<int64_t> App::SelectedPopupItemId() const {
    if (popup_ && popup_->IsVisible()) {
        return popup_->SelectedItemId();
    }
    return std::nullopt;
}

void App::OnContinuousPasteHotkey(HWND target) {
    if (popup_ && popup_->IsVisible()) {
        // The visible selection takes precedence, including after a copy while the popup was open.
        continuous_paste_.Reset();
        popup_->PasteSelectedForContinuousPaste();
        return;
    }

    // 这里的列表必须和弹窗里看到的是同一份，否则「按一下粘贴的是哪条」会和对不齐：
    // PopupWindow::BuildQuery() 用的是 limit=max(60, history_limit) 且 include_favorites=true，
    // 早先这里用的是 limit=history_limit + include_favorites=false，两边的下标/条目集合不同。
    HistoryQuery query;
    query.limit = std::max(60, settings_.history_limit);
    query.include_favorites = true;
    const auto items = store_.Query(query);
    const auto selected_id = popup_ ? popup_->SelectedItemId() : std::nullopt;
    auto pending = continuous_paste_;
    if (const auto item = pending.NextFromSelection(items, selected_id)) {
        auto load_full = [this](int64_t id) { return store_.Get(id); };
        if (paste_controller_.RestoreToClipboard(*item, hwnd_, load_full) &&
            paste_controller_.SendPaste(target)) {
            continuous_paste_ = pending;
        }
    }
}

HWND App::CurrentInputTarget() const {
    HWND foreground = GetForegroundWindow();
    if (foreground && foreground != hwnd_ && (!popup_ || foreground != popup_->hwnd())) {
        return foreground;
    }
    if (last_input_target_ && IsWindow(last_input_target_)) {
        return last_input_target_;
    }
    return foreground;
}

bool App::ConsumeSuppressedRegisteredHotkey(WPARAM hotkey_id) {
    if (hotkey_id != HOTKEY_ID_POPUP && hotkey_id != HOTKEY_ID_CONTINUOUS_PASTE) return false;
    auto& pending = hotkey_id == HOTKEY_ID_POPUP ? popup_hook_time_ : continuous_hook_time_;
    const bool echo = HotkeyHookShouldSuppressRegisteredHotkeyEcho(pending, static_cast<DWORD>(GetMessageTime()));
    pending.reset();
    return echo;
}

void App::ReplayBufferedAltTap() {
    // 把「先前被吞掉的 Alt 按下」补成一次完整的轻按：DOWN 和 UP 在同一个 SendInput 里
    // 一起发出去，绝不跨事件挂起。
    //
    // 带挂起状态的老实现（发给 DOWN 之后等真正的 Alt 抬起事件再补 UP）有两个致命缺口：
    //   1) 只有 Alt 抬起事件才会补 UP。如果之后的 Alt 抬起被别的逻辑吃掉、或者用户一直
    //      不松手就转去按别的键，这个注入的 DOWN 就永远没有配对 UP —— 目标程序（游戏）
    //      于是认为 Alt 一直按着，必须手动再按一次 Alt 才能复位。
    //   2) Alt 卡住期间它还会吞掉用户的其它按键，用户根本没法自救。
    // 成对发送之后，任何路径都不可能留下「只按不抬」的 Alt。
    buffered_alt_down_ = false;
    replayed_alt_down_ = false;
    INPUT inputs[2]{};
    for (int i = 0; i < 2; ++i) {
        inputs[i].type = INPUT_KEYBOARD;
        inputs[i].ki.wVk = VK_MENU;
        inputs[i].ki.dwFlags = i == 1 ? KEYEVENTF_KEYUP : 0;
        inputs[i].ki.dwExtraInfo = kClipSoulInjectedInputExtraInfo;
    }
    if (SendInput(2, inputs, sizeof(INPUT)) != 2) {
        DebugLog(L"replaying buffered Alt failed (input blocked?)");
    }
}

LRESULT App::HandleKeyboardHook(int code, WPARAM wparam, LPARAM lparam) {
    if (code != HC_ACTION || !hwnd_) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    const auto* event = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    if (!event || event->vkCode == 0) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }
    if (HotkeyHookShouldIgnoreInjectedEvent((event->flags & LLKHF_INJECTED) != 0, event->dwExtraInfo)) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    HWND foreground = GetForegroundWindow();
    HWND settings_window = settings_window_ ? settings_window_->hwnd() : nullptr;
    if (HotkeyHookShouldBypassSettingsWindow(foreground, settings_window,
                                             settings_window && IsWindowVisible(settings_window))) {
        buffered_alt_down_ = false;
        replayed_alt_down_ = false;
        swallow_alt_release_ = false;
        hook_hotkey_down_ = false;
        hook_hotkey_vk_ = 0;
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    if (wparam == WM_KEYUP || wparam == WM_SYSKEYUP) {
        switch (HotkeyAltReleaseActionFor(swallow_alt_release_, buffered_alt_down_, replayed_alt_down_,
                                          event->vkCode)) {
        case AltReleaseAction::SwallowAndClearAll:
            swallow_alt_release_ = false;
            buffered_alt_down_ = false;
            replayed_alt_down_ = false;
            return 1;
        case AltReleaseAction::PassThrough:
            break;
        }
        if (hook_hotkey_down_ && hook_hotkey_vk_ == event->vkCode) {
            hook_hotkey_down_ = false;
            hook_hotkey_vk_ = 0;
            return 1;
        }
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    if (wparam != WM_KEYDOWN && wparam != WM_SYSKEYDOWN) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    const unsigned vk = static_cast<unsigned>(event->vkCode);
    const bool ctrl_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt_down = buffered_alt_down_ || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    const bool shift_down = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool win_down = (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                          (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;

    if (HotkeyIsAltKey(vk) &&
        HotkeyShouldBufferAltDown(settings_.hotkey_modifiers, settings_.continuous_paste_hotkey_modifiers,
                                  ctrl_down, shift_down, win_down)) {
        buffered_alt_down_ = true;
        return 1;
    }

    const bool popup_hotkey = HotkeyMatchesState(settings_.hotkey_modifiers, settings_.hotkey_vk, ctrl_down,
                                                 alt_down, shift_down, win_down, vk);
    const bool continuous_hotkey =
        HotkeyMatchesState(settings_.continuous_paste_hotkey_modifiers, settings_.continuous_paste_hotkey_vk,
                           ctrl_down, alt_down, shift_down, win_down, vk);
    const bool matched_hotkey = popup_hotkey || continuous_hotkey;

    if (HotkeyShouldSuppressRepeatedKeyDown(hook_hotkey_down_, hook_hotkey_vk_, vk)) {
        return 1;
    }

    switch (HotkeyOpenPopupActionFor(popup_ && popup_->IsVisible(), popup_hotkey, continuous_hotkey, vk)) {
    case OpenPopupHotkeyAction::TogglePopup:
        last_input_target_ = foreground && foreground != hwnd_ && (!popup_ || foreground != popup_->hwnd())
                                 ? foreground
                                 : last_input_target_;
        if (HotkeyShouldTrackHandledKeyUp(true, vk)) {
            hook_hotkey_down_ = true;
            hook_hotkey_vk_ = vk;
        }
        swallow_alt_release_ = buffered_alt_down_;
        buffered_alt_down_ = false;
        MaskChromiumMenuAlt(foreground, settings_.hotkey_modifiers);
        popup_hook_time_ = event->time;
        PostMessageW(hwnd_, WM_CLIPSOUL_HOOK_HOTKEY, HOTKEY_ID_POPUP,
                      reinterpret_cast<LPARAM>(HotkeyMessageTarget(foreground, CurrentInputTarget())));
        return 1;
    case OpenPopupHotkeyAction::ContinuousPaste:
        if (HotkeyShouldTrackHandledKeyUp(true, vk)) {
            hook_hotkey_down_ = true;
            hook_hotkey_vk_ = vk;
        }
        swallow_alt_release_ = buffered_alt_down_;
        buffered_alt_down_ =
            buffered_alt_down_ &&
            HotkeyShouldKeepBufferedAltAfterHandledHotkey(settings_.continuous_paste_hotkey_modifiers,
                                                          ctrl_down, shift_down, win_down);
        continuous_hook_time_ = event->time;
        PostMessageW(hwnd_, WM_CLIPSOUL_HOOK_HOTKEY, HOTKEY_ID_CONTINUOUS_PASTE,
                     reinterpret_cast<LPARAM>(HotkeyMessageTarget(foreground, CurrentInputTarget())));
        return 1;
    case OpenPopupHotkeyAction::ForwardKey:
        // 转发给弹窗的同时必须记下这个键，让它的 KEYUP 也被吞掉（见下面的抬起分支）。
        // 只吞 DOWN 不吞 UP 会让目标程序收到没有配对按下的抬起 —— 那正是修饰键卡住的
        // 同一类问题，不能在这里重演。
        if (HotkeyShouldTrackHandledKeyUp(true, vk)) {
            hook_hotkey_down_ = true;
            hook_hotkey_vk_ = vk;
        }
        PostMessageW(popup_->hwnd(), WM_KEYDOWN, static_cast<WPARAM>(vk), lparam);
        return 1;
    case OpenPopupHotkeyAction::None:
        break;
    }

    if (!foreground || foreground == hwnd_ || (popup_ && foreground == popup_->hwnd())) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }

    if (buffered_alt_down_ && HotkeyShouldReplayBufferedAlt(matched_hotkey, HotkeyIsAltKey(vk), vk)) {
        if (HotkeyShouldKeepBufferedAltForModifier(settings_.hotkey_modifiers,
                                                   settings_.continuous_paste_hotkey_modifiers,
                                                   ctrl_down, shift_down, win_down, vk)) {
            return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
        }
        ReplayBufferedAltTap();
    }
    if (!matched_hotkey) {
        return CallNextHookEx(keyboard_hook_, code, wparam, lparam);
    }
    last_input_target_ = foreground;
    if (debug_log_enabled_) {
        std::wstring log = popup_hotkey ? L"hook popup hotkey target=" : L"hook continuous hotkey target=";
        log += HexWindow(foreground);
        log += L" vk=";
        log += std::to_wstring(vk);
        DebugLog(log);
    }
    if (popup_hotkey) MaskChromiumMenuAlt(foreground, settings_.hotkey_modifiers);
    (popup_hotkey ? popup_hook_time_ : continuous_hook_time_) = event->time;
    if (HotkeyShouldTrackHandledKeyUp(true, vk)) {
        hook_hotkey_down_ = true;
        hook_hotkey_vk_ = vk;
    }
    swallow_alt_release_ = buffered_alt_down_;
    buffered_alt_down_ =
        buffered_alt_down_ &&
        HotkeyShouldKeepBufferedAltAfterHandledHotkey(popup_hotkey ? settings_.hotkey_modifiers
                                                                   : settings_.continuous_paste_hotkey_modifiers,
                                                      ctrl_down, shift_down, win_down);
    PostMessageW(hwnd_, WM_CLIPSOUL_HOOK_HOTKEY, popup_hotkey ? HOTKEY_ID_POPUP : HOTKEY_ID_CONTINUOUS_PASTE,
                 reinterpret_cast<LPARAM>(foreground));
    return 1;
}

void App::OnTray(LPARAM lparam) {
    if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU) {
        POINT point{};
        GetCursorPos(&point);
        tray_.ShowMenu(hwnd_, point, settings_.paused, IsProcessElevated());
    } else if (LOWORD(lparam) == WM_LBUTTONUP) {
        hotkey_keyboard_invocation_ = false;
        OnHotkey(CurrentInputTarget());
    }
}

void App::RestartElevated() {
    if (IsProcessElevated()) {
        return;
    }
    // 先把要交给新实例的状态收干净：注销热键、卸载钩子、移除托盘图标。
    // 否则新实例启动时热键已被占用、会出现两个托盘图标。
    UnregisterHotKey(hwnd_, HOTKEY_ID_POPUP);
    UnregisterHotKey(hwnd_, HOTKEY_ID_CONTINUOUS_PASTE);
    UninstallKeyboardHook();
    KillTimer(hwnd_, kTrayRetryTimer);
    tray_.Remove();
    if (!RelaunchSelfElevated()) {
        // 用户在 UAC 里点了「否」：把刚才拆掉的东西装回去，程序继续以普通权限运行。
        InstallKeyboardHook();
        RefreshHotkeyRegistration();
        EnsureTrayIcon();
        MessageBoxW(hwnd_,
                    L"未能以管理员身份重启。\n\n"
                    L"如果你不需要在游戏或管理员程序里使用剪贴板，可以忽略此项。",
                    L"ClipSoul", MB_ICONINFORMATION);
        return;
    }
    DebugLog(L"relaunching elevated; exiting current instance");
    PostQuitMessage(0);
}

void App::OnCommand(WPARAM wparam) {
    switch (LOWORD(wparam)) {
    case ID_TRAY_SHOW:
        hotkey_keyboard_invocation_ = false;
        OnHotkey(CurrentInputTarget());
        break;
    case ID_TRAY_PAUSE:
        TogglePaused();
        break;
    case ID_TRAY_SETTINGS:
        ShowSettings();
        break;
    case ID_TRAY_CLEAR:
        ClearHistory();
        break;
    case ID_TRAY_RESTART_ELEVATED:
        RestartElevated();
        break;
    case ID_TRAY_EXIT:
        KillTimer(hwnd_, kTrayRetryTimer);
        tray_.Remove();
        PostQuitMessage(0);
        break;
    }
}

LRESULT App::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbar_created_message_ != 0 && message == taskbar_created_message_) {
        // Explorer restarted: the notification area lost our icon, add it again.
        tray_.Remove();
        EnsureTrayIcon();
        return 0;
    }
    HWND foreground = GetForegroundWindow();
    if (foreground && foreground != hwnd_ && (!popup_ || foreground != popup_->hwnd())) {
        last_input_target_ = foreground;
    }
    switch (message) {
    case WM_CLIPBOARDUPDATE:
        OnClipboardUpdate();
        return 0;
    case WM_TIMER:
        if (wparam == kTrayRetryTimer) {
            if (tray_.NeedsRetry()) EnsureTrayIcon();
            else KillTimer(hwnd_, kTrayRetryTimer);
            return 0;
        }
        if (wparam == kClipboardCaptureTimer) {
            CaptureClipboard();
            return 0;
        }
        break;
    case WM_HOTKEY:
        if (ConsumeSuppressedRegisteredHotkey(wparam)) {
            return 0;
        }
        if (wparam == HOTKEY_ID_POPUP) {
            hotkey_keyboard_invocation_ = true;
            OnHotkey(CurrentInputTarget());
            hotkey_keyboard_invocation_ = false;
            return 0;
        }
        if (wparam == HOTKEY_ID_CONTINUOUS_PASTE) {
            hotkey_keyboard_invocation_ = true;
            OnContinuousPasteHotkey(CurrentInputTarget());
            hotkey_keyboard_invocation_ = false;
            return 0;
        }
        break;
    case WM_CLIPSOUL_HOOK_HOTKEY:
        if (wparam == HOTKEY_ID_POPUP) {
            hotkey_keyboard_invocation_ = true;
            OnHotkey(reinterpret_cast<HWND>(lparam));
            hotkey_keyboard_invocation_ = false;
            return 0;
        }
        if (wparam == HOTKEY_ID_CONTINUOUS_PASTE) {
            hotkey_keyboard_invocation_ = true;
            OnContinuousPasteHotkey(reinterpret_cast<HWND>(lparam));
            hotkey_keyboard_invocation_ = false;
            return 0;
        }
        break;
    case WM_COMMAND:
        OnCommand(wparam);
        return 0;
    case WM_SETTINGCHANGE:
        // Only light/dark theme switches matter here; ignore the many unrelated setting broadcasts.
        if (lparam && lstrcmpiW(reinterpret_cast<const wchar_t*>(lparam), L"ImmersiveColorSet") == 0) {
            RefreshThemeForSystemChange();
        }
        return 0;
    case WM_THEMECHANGED:
        RefreshThemeForSystemChange();
        return 0;
    case WM_CLIPSOUL_TRAY:
        OnTray(lparam);
        return 0;
    case WM_DESTROY:
        UninstallKeyboardHook();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

LRESULT CALLBACK App::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        app = static_cast<App*>(create->lpCreateParams);
        app->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    return app ? app->HandleMessage(message, wparam, lparam)
               : DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK App::KeyboardProc(int code, WPARAM wparam, LPARAM lparam) {
    if (!keyboard_hook_app_) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
    }
    return keyboard_hook_app_->HandleKeyboardHook(code, wparam, lparam);
}

} // namespace ClipSoul
