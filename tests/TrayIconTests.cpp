#include "TestHarness.h"
#include "ClipSoul/TrayIcon.h"

namespace {
int add_calls = 0;
int delete_calls = 0;
int fail_count = 0;
HICON first_icon = nullptr;
bool reused_icon = true;

BOOL WINAPI FakeNotifyIcon(DWORD operation, PNOTIFYICONDATAW data) {
    if (operation == NIM_ADD) {
        ++add_calls;
        if (!first_icon) first_icon = data->hIcon;
        else reused_icon = reused_icon && first_icon == data->hIcon;
        return add_calls > fail_count;
    }
    if (operation == NIM_DELETE) ++delete_calls;
    return TRUE;
}

void ResetFake(int failures) {
    add_calls = delete_calls = 0;
    fail_count = failures;
    first_icon = nullptr;
    reused_icon = true;
}
} // namespace

TEST_CASE(TrayIconRetriesFailuresAndStopsAfterSuccessWithoutReloadingIcon) {
    ResetFake(2);
    ClipSoul::TrayIcon tray(FakeNotifyIcon);
    const auto hwnd = reinterpret_cast<HWND>(1);
    REQUIRE(!tray.NeedsRetry());
    REQUIRE(!tray.Add(hwnd, WM_APP + 1));
    REQUIRE(tray.NeedsRetry());
    REQUIRE(!tray.Add(hwnd, WM_APP + 1));
    REQUIRE(tray.Add(hwnd, WM_APP + 1));
    REQUIRE(!tray.NeedsRetry());
    REQUIRE(tray.Add(hwnd, WM_APP + 1));
    REQUIRE_EQ(add_calls, 3);
    REQUIRE(reused_icon);
    tray.Remove();
    REQUIRE_EQ(delete_calls, 1);
    REQUIRE(!tray.NeedsRetry());
}

TEST_CASE(TrayIconCanRegisterAgainAfterExplorerRestart) {
    ResetFake(0);
    ClipSoul::TrayIcon tray(FakeNotifyIcon);
    const auto hwnd = reinterpret_cast<HWND>(1);
    REQUIRE(tray.Add(hwnd, WM_APP + 1));
    tray.Remove();
    fail_count = 2;
    REQUIRE(!tray.Add(hwnd, WM_APP + 1));
    REQUIRE(tray.NeedsRetry());
    REQUIRE(tray.Add(hwnd, WM_APP + 1));
    REQUIRE(!tray.NeedsRetry());
}

TEST_CASE(TrayIconShutdownCancelsPendingRetry) {
    ResetFake(10);
    ClipSoul::TrayIcon tray(FakeNotifyIcon);
    REQUIRE(!tray.Add(reinterpret_cast<HWND>(1), WM_APP + 1));
    tray.Remove();
    REQUIRE(!tray.NeedsRetry());
    REQUIRE_EQ(delete_calls, 0);
}
