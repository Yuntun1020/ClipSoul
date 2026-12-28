#include "ClipSoul/TrayIcon.h"

#include "ClipSoul/App.h"
#include "ClipSoul/ResourceIds.h"

namespace ClipSoul {

TrayIcon::~TrayIcon() {
    Remove();
}

bool TrayIcon::Add(HWND hwnd, UINT callback_message) {
    if (data_.hWnd != hwnd || data_.uCallbackMessage != callback_message) Remove();
    if (added_) return true;
    data_.cbSize = sizeof(data_);
    data_.hWnd = hwnd;
    data_.uID = 1;
    data_.uFlags = NIF_MESSAGE | NIF_TIP | NIF_ICON;
    data_.uCallbackMessage = callback_message;
    if (!data_.hIcon) {
        const int icon_size = GetSystemMetrics(SM_CXSMICON);
        data_.hIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_CLIPSOUL_APP),
                                                  IMAGE_ICON, icon_size, icon_size, LR_DEFAULTCOLOR));
        owns_icon_ = data_.hIcon != nullptr;
        if (!data_.hIcon) data_.hIcon = LoadIconW(nullptr, IDI_APPLICATION); // Shared: do not destroy.
    }
    wcscpy_s(data_.szTip, L"ClipSoul");
    added_ = notify_icon_(NIM_ADD, &data_) == TRUE;
    if (added_) {
        data_.uVersion = NOTIFYICON_VERSION_4;
        notify_icon_(NIM_SETVERSION, &data_);
    }
    return added_;
}

void TrayIcon::Remove() {
    if (added_) {
        notify_icon_(NIM_DELETE, &data_);
        added_ = false;
    }
    if (data_.hIcon && owns_icon_) {
        DestroyIcon(data_.hIcon);
    }
    data_ = {};
    owns_icon_ = false;
}

void TrayIcon::ShowMenu(HWND hwnd, POINT point, bool paused, bool elevated) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"显示 ClipSoul");
    AppendMenuW(menu, MF_STRING, ID_TRAY_PAUSE, paused ? L"继续监听" : L"暂停监听");
    AppendMenuW(menu, MF_STRING, ID_TRAY_SETTINGS, L"设置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_CLEAR, L"清空历史");
    // 以管理员身份运行时，才能真正和提权程序（全屏游戏、管理员工具）互通输入。
    // 已经在管理员模式下就不再显示这一项。
    if (!elevated) {
        AppendMenuW(menu, MF_STRING, ID_TRAY_RESTART_ELEVATED, L"以管理员身份重启");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"退出");
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

} // namespace ClipSoul
