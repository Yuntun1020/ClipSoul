#include "ClipSoul/Update.h"
#include "ClipSoul/ReleaseVersion.h"
#include "ClipSoul/Version.h"

#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ClipSoul {
namespace {
namespace fs = std::filesystem;
using Http = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
struct CloseWinHandle { void operator()(HANDLE value) const { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); } };
using Handle = std::unique_ptr<void, CloseWinHandle>;
constexpr uint64_t kMaxUpdateBytes = 32 * 1024 * 1024;
constexpr wchar_t kPayloadName[] = L"ClipSoul.exe";
constexpr wchar_t kHelperName[] = L"UpdateHelper.exe";
constexpr wchar_t kBackupName[] = L"ClipSoul.previous.exe";
constexpr wchar_t kReadyName[] = L"startup.ready";
fs::path pending_cleanup;

[[noreturn]] void Fail(const char* message) { throw std::runtime_error(message); }

bool IsHex(std::wstring_view value) {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
    });
}

bool SamePath(const fs::path& left, const fs::path& right) {
    return _wcsicmp(left.lexically_normal().c_str(), right.lexically_normal().c_str()) == 0;
}

bool IsPlainPath(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Every redirect is revalidated. Never downgrade TLS or send requests to arbitrary hosts.
void DownloadFile(std::wstring url, const fs::path& destination, uint64_t limit,
                  const std::shared_ptr<UpdateProgress>& progress, bool report_progress) {
    Http session(WinHttpOpen(L"ClipSoul Update", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             nullptr, nullptr, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 15000)) Fail("network");
    for (int redirect = 0; redirect < 5; ++redirect) {
        if (progress->cancelled) Fail("cancelled");
        if (!IsAllowedUpdateUrl(url)) Fail("redirect");
        URL_COMPONENTS parts{sizeof(parts)};
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) Fail("url");
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring resource(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength) resource.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        Http connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0), WinHttpCloseHandle);
        if (!connection) Fail("network");
        Http request(WinHttpOpenRequest(connection.get(), L"GET", resource.c_str(), nullptr, nullptr,
                                        nullptr, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
            !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request.get(), nullptr)) Fail("network");
        DWORD status = 0, bytes = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                  nullptr, &status, &bytes, nullptr)) Fail("response");
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            bytes = 0;
            WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, nullptr, &bytes, nullptr);
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes > 16384) Fail("redirect");
            std::vector<wchar_t> location(bytes / sizeof(wchar_t) + 1);
            if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, location.data(), &bytes, nullptr)) Fail("redirect");
            url.assign(location.data());
            continue;
        }
        if (status != 200) Fail("response");
        DWORD total = 0;
        bytes = sizeof(total);
        WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            nullptr, &total, &bytes, nullptr);
        if (total > limit) Fail("size");
        std::ofstream file(destination, std::ios::binary | std::ios::trunc);
        if (!file) Fail("write");
        std::array<char, 65536> buffer{};
        uint64_t received = 0;
        for (;;) {
            if (progress->cancelled) Fail("cancelled");
            DWORD read = 0;
            if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read)) Fail("network");
            if (!read) break;
            received += read;
            if (received > limit) Fail("size");
            file.write(buffer.data(), read);
            if (!file) Fail("write");
            if (report_progress && total) progress->percent = static_cast<int>(std::min<uint64_t>(99, received * 100 / total));
        }
        file.close();
        if (!file || !received || (total && received != total)) Fail("incomplete");
        return;
    }
    Fail("redirect");
}

bool ImageMatchesRelease(const fs::path& path, const std::wstring& tag) {
    const auto version = ParseReleaseVersion(tag);
    if (!version) return false;
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (!size || size > 1024 * 1024) return false;
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    return VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) &&
        length >= sizeof(*info) && info->dwSignature == 0xFEEF04BD &&
        HIWORD(info->dwFileVersionMS) == (*version)[0] && LOWORD(info->dwFileVersionMS) == (*version)[1] &&
        HIWORD(info->dwFileVersionLS) == (*version)[2];
}

bool LaunchProcess(const fs::path& executable, const std::wstring& arguments,
                   HANDLE inherited_handle = nullptr, HANDLE* child_handle = nullptr) {
    std::wstring command = QuoteWindowsArgument(executable.wstring());
    if (!arguments.empty()) command += L" " + arguments;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    SIZE_T size = 0;
    std::vector<BYTE> attributes;
    if (inherited_handle) {
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attributes.resize(size);
        startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) return false;
        if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       &inherited_handle, sizeof(inherited_handle), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(startup.lpAttributeList);
            return false;
        }
    } else startup.StartupInfo.cb = sizeof(STARTUPINFOW);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr,
        inherited_handle != nullptr, CREATE_NO_WINDOW | (inherited_handle ? EXTENDED_STARTUPINFO_PRESENT : 0),
        nullptr, executable.parent_path().c_str(), &startup.StartupInfo, &process);
    if (startup.lpAttributeList) DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started) return false;
    CloseHandle(process.hThread);
    if (child_handle) *child_handle = process.hProcess;
    else CloseHandle(process.hProcess);
    return true;
}

int RunUpdateHelper(const fs::path& target, std::wstring_view hash, HANDLE parent, bool show_errors) {
    Handle parent_handle(parent);
    const auto directory = fs::path(CurrentExecutablePath()).parent_path();
    if (!IsUpdateDirectory(directory, target) || !IsHex(hash)) return 2;
    std::array<wchar_t, 32768> parent_image{};
    DWORD size = static_cast<DWORD>(parent_image.size());
    if (!parent || !QueryFullProcessImageNameW(parent, 0, parent_image.data(), &size) ||
        !SamePath(fs::path(std::wstring(parent_image.data(), size)), target)) return 2;
    // Wait for the real process handle, not a PID that could be reused. Never kill the application.
    if (WaitForSingleObject(parent, 30000) != WAIT_OBJECT_0) return 3;
    parent_handle.reset();
    std::wstring error;
    const auto original_hash = UpdateFileSha256(target);
    const bool success = ReplaceAndRestartUpdate(target, directory / kPayloadName, directory / kBackupName,
        hash, [&] {
            HANDLE child_raw = nullptr;
            if (!LaunchProcess(target, L"--cleanup-update " + QuoteWindowsArgument(directory.wstring()), nullptr, &child_raw)) return false;
            Handle child(child_raw);
            // Keep the backup until the replacement acknowledges successful initialization.
            for (int attempt = 0; attempt < 300; ++attempt) {
                if (fs::exists(directory / kReadyName)) return true;
                if (WaitForSingleObject(child.get(), 100) == WAIT_OBJECT_0) return false;
            }
            return fs::exists(directory / kReadyName);
        }, error);
    if (!success) {
        // Restart the retained original after replacement/relaunch failure.
        if (!original_hash.empty() && UpdateFileSha256(target) == original_hash) LaunchProcess(target, L"");
        if (show_errors) MessageBoxW(nullptr, (error + L"\n旧版程序和数据已保留，请重试更新。").c_str(), L"ClipSoul 更新失败", MB_ICONWARNING);
    }
    return success ? 0 : 1;
}
} // namespace

std::wstring CurrentExecutablePath() {
    std::vector<wchar_t> buffer(32768);
    const DWORD size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    return size && size < buffer.size() ? std::wstring(buffer.data(), size) : L"";
}

std::wstring QuoteWindowsArgument(std::wstring_view value) {
    std::wstring quoted = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') { ++slashes; continue; }
        quoted.append(slashes * (ch == L'\"' ? 2 : 1), L'\\');
        if (ch == L'\"') quoted += L'\\';
        quoted += ch;
        slashes = 0;
    }
    quoted.append(slashes * 2, L'\\');
    return quoted + L'\"';
}

std::optional<std::wstring> ParseUpdateChecksum(std::string_view manifest) {
    std::istringstream lines{std::string(manifest)};
    std::string line;
    std::optional<std::wstring> result;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string hash, filename, extra;
        if (!(fields >> hash >> filename)) continue;
        if (filename != "ClipSoul.exe" && filename != "*ClipSoul.exe") continue;
        if (result || fields >> extra) return std::nullopt;
        std::wstring wide(hash.begin(), hash.end());
        std::transform(wide.begin(), wide.end(), wide.begin(), [](wchar_t ch) { return static_cast<wchar_t>(towlower(ch)); });
        if (!IsHex(wide)) return std::nullopt;
        result = std::move(wide);
    }
    return result;
}

std::wstring UpdateFileSha256(const fs::path& path) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    std::ifstream file(path, std::ios::binary);
    std::array<char, 65536> buffer{};
    bool ok = file.is_open();
    while (file && ok) {
        file.read(buffer.data(), buffer.size());
        const auto count = file.gcount();
        if (count > 0) ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(count), 0) >= 0;
    }
    ok = ok && file.eof();
    std::array<BYTE, 32> digest{};
    ok = ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return {};
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring result;
    for (BYTE byte : digest) { result += digits[byte >> 4]; result += digits[byte & 15]; }
    return result;
}

bool IsAllowedUpdateUrl(std::wstring_view url) {
    const std::wstring text(url);
    URL_COMPONENTS parts{sizeof(parts)};
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(text.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS ||
        parts.nPort != INTERNET_DEFAULT_HTTPS_PORT || parts.dwUserNameLength || parts.dwPasswordLength) return false;
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::transform(host.begin(), host.end(), host.begin(), [](wchar_t ch) { return static_cast<wchar_t>(towlower(ch)); });
    return host == L"github.com" || host == L"release-assets.githubusercontent.com" || host == L"objects.githubusercontent.com";
}

bool IsUpdateDirectory(const fs::path& directory, const fs::path& target) {
    const auto name = directory.filename().wstring();
    if (!directory.is_absolute() || !target.is_absolute() || _wcsicmp(target.extension().c_str(), L".exe") != 0 ||
        !SamePath(directory.parent_path(), target.parent_path()) || !name.starts_with(L".clipsoul-update-{") ||
        name.size() != 55 || name.back() != L'}' || !IsPlainPath(directory)) return false;
    for (size_t i = 18; i < 54; ++i) {
        const wchar_t ch = name[i];
        if (!iswxdigit(ch) && ch != L'-') return false;
    }
    return true;
}

void CleanupUpdateDirectory(const fs::path& directory, const fs::path& target) {
    if (!IsUpdateDirectory(directory, target)) return;
    // In the restarted process the helper must exit before removing its ready marker or backup.
    for (const auto* name : {kHelperName, kPayloadName, kBackupName, L"SHA256SUMS.txt", kReadyName}) {
        const auto path = directory / name;
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) break;
            if (attempt == 19) return; // Retain recovery files if the helper is still active.
            Sleep(50);
        }
    }
    RemoveDirectoryW(directory.c_str());
}

UpdatePackage::~UpdatePackage() {
    if (!handed_off && !directory.empty()) CleanupUpdateDirectory(directory, directory.parent_path() / L"ClipSoul.exe");
}

UpdateDownloadResult DownloadUpdate(const std::wstring& tag, const fs::path& target,
                                     const std::shared_ptr<UpdateProgress>& progress) {
    try {
        if (!ParseReleaseVersion(tag) || ParseReleaseVersion(tag) < ParseReleaseVersion(kClipSoulVersion)) {
            return {{}, L"版本无效，请重新检查"};
        }
        GUID guid{};
        if (FAILED(CoCreateGuid(&guid))) Fail("directory");
        wchar_t name[40]{};
        StringFromGUID2(guid, name, static_cast<int>(std::size(name)));
        auto package = std::make_shared<UpdatePackage>();
        const auto directory = target.parent_path() / (std::wstring(L".clipsoul-update-") + name);
        package->tag = tag;
        if (!CreateDirectoryW(directory.c_str(), nullptr)) return {{}, L"无法写入程序目录，请以管理员身份重试"};
        package->directory = directory;
        const std::wstring base = std::wstring(kClipSoulProjectUrl) + L"/releases/download/" + tag + L"/";
        DownloadFile(base + L"SHA256SUMS.txt", package->directory / L"SHA256SUMS.txt", 16384, progress, false);
        std::ifstream manifest(package->directory / L"SHA256SUMS.txt", std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(manifest)), {});
        const auto checksum = ParseUpdateChecksum(content);
        if (!checksum) return {{}, L"校验文件无效，请稍后重试"};
        package->sha256 = *checksum;
        DownloadFile(base + kPayloadName, package->directory / kPayloadName, kMaxUpdateBytes, progress, true);
        if (UpdateFileSha256(package->directory / kPayloadName) != package->sha256 ||
            !ImageMatchesRelease(package->directory / kPayloadName, tag)) return {{}, L"文件校验失败，旧版未改动"};
        progress->percent = 100;
        return {std::move(package), {}};
    } catch (...) {
        return {{}, progress->cancelled ? L"更新已取消" : L"下载失败，请重试"};
    }
}

bool StartUpdateHelper(const std::shared_ptr<UpdatePackage>& package, const fs::path& target, std::wstring& error) {
    if (!package || !IsUpdateDirectory(package->directory, target) || !IsHex(package->sha256) ||
        !SamePath(CurrentExecutablePath(), target) ||
        UpdateFileSha256(package->directory / kPayloadName) != package->sha256 ||
        !ImageMatchesRelease(package->directory / kPayloadName, package->tag)) {
        error = L"更新文件失效，请重试";
        return false;
    }
    const auto helper = package->directory / kHelperName;
    if (!CopyFileW(target.c_str(), helper.c_str(), TRUE)) { error = L"无法准备更新助手"; return false; }
    HANDLE parent_raw = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &parent_raw,
                          SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)) {
        error = L"无法准备更新进程";
        return false;
    }
    Handle parent(parent_raw);
    const std::wstring args = L"--apply-update " + QuoteWindowsArgument(target.wstring()) + L" " +
        QuoteWindowsArgument(package->sha256) + L" " + std::to_wstring(reinterpret_cast<uintptr_t>(parent.get()));
    if (!LaunchProcess(helper, args, parent.get())) { error = L"无法启动更新助手，旧版未改动"; return false; }
    package->handed_off = true;
    return true;
}

bool ReplaceAndRestartUpdate(const fs::path& target, const fs::path& staged, const fs::path& backup,
                             std::wstring_view expected_sha256, const std::function<bool()>& restart,
                             std::wstring& error) {
    if (!IsHex(expected_sha256) || UpdateFileSha256(staged) != expected_sha256 ||
        !IsPlainPath(target) || !IsPlainPath(staged) || SamePath(target, staged) ||
        SamePath(target, backup) || SamePath(staged, backup) || fs::exists(backup)) {
        error = L"更新文件校验失败或备份路径不可用";
        return false;
    }
    bool replaced = false;
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (ReplaceFileW(target.c_str(), staged.c_str(), backup.c_str(), 0, nullptr, nullptr)) { replaced = true; break; }
        const DWORD failure = GetLastError();
        // ReplaceFile may move the original before a later step fails. Restore it before returning.
        if (!fs::exists(target) && fs::exists(backup)) MoveFileExW(backup.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH);
        if (failure != ERROR_SHARING_VIOLATION && failure != ERROR_ACCESS_DENIED) break;
        Sleep(100);
    }
    if (!replaced) { error = L"替换失败，旧版已保留"; return false; }
    bool restarted = false;
    try { restarted = restart(); } catch (...) { /* Roll back just as for a failed launch. */ }
    if (restarted) return true;
    if (!ReplaceFileW(target.c_str(), backup.c_str(), nullptr, 0, nullptr, nullptr)) {
        error = L"重启失败，旧版备份保留在 " + backup.wstring();
    } else error = L"重启失败，已恢复旧版";
    return false;
}

std::optional<int> HandleUpdateCommandLine(bool show_errors) {
    int count = 0;
    LPWSTR* raw = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!raw) return std::nullopt;
    std::vector<std::wstring> args(raw, raw + count);
    LocalFree(raw);
    if (count > 1 && args[1] == L"--apply-update") {
        if (count != 5) return 2;
        try {
            size_t end = 0;
            const auto value = std::stoull(args[4], &end);
            if (end != args[4].size() || !value) return 2;
            return RunUpdateHelper(args[2], args[3], reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value)), show_errors);
        } catch (...) { return 2; }
    }
    if (count == 3 && args[1] == L"--cleanup-update" && IsUpdateDirectory(args[2], CurrentExecutablePath())) pending_cleanup = args[2];
    return std::nullopt;
}

void CompleteUpdateStartup() {
    if (pending_cleanup.empty()) return;
    const auto directory = std::exchange(pending_cleanup, {});
    std::ofstream ready(directory / kReadyName, std::ios::binary);
    ready << "ready";
    ready.close();
    if (!ready) return;
    CleanupUpdateDirectory(directory, CurrentExecutablePath());
}
} // namespace ClipSoul
