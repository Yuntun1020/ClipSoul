#pragma once

#include <Windows.h>
#include <shellapi.h>

namespace ClipSoul {

class TrayIcon {
public:
    using NotifyIconFunction = BOOL(WINAPI*)(DWORD, PNOTIFYICONDATAW);
    explicit TrayIcon(NotifyIconFunction notify_icon = Shell_NotifyIconW) : notify_icon_(notify_icon) {}
    ~TrayIcon();
    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool Add(HWND hwnd, UINT callback_message);
    bool NeedsRetry() const { return data_.hWnd && !added_; }
    void Remove();
    void ShowMenu(HWND hwnd, POINT point, bool paused, bool elevated);

private:
    NOTIFYICONDATAW data_{};
    bool added_ = false;
    bool owns_icon_ = false;
    NotifyIconFunction notify_icon_;
};

} // namespace ClipSoul
