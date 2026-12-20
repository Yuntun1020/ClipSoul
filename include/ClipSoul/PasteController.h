#pragma once

#include "ClipSoul/HistoryStore.h"

#include <Windows.h>

#include <functional>
#include <optional>

namespace ClipSoul {

class ClipboardMonitor;

inline bool ShouldActivatePasteTarget(HWND target, HWND foreground) {
    return target && target != foreground;
}

inline bool ShouldReleaseModifierForPaste(int virtual_key, bool down) {
    return down && (virtual_key == VK_MENU || virtual_key == VK_LMENU || virtual_key == VK_RMENU ||
                    virtual_key == VK_SHIFT || virtual_key == VK_LSHIFT || virtual_key == VK_RSHIFT ||
                    virtual_key == VK_LWIN || virtual_key == VK_RWIN);
}

inline bool ShouldRestoreModifierAfterPaste(int virtual_key, bool was_down) {
    return ShouldReleaseModifierForPaste(virtual_key, was_down);
}

class PasteController {
public:
    explicit PasteController(ClipboardMonitor& monitor);

    // Copies a history row to the clipboard. `load_html` is invoked for HTML entries before writing,
    // because list queries no longer carry the (potentially huge) CF_HTML payload; pass a callable
    // that reloads the row (e.g. [&](int64_t id) { return store.Get(id); }).
    bool RestoreToClipboard(const HistoryItem& item, HWND owner);
    bool RestoreToClipboard(const HistoryItem& item, HWND owner,
                            const std::function<std::optional<HistoryItem>(int64_t)>& load_full_item);
    bool RestoreMultipleToClipboard(const std::vector<HistoryItem>& items, HWND owner);
    bool SendPaste(HWND target) const;

private:
    bool SetText(const HistoryItem& item) const;
    bool SetText(std::wstring_view text) const;
    bool SetFiles(const HistoryItem& item) const;
    bool SetFiles(const std::vector<std::wstring>& files) const;
    bool SetImage(const HistoryItem& item) const;

    ClipboardMonitor& monitor_;
};

} // namespace ClipSoul
