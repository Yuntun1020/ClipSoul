#include "TestHarness.h"
#include "ClipSoul/Update.h"

#include <shellapi.h>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
namespace fs = std::filesystem;
struct UpdateFiles {
    fs::path directory;
    fs::path target;
    fs::path staged;
    fs::path backup;
    UpdateFiles() {
        static unsigned counter = 0;
        directory = fs::temp_directory_path() / (L"ClipSoulUpdateTests-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++counter));
        fs::create_directory(directory);
        target = directory / L"剪贴板 old.exe";
        staged = directory / L"new.exe";
        backup = directory / L"old.backup.exe";
        std::ofstream(target, std::ios::binary) << "old application";
        std::ofstream(staged, std::ios::binary) << "new application";
        std::ofstream(directory / L"clipsoul.db", std::ios::binary) << "user data";
    }
    ~UpdateFiles() { std::error_code error; fs::remove_all(directory, error); }
};
std::string Read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}
} // namespace

TEST_CASE(UpdateChecksumRequiresExactlyOneValidExecutableEntry) {
    const std::string hash(64, 'A');
    REQUIRE_EQ(*ClipSoul::ParseUpdateChecksum(hash + "  ClipSoul.exe\r\n"), std::wstring(64, L'a'));
    REQUIRE(ClipSoul::ParseUpdateChecksum(hash + " *ClipSoul.exe\n"));
    REQUIRE(!ClipSoul::ParseUpdateChecksum("abc  ClipSoul.exe\n"));
    REQUIRE(!ClipSoul::ParseUpdateChecksum(std::string(64, 'g') + "  ClipSoul.exe\n"));
    REQUIRE(!ClipSoul::ParseUpdateChecksum(hash + "  ../ClipSoul.exe\n"));
    REQUIRE(!ClipSoul::ParseUpdateChecksum(hash + "  ClipSoul.exe extra\n"));
    REQUIRE(!ClipSoul::ParseUpdateChecksum(hash + "  ClipSoul.exe\n" + hash + "  ClipSoul.exe\n"));
}

TEST_CASE(UpdateSha256UsesWindowsProviderAndMatchesKnownDigest) {
    UpdateFiles files;
    std::ofstream(files.staged, std::ios::binary | std::ios::trunc) << "abc";
    REQUIRE_EQ(ClipSoul::UpdateFileSha256(files.staged), L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    REQUIRE(ClipSoul::UpdateFileSha256(files.directory / L"missing").empty());
}

TEST_CASE(UpdateDownloadsAllowOnlyOfficialHttpsHosts) {
    REQUIRE(ClipSoul::IsAllowedUpdateUrl(L"https://github.com/Yuntun1020/ClipSoul/releases/download/v2.2.0/ClipSoul.exe"));
    REQUIRE(ClipSoul::IsAllowedUpdateUrl(L"https://release-assets.githubusercontent.com/path?signature=example"));
    REQUIRE(!ClipSoul::IsAllowedUpdateUrl(L"http://github.com/file"));
    REQUIRE(!ClipSoul::IsAllowedUpdateUrl(L"https://github.com.example.com/file"));
    REQUIRE(!ClipSoul::IsAllowedUpdateUrl(L"https://example.com/file"));
    REQUIRE(!ClipSoul::IsAllowedUpdateUrl(L"https://github.com:8443/file"));
    REQUIRE(!ClipSoul::IsAllowedUpdateUrl(L"https://user:password@github.com/file"));
}

TEST_CASE(UpdateCommandArgumentsRoundTripSpacesQuotesUnicodeAndTrailingSlashes) {
    const std::vector<std::wstring> values{L"", L"C:\\Program Files\\剪贴板\\", L"quotes\"and\\slashes\\", L"a & b"};
    std::wstring command = L"program.exe";
    for (const auto& value : values) command += L" " + ClipSoul::QuoteWindowsArgument(value);
    int count = 0;
    auto args = CommandLineToArgvW(command.c_str(), &count);
    REQUIRE(args);
    REQUIRE_EQ(count, static_cast<int>(values.size() + 1));
    for (size_t i = 0; i < values.size(); ++i) REQUIRE_EQ(std::wstring(args[i + 1]), values[i]);
    LocalFree(args);
}

TEST_CASE(UpdateReplacementPreservesUserFilesAndKeepsBackup) {
    UpdateFiles files;
    bool restarted = false;
    std::wstring error;
    REQUIRE(ClipSoul::ReplaceAndRestartUpdate(files.target, files.staged, files.backup,
        ClipSoul::UpdateFileSha256(files.staged), [&] { restarted = true; return true; }, error));
    REQUIRE(restarted);
    REQUIRE_EQ(Read(files.target), "new application");
    REQUIRE_EQ(Read(files.backup), "old application");
    REQUIRE_EQ(Read(files.directory / L"clipsoul.db"), "user data");
}

TEST_CASE(UpdateRelaunchFailureRestoresOriginalExecutable) {
    UpdateFiles files;
    std::wstring error;
    REQUIRE(!ClipSoul::ReplaceAndRestartUpdate(files.target, files.staged, files.backup,
        ClipSoul::UpdateFileSha256(files.staged), [] { return false; }, error));
    REQUIRE_EQ(Read(files.target), "old application");
    REQUIRE(!error.empty());
    REQUIRE_EQ(Read(files.directory / L"clipsoul.db"), "user data");
}

TEST_CASE(UpdateUnexpectedLaunchExceptionStillRestoresOriginal) {
    UpdateFiles files;
    std::wstring error;
    REQUIRE(!ClipSoul::ReplaceAndRestartUpdate(files.target, files.staged, files.backup,
        ClipSoul::UpdateFileSha256(files.staged), []() -> bool { throw std::runtime_error("launch failed"); }, error));
    REQUIRE_EQ(Read(files.target), "old application");
}

TEST_CASE(UpdateInvalidHashCannotReplaceOrRestart) {
    UpdateFiles files;
    bool restarted = false;
    std::wstring error;
    REQUIRE(!ClipSoul::ReplaceAndRestartUpdate(files.target, files.staged, files.backup,
        std::wstring(64, L'0'), [&] { restarted = true; return true; }, error));
    REQUIRE(!restarted);
    REQUIRE_EQ(Read(files.target), "old application");
    REQUIRE(!fs::exists(files.backup));
}

TEST_CASE(UpdateDoesNotOverwriteExistingBackup) {
    UpdateFiles files;
    std::ofstream(files.backup, std::ios::binary) << "previous recovery file";
    std::wstring error;
    REQUIRE(!ClipSoul::ReplaceAndRestartUpdate(files.target, files.staged, files.backup,
        ClipSoul::UpdateFileSha256(files.staged), [] { return true; }, error));
    REQUIRE_EQ(Read(files.backup), "previous recovery file");
    REQUIRE_EQ(Read(files.target), "old application");
}

TEST_CASE(UpdateCleanupRefusesUnrelatedOrParentDirectories) {
    UpdateFiles files;
    ClipSoul::CleanupUpdateDirectory(files.directory, files.target);
    REQUIRE(fs::exists(files.target));
    REQUIRE(!ClipSoul::IsUpdateDirectory(files.directory, files.target));
    REQUIRE(!ClipSoul::IsUpdateDirectory(files.directory / L"..", files.target));
}

TEST_CASE(UpdateHelperWaitsForParentThenReplacesAndRestartsARealProcess) {
    UpdateFiles files;
    const auto host = fs::path(ClipSoul::CurrentExecutablePath()).parent_path() / L"clipsoul_update_test_host.exe";
    REQUIRE(fs::exists(host));
    fs::copy_file(host, files.target, fs::copy_options::overwrite_existing);
    std::wstring command = ClipSoul::QuoteWindowsArgument(files.target.wstring()) + L" --stage-test";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    REQUIRE(CreateProcessW(files.target.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, files.directory.c_str(), &startup, &process));
    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, 10000);
    DWORD code = 99;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    REQUIRE_EQ(waited, WAIT_OBJECT_0);
    REQUIRE_EQ(code, 0u);
    const auto restarted = files.directory / L"update-restarted.txt";
    for (int attempt = 0; attempt < 200 && !fs::exists(restarted); ++attempt) Sleep(50);
    REQUIRE(fs::exists(files.directory / L"update-waited.txt"));
    REQUIRE(fs::exists(restarted));
    const auto expected = Read(files.directory / L"expected-sha256.txt");
    REQUIRE_EQ(ClipSoul::UpdateFileSha256(files.target), std::wstring(expected.begin(), expected.end()));
    REQUIRE(ClipSoul::UpdateFileSha256(files.target) != ClipSoul::UpdateFileSha256(host));
    REQUIRE_EQ(Read(files.directory / L"clipsoul.db"), "user data");
    REQUIRE(!fs::exists(files.directory / L".clipsoul-update-{11111111-2222-3333-4444-555555555555}"));
}

TEST_CASE(UpdateHelperRestoresAndRestartsOriginalWhenNewProcessFailsInitialization) {
    UpdateFiles files;
    const auto host = fs::path(ClipSoul::CurrentExecutablePath()).parent_path() / L"clipsoul_update_test_host.exe";
    fs::copy_file(host, files.target, fs::copy_options::overwrite_existing);
    std::wstring command = ClipSoul::QuoteWindowsArgument(files.target.wstring()) + L" --stage-test-failure";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    REQUIRE(CreateProcessW(files.target.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW, nullptr, files.directory.c_str(), &startup, &process));
    CloseHandle(process.hThread);
    const DWORD waited = WaitForSingleObject(process.hProcess, 10000);
    CloseHandle(process.hProcess);
    REQUIRE_EQ(waited, WAIT_OBJECT_0);
    const auto restarted = files.directory / L"update-restarted.txt";
    for (int attempt = 0; attempt < 200 && !fs::exists(restarted); ++attempt) Sleep(50);
    REQUIRE(fs::exists(restarted));
    REQUIRE_EQ(ClipSoul::UpdateFileSha256(files.target), ClipSoul::UpdateFileSha256(host));
    REQUIRE_EQ(Read(files.directory / L"clipsoul.db"), "user data");
}

TEST_CASE(UpdateDownloadRejectsInvalidTagsBeforeNetworkOrStaging) {
    UpdateFiles files;
    const auto progress = std::make_shared<ClipSoul::UpdateProgress>();
    auto result = ClipSoul::DownloadUpdate(L"../../wrong", files.target, progress);
    REQUIRE(!result.package);
    REQUIRE(!result.error.empty());
    result = ClipSoul::DownloadUpdate(L"v0.0.1", files.target, progress);
    REQUIRE(!result.package);
    REQUIRE_EQ(Read(files.target), "old application");
}

TEST_CASE(UpdateCancelledDownloadRemovesItsStagingDirectory) {
    UpdateFiles files;
    const auto progress = std::make_shared<ClipSoul::UpdateProgress>();
    progress->cancelled = true;
    const auto result = ClipSoul::DownloadUpdate(L"v999.0.0", files.target, progress);
    REQUIRE(!result.package);
    REQUIRE(!result.error.empty());
    for (const auto& entry : fs::directory_iterator(files.directory)) {
        REQUIRE(!entry.path().filename().wstring().starts_with(L".clipsoul-update-"));
    }
}
