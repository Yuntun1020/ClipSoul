#pragma once

#include <Windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace ClipSoul {

struct UpdateProgress {
    std::atomic<int> percent{-1};
    std::atomic<bool> cancelled{false};
};

struct UpdatePackage {
    std::filesystem::path directory;
    std::wstring tag;
    std::wstring sha256;
    bool handed_off = false;
    ~UpdatePackage();
};

struct UpdateDownloadResult {
    std::shared_ptr<UpdatePackage> package;
    std::wstring error;
};

std::wstring CurrentExecutablePath();
std::wstring QuoteWindowsArgument(std::wstring_view value);
std::optional<std::wstring> ParseUpdateChecksum(std::string_view manifest);
std::wstring UpdateFileSha256(const std::filesystem::path& path);
bool IsAllowedUpdateUrl(std::wstring_view url);
bool IsUpdateDirectory(const std::filesystem::path& directory, const std::filesystem::path& target);
void CleanupUpdateDirectory(const std::filesystem::path& directory, const std::filesystem::path& target);

UpdateDownloadResult DownloadUpdate(const std::wstring& tag, const std::filesystem::path& target,
                                     const std::shared_ptr<UpdateProgress>& progress);
bool StartUpdateHelper(const std::shared_ptr<UpdatePackage>& package,
                       const std::filesystem::path& target, std::wstring& error);
// Called before normal application initialization. Returns a helper exit code when applicable.
std::optional<int> HandleUpdateCommandLine(bool show_errors = true);
// A replacement acknowledges readiness only after application initialization succeeds.
void CompleteUpdateStartup();

// Shared by the helper and filesystem tests. The callback must launch the exact target path.
bool ReplaceAndRestartUpdate(const std::filesystem::path& target,
                             const std::filesystem::path& staged,
                             const std::filesystem::path& backup,
                             std::wstring_view expected_sha256,
                             const std::function<bool()>& restart, std::wstring& error);

} // namespace ClipSoul
