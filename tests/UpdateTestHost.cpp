#include "ClipSoul/Update.h"
#include "ClipSoul/Version.h"

#include <fstream>
#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    if (const auto result = ClipSoul::HandleUpdateCommandLine(false)) return *result;
    const std::filesystem::path target = ClipSoul::CurrentExecutablePath();
    if (argc == 3 && std::wstring_view(argv[1]) == L"--download-smoke") {
        const auto progress = std::make_shared<ClipSoul::UpdateProgress>();
        const auto result = ClipSoul::DownloadUpdate(argv[2], target, progress);
        if (!result.package) {
            std::fwprintf(stderr, L"Download failed: %ls\n", result.error.c_str());
            return 1;
        }
        std::wprintf(L"Downloaded and verified %ls (%ls)\n", result.package->tag.c_str(), result.package->sha256.c_str());
        return 0;
    }
    if (argc == 2 && (std::wstring_view(argv[1]) == L"--stage-test" ||
                      std::wstring_view(argv[1]) == L"--stage-test-failure")) {
        auto package = std::make_shared<ClipSoul::UpdatePackage>();
        package->directory = target.parent_path() / L".clipsoul-update-{11111111-2222-3333-4444-555555555555}";
        std::filesystem::create_directory(package->directory);
        const auto payload = package->directory / L"ClipSoul.exe";
        std::filesystem::copy_file(target, payload);
        std::ofstream(payload, std::ios::binary | std::ios::app) << "updated test fixture";
        package->tag = ClipSoul::kClipSoulVersion;
        package->sha256 = ClipSoul::UpdateFileSha256(payload);
        std::ofstream expected(target.parent_path() / L"expected-sha256.txt");
        for (const wchar_t digit : package->sha256) expected.put(static_cast<char>(digit));
        expected.close();
        if (std::wstring_view(argv[1]) == L"--stage-test-failure") {
            std::ofstream(target.parent_path() / L"fail-new-startup") << "simulate initialization failure";
        }
        std::wstring error;
        if (!ClipSoul::StartUpdateHelper(package, target, error)) {
            std::wofstream(target.parent_path() / L"update-error.txt") << error;
            return 1;
        }
        Sleep(250);
        if (!std::filesystem::exists(payload) || std::filesystem::exists(package->directory / L"ClipSoul.previous.exe")) return 2;
        std::ofstream(target.parent_path() / L"update-waited.txt") << "parent still running";
        return 0;
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--cleanup-update" &&
        std::filesystem::exists(target.parent_path() / L"fail-new-startup")) return 1;
    // The restarted fixture only writes a marker; it never initializes App, hotkeys, or clipboard.
    ClipSoul::CompleteUpdateStartup();
    std::ofstream(target.parent_path() / L"update-restarted.txt") << "restarted";
    return 0;
}
