#include "ClipSoul/StartupTask.h"

#include <Windows.h>
#include <sddl.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <new>
#include <vector>

namespace ClipSoul {
namespace {
using Microsoft::WRL::ComPtr;
using Bstr = std::unique_ptr<wchar_t, decltype(&SysFreeString)>;

Bstr MakeBstr(const std::wstring& text) {
    Bstr result(SysAllocStringLen(text.data(), static_cast<UINT>(text.size())), SysFreeString);
    if (!result) throw std::bad_alloc();
    return result;
}

class ComScope {
public:
    ComScope() : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~ComScope() { if (SUCCEEDED(result_)) CoUninitialize(); }
    bool Ready() const { return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE; }
private:
    HRESULT result_;
};

HRESULT OpenTaskFolder(ComPtr<ITaskFolder>& folder) {
    ComPtr<ITaskService> service;
    HRESULT result = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&service));
    if (FAILED(result)) return result;
    VARIANT empty{};
    result = service->Connect(empty, empty, empty, empty);
    if (FAILED(result)) return result;
    return service->GetFolder(MakeBstr(L"\\").get(), &folder);
}

std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> bytes(size);
    const bool ok = size && GetTokenInformation(token, TokenUser, bytes.data(), size, &size);
    CloseHandle(token);
    if (!ok) return {};
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &sid)) return {};
    const std::wstring result(sid);
    LocalFree(sid);
    return result;
}

std::wstring XmlEscape(const std::wstring& value) {
    std::wstring result;
    for (const wchar_t ch : value) {
        switch (ch) {
        case L'&': result += L"&amp;"; break;
        case L'<': result += L"&lt;"; break;
        case L'>': result += L"&gt;"; break;
        case L'\"': result += L"&quot;"; break;
        case L'\'': result += L"&apos;"; break;
        default: result += ch; break;
        }
    }
    return result;
}

bool RegisterXml(const std::wstring& xml) {
    ComScope com;
    if (!com.Ready() || xml.empty()) return false;
    ComPtr<ITaskFolder> folder;
    if (FAILED(OpenTaskFolder(folder))) return false;
    VARIANT empty{};
    ComPtr<IRegisteredTask> registered;
    return SUCCEEDED(folder->RegisterTask(MakeBstr(kStartupTaskName).get(), MakeBstr(xml).get(),
                                          TASK_CREATE_OR_UPDATE, empty, empty,
                                          TASK_LOGON_INTERACTIVE_TOKEN, empty, &registered));
}
} // namespace

std::wstring BuildStartupTaskXml(const std::wstring& executable_path, const std::wstring& user_sid) {
    const auto path = XmlEscape(executable_path);
    const auto directory = XmlEscape(std::filesystem::path(executable_path).parent_path().wstring());
    const auto sid = XmlEscape(user_sid);
    return L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"
           L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
           L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + sid +
           L"</UserId><Delay>PT10S</Delay></LogonTrigger></Triggers>"
           L"<Principals><Principal id=\"Author\"><UserId>" + sid +
           L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel>"
           L"</Principal></Principals><Settings>"
           L"<MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
           L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
           L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
           L"<StartWhenAvailable>true</StartWhenAvailable><RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>"
           L"<IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings>"
           L"<Enabled>true</Enabled><RunOnlyIfIdle>false</RunOnlyIfIdle>"
           L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit>"
           L"<RestartOnFailure><Interval>PT1M</Interval><Count>3</Count></RestartOnFailure>"
           L"</Settings><Actions Context=\"Author\"><Exec><Command>" + path +
           L"</Command><WorkingDirectory>" + directory + L"</WorkingDirectory></Exec></Actions></Task>";
}

std::wstring BuildStartupRunCommand(const std::wstring& executable_path) {
    return L"\"" + executable_path + L"\"";
}

StartupTaskSnapshot ReadStartupTask() {
    ComScope com;
    if (!com.Ready()) return {};
    ComPtr<ITaskFolder> folder;
    if (FAILED(OpenTaskFolder(folder))) return {};
    ComPtr<IRegisteredTask> task;
    const HRESULT result = folder->GetTask(MakeBstr(kStartupTaskName).get(), &task);
    if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return {StartupEntryState::Missing, {}};
    if (FAILED(result)) return {};
    VARIANT_BOOL enabled = VARIANT_FALSE;
    BSTR raw_xml = nullptr;
    if (FAILED(task->get_Enabled(&enabled)) || FAILED(task->get_Xml(&raw_xml))) return {};
    Bstr xml(raw_xml, SysFreeString);
    return {enabled ? StartupEntryState::Enabled : StartupEntryState::Disabled,
            std::wstring(xml.get(), SysStringLen(xml.get()))};
}

bool RegisterStartupTask(const std::wstring& executable_path) {
    const auto sid = CurrentUserSid();
    if (sid.empty() || executable_path.empty()) return false;
    return RegisterXml(BuildStartupTaskXml(executable_path, sid));
}

bool RestoreStartupTask(const StartupTaskSnapshot& snapshot) {
    if (snapshot.state == StartupEntryState::Missing) return DeleteStartupTask();
    if (snapshot.state == StartupEntryState::Error) return false;
    return RegisterXml(snapshot.xml);
}

bool DeleteStartupTask() {
    ComScope com;
    if (!com.Ready()) return false;
    ComPtr<ITaskFolder> folder;
    if (FAILED(OpenTaskFolder(folder))) return false;
    const HRESULT result = folder->DeleteTask(MakeBstr(kStartupTaskName).get(), 0);
    return SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

bool ApplyStartupRegistration(bool enabled, bool elevated, StartupEntryState task_state,
                              const StartupRegistrationOperations& operations) {
    if (!enabled) {
        // Try both even if one deletion is denied. Never claim success for partial cleanup.
        const bool task_ok = operations.remove_task();
        const bool run_ok = operations.remove_run();
        return task_ok && run_ok;
    }
    if (task_state == StartupEntryState::Error) return false;
    if (elevated) {
        // Keep the working Run entry until its replacement has actually been registered.
        if (!operations.install_task()) return false;
        if (operations.remove_run()) return true;
        operations.restore_task();
        return false;
    }
    // An existing elevated task remains the only startup mechanism during ordinary settings saves.
    if (task_state == StartupEntryState::Enabled) return operations.remove_run();
    if (task_state == StartupEntryState::Disabled && !operations.remove_task()) return false;
    return operations.install_run();
}

std::optional<bool> ResolveStartupEnabled(StartupEntryState task, StartupEntryState run) {
    if (task == StartupEntryState::Enabled || run == StartupEntryState::Enabled) return true;
    if (task == StartupEntryState::Error || run == StartupEntryState::Error) return std::nullopt;
    return false;
}

} // namespace ClipSoul
