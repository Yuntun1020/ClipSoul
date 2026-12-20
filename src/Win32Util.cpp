#include "ClipSoul/Win32Util.h"

#include "ClipSoul/HistoryStore.h"
#include "ClipSoul/PopupLayout.h"
#include "ClipSoul/ProcessElevation.h"
#include "ClipSoul/StorageConfig.h"
#include "ClipSoul/TextUtil.h"

#include <ShlObj.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

namespace ClipSoul {
namespace {
std::filesystem::path StorageConfigPath() {
    return ExecutableDir() / L"clipsoul.storage";
}

COLORREF ColorRefFromHex(uint32_t rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}
} // namespace


std::filesystem::path ExecutableDir() {
    std::vector<wchar_t> buffer(MAX_PATH);
    DWORD length = 0;
    for (;;) {
        length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return std::filesystem::current_path();
        }
        if (length < buffer.size() - 1) {
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
}

std::filesystem::path DefaultStorageDir() {
    return ExecutableDir();
}


std::filesystem::path LoadStorageDir() {
    std::string bytes;
    std::ifstream file(StorageConfigPath(), std::ios::binary);
    if (file) {
        bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    const std::wstring configured = Utf8ToWide(bytes);
    auto storage_dir = ResolveStorageDirectory(configured, DefaultStorageDir());
    std::filesystem::create_directories(storage_dir);
    return storage_dir;
}

bool SaveStorageDir(const std::filesystem::path& storage_dir) {
    try {
        std::filesystem::create_directories(storage_dir);
        std::ofstream file(StorageConfigPath(), std::ios::binary | std::ios::trunc);
        if (!file) {
            return false;
        }
        const auto bytes = WideToUtf8(SerializeStorageDirectory(storage_dir));
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return file.good();
    } catch (...) {
        return false;
    }
}

std::wstring FormatWin32Error(DWORD error) {
    wchar_t* buffer = nullptr;
    const DWORD count = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                           FORMAT_MESSAGE_IGNORE_INSERTS,
                                       nullptr, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring message = count ? std::wstring(buffer, count) : L"Unknown error";
    if (buffer) {
        LocalFree(buffer);
    }
    return message;
}

void EnableDpiAwareness() {
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        auto* set_context = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (set_context && set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            return;
        }
    }
    SetProcessDPIAware();
}

void SetModernWindowAttributes(HWND hwnd) {
    const bool system_dark = IsSystemDarkTheme();
    const auto material = ResolveWindowMaterialPolicy();

    if (material.immersive_dark_mode) {
        const BOOL dark = system_dark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    }

    if (material.rounded_corners) {
        const DWORD corner = DWMWCP_ROUND;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    }

    (void)material.system_backdrop;
}

void SetPopupWindowChromeAttributes(HWND hwnd) {
    SetPopupWindowChromeAttributes(hwnd, 0);
}

void SetPopupWindowChromeAttributes(HWND hwnd, int theme_mode) {
    const DWMNCRENDERINGPOLICY non_client_policy = DWMNCRP_DISABLED;
    DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &non_client_policy, sizeof(non_client_policy));

    const BOOL dark = ThemeModeResolvesDarkChrome(theme_mode, IsSystemDarkTheme()) ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    const DWORD corner = PopupWindowShouldUseDwmAntialiasedFrame() ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    const auto palette = ResolvePopupThemePalette(theme_mode, IsSystemDarkTheme());
    const COLORREF border_color = PopupWindowShouldUseDwmAntialiasedFrame()
                                      ? ColorRefFromHex(palette.border_selected)
                                      : DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border_color, sizeof(border_color));
}

namespace {
// Reading the registry costs three syscalls, and IsSystemDarkTheme() is called from paint-time code
// (palette resolution, icon tinting, WM_CTLCOLOREDIT). Cache the answer and only re-read it when the
// shell tells us the personalization settings changed (WM_SETTINGCHANGE / WM_THEMECHANGED).
bool g_system_dark_theme = false;
bool g_system_dark_theme_valid = false;
} // namespace

bool IsSystemDarkTheme() {
    if (g_system_dark_theme_valid) {
        return g_system_dark_theme;
    }

    bool dark = false;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        DWORD value = 1;
        DWORD size = sizeof(value);
        const bool ok = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                                         reinterpret_cast<LPBYTE>(&value), &size) == ERROR_SUCCESS;
        dark = ok && value == 0;
        RegCloseKey(key);
    }

    g_system_dark_theme = dark;
    g_system_dark_theme_valid = true;
    return dark;
}

void InvalidateSystemDarkTheme() {
    g_system_dark_theme_valid = false;
}

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"ClipSoul";
constexpr wchar_t kTaskName[] = L"ClipSoul";

// 计划任务名：ClipSoul（根目录）。以管理员权限运行时用它自启，好处是不弹 UAC。
// HKCU\...\Run 做不到这一点 —— 那里的启动项总是以发起者的普通权限运行。
bool RunStartupTaskExists();

// Full path of the running executable. GetModuleFileNameW truncates silently when the buffer is too
// small, and the manifest declares longPathAware, so grow the buffer instead of trusting MAX_PATH.
std::wstring ModuleFilePath() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            return std::wstring(buffer.data(), length);
        }
        buffer.resize(buffer.size() * 2);
    }
}

// Runs a command line and reports its exit code. A timeout is a failure: reading the exit code of a
// still-running process would only return STILL_ACTIVE and be mistaken for a real error code.
bool RunCommandAndWait(std::wstring command, DWORD timeout_ms, DWORD& exit_code) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &process)) {
        return false;
    }
    const DWORD wait = WaitForSingleObject(process.hProcess, timeout_ms);
    bool completed = false;
    if (wait == WAIT_OBJECT_0) {
        completed = GetExitCodeProcess(process.hProcess, &exit_code) != FALSE;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return completed;
}

bool RunStartupTask(const std::wstring& executable_path) {
    DWORD exit_code = 1;
    return RunCommandAndWait(BuildStartupTaskCommandLine(executable_path), 5000, exit_code) && exit_code == 0;
}

bool DeleteStartupTask() {
    std::wstring command = L"schtasks /Delete /F /TN \"" + std::wstring(kTaskName) + L"\"";
    DWORD exit_code = 1;
    const bool completed = RunCommandAndWait(std::move(command), 5000, exit_code);
    // 任务本就不存在时 schtasks 返回非 0，对「关掉自启」这个意图来说算成功。
    return (completed && exit_code == 0) || !RunStartupTaskExists();
}

bool RunStartupTaskExists() {
    std::wstring command = L"schtasks /Query /TN \"" + std::wstring(kTaskName) + L"\"";
    DWORD exit_code = 1;
    return RunCommandAndWait(std::move(command), 5000, exit_code) && exit_code == 0;
}

bool RunKeyExists() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    const bool exists =
        RegQueryValueExW(key, kRunValue, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return exists;
}

bool SetRunKey(bool enabled) {
    if (!enabled) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
            return true; // 键不存在 = 已经没在自启。
        }
        const bool ok = RegDeleteValueW(key, kRunValue) == ERROR_SUCCESS ||
                        GetLastError() == ERROR_FILE_NOT_FOUND;
        RegCloseKey(key);
        return ok;
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) !=
        ERROR_SUCCESS) {
        return false;
    }
    const std::wstring path = ModuleFilePath();
    if (path.empty()) {
        RegCloseKey(key);
        return false;
    }
    const bool ok =
        RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(path.c_str()),
                       static_cast<DWORD>((path.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

} // namespace

std::wstring BuildStartupTaskCommandLine(const std::wstring& executable_path) {
    // 用 schtasks 而不是 Task Scheduler COM：少一层 COM 样板，也不引入 taskschd 依赖。
    // /RL HIGHEST 就是「以最高权限运行」，/SC ONLOGON 是登录时触发。
    //
    // schtasks 的 /TR 值本身要是一个带引号的命令行。CreateProcess 会先解析一层，所以这里必须
    // 写成 \"...\"：只加一层引号的话，路径含空格（Program Files）时会变成两个紧邻的引号，
    // schtasks 解析失败，开机自启静默失效。
    return L"schtasks /Create /F /TN \"" + std::wstring(kTaskName) + L"\" /TR \"\\\"" + executable_path +
           L"\\\"\" /SC ONLOGON /RL HIGHEST";
}

bool SetStartWithWindows(bool enabled) {
    if (!enabled) {
        // 两种自启方式都清掉：用户可能先普通运行、后管理员运行，两边各留过一份。
        const bool task_ok = DeleteStartupTask();
        const bool key_ok = SetRunKey(false);
        return task_ok && key_ok;
    }

    const std::wstring path = ModuleFilePath();
    if (path.empty()) {
        return false;
    }

    if (IsProcessElevated()) {
        // 管理员运行：用计划任务自启，登录后直接以最高权限启动，不弹 UAC。
        // 同时清掉旧的 Run 键，避免出现两份自启。清理失败就不要建任务，否则会双份自启。
        if (!SetRunKey(false)) {
            return false;
        }
        return RunStartupTask(path);
    }

    // 普通权限：只能用 HKCU 的 Run 键。此时自启项也是普通权限 —— 这正是需要
    // 「以管理员身份重启」的原因：提权后才能和提权程序互通输入。
    return SetRunKey(true);
}

bool GetStartWithWindows() {
    // 计划任务或 Run 键任一存在，就算启用了自启。
    return RunStartupTaskExists() || RunKeyExists();
}

bool RelaunchSelfElevated() {
    const std::wstring path = ModuleFilePath();
    if (path.empty()) {
        return false;
    }
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    info.lpFile = path.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        // 用户在 UAC 提示里点了「否」时也会走到这里：不是错误，只是没提权。
        return false;
    }
    if (info.hProcess) {
        CloseHandle(info.hProcess);
    }
    return true;
}

std::wstring KindLabel(int kind) {
    switch (static_cast<ClipboardKind>(kind)) {
    case ClipboardKind::Text:
    case ClipboardKind::Html:
        return L"文本";
    case ClipboardKind::Image:
        return L"图片";
    case ClipboardKind::Files:
        return L"文件";
    case ClipboardKind::Link:
        return L"链接";
    }
    return L"文本";
}

} // namespace ClipSoul
