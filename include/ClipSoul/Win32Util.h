#pragma once

#include <Windows.h>

#include <filesystem>
#include <string>

namespace ClipSoul {

std::filesystem::path ExecutableDir();
std::filesystem::path DefaultStorageDir();
std::filesystem::path LoadStorageDir();
bool SaveStorageDir(const std::filesystem::path& storage_dir);
std::wstring FormatWin32Error(DWORD error);
void EnableDpiAwareness();
void SetModernWindowAttributes(HWND hwnd);
void SetPopupWindowChromeAttributes(HWND hwnd);
void SetPopupWindowChromeAttributes(HWND hwnd, int theme_mode);
bool IsSystemDarkTheme();
// Drops the cached answer; call when the shell reports a personalization change.
void InvalidateSystemDarkTheme();
bool SetStartWithWindows(bool enabled);
bool GetStartWithWindows();
// Builds the schtasks /Create command line used for elevated autostart. Exposed so the nested
// quoting of the /TR value can be unit tested: a missing escape silently breaks autostart for any
// executable path that contains spaces.
std::wstring BuildStartupTaskCommandLine(const std::wstring& executable_path);
std::wstring KindLabel(int kind);

// Relaunches this executable through the "runas" verb. Returns false when the user declines UAC.
bool RelaunchSelfElevated();

} // namespace ClipSoul
