#include "TestHarness.h"
#include "ClipSoul/StartupTask.h"

#include <Windows.h>
#include <taskschd.h>
#include <wrl/client.h>

namespace {
struct RegistrationFake {
    bool install_ok = true;
    bool remove_run_ok = true;
    bool remove_task_ok = true;
    std::wstring calls;
    ClipSoul::StartupRegistrationOperations Operations() {
        return {
            [this] { calls += L"install-task;"; return install_ok; },
            [this] { calls += L"restore-task;"; return true; },
            [this] { calls += L"remove-task;"; return remove_task_ok; },
            [this] { calls += L"install-run;"; return true; },
            [this] { calls += L"remove-run;"; return remove_run_ok; },
        };
    }
};
} // namespace

TEST_CASE(StartupMigrationKeepsRunEntryWhenTaskRegistrationFails) {
    RegistrationFake fake;
    fake.install_ok = false;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(true, true, ClipSoul::StartupEntryState::Missing, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"install-task;");
}

TEST_CASE(StartupMigrationRegistersReplacementBeforeDeletingRunEntry) {
    RegistrationFake fake;
    REQUIRE(ClipSoul::ApplyStartupRegistration(true, true, ClipSoul::StartupEntryState::Missing, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"install-task;remove-run;");
}

TEST_CASE(StartupMigrationRestoresPreviousTaskIfRunCleanupFails) {
    RegistrationFake fake;
    fake.remove_run_ok = false;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(true, true, ClipSoul::StartupEntryState::Enabled, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"install-task;remove-run;restore-task;");
}

TEST_CASE(StartupOrdinarySaveDoesNotDuplicateElevatedTask) {
    RegistrationFake fake;
    REQUIRE(ClipSoul::ApplyStartupRegistration(true, false, ClipSoul::StartupEntryState::Enabled, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"remove-run;");
}

TEST_CASE(StartupOrdinaryEnableCreatesRunEntryOnlyWhenTaskIsAbsent) {
    RegistrationFake fake;
    REQUIRE(ClipSoul::ApplyStartupRegistration(true, false, ClipSoul::StartupEntryState::Missing, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"install-run;");
}

TEST_CASE(StartupOrdinarySaveReportsFailureWhenDuplicateRunCleanupIsDenied) {
    RegistrationFake fake;
    fake.remove_run_ok = false;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(true, false, ClipSoul::StartupEntryState::Enabled, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"remove-run;");
}

TEST_CASE(StartupUnknownTaskStateDoesNotInstallAnotherEntry) {
    RegistrationFake fake;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(true, false, ClipSoul::StartupEntryState::Error, fake.Operations()));
    REQUIRE(fake.calls.empty());
    REQUIRE(!ClipSoul::ResolveStartupEnabled(ClipSoul::StartupEntryState::Error,
                                            ClipSoul::StartupEntryState::Missing).has_value());
    REQUIRE(!*ClipSoul::ResolveStartupEnabled(ClipSoul::StartupEntryState::Disabled,
                                             ClipSoul::StartupEntryState::Missing));
    REQUIRE(*ClipSoul::ResolveStartupEnabled(ClipSoul::StartupEntryState::Error,
                                             ClipSoul::StartupEntryState::Enabled));
}

TEST_CASE(StartupDisableAttemptsBothDeletionsAndReportsPartialFailure) {
    RegistrationFake fake;
    fake.remove_task_ok = false;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(false, false, ClipSoul::StartupEntryState::Enabled, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"remove-task;remove-run;");
}

TEST_CASE(StartupDisableDoesNotCreateOrReenableAnyEntry) {
    RegistrationFake fake;
    REQUIRE(ClipSoul::ApplyStartupRegistration(false, true, ClipSoul::StartupEntryState::Missing, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"remove-task;remove-run;");
}

TEST_CASE(StartupDisabledTaskCannotBeSilentlyDuplicatedWhenRemovalIsDenied) {
    RegistrationFake fake;
    fake.remove_task_ok = false;
    REQUIRE(!ClipSoul::ApplyStartupRegistration(true, false, ClipSoul::StartupEntryState::Disabled, fake.Operations()));
    REQUIRE_EQ(fake.calls, L"remove-task;");
}

TEST_CASE(StartupRunCommandQuotesExecutablePaths) {
    REQUIRE_EQ(ClipSoul::BuildStartupRunCommand(L"C:\\Program Files\\剪贴板\\ClipSoul.exe"),
               L"\"C:\\Program Files\\剪贴板\\ClipSoul.exe\"");
}

TEST_CASE(StartupTaskDefinitionParsesAndUsesReliableInteractiveSettings) {
    // Parse the actual XML with Task Scheduler without registering a task or changing settings.
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    REQUIRE(SUCCEEDED(initialized));
    using Microsoft::WRL::ComPtr;
    {
        ComPtr<ITaskService> service;
        REQUIRE(SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&service))));
        ComPtr<ITaskDefinition> definition;
        REQUIRE(SUCCEEDED(service->NewTask(0, &definition)));
        const std::wstring path = L"C:\\Program Files\\剪贴板 & <工具>\\ClipSoul.exe";
        const auto xml = ClipSoul::BuildStartupTaskXml(path, L"S-1-5-21-1000-1000-1000-1001");
        BSTR text = SysAllocString(xml.c_str());
        const HRESULT parsed = definition->put_XmlText(text);
        SysFreeString(text);
        REQUIRE(SUCCEEDED(parsed));
        ComPtr<ITaskSettings> settings;
        REQUIRE(SUCCEEDED(definition->get_Settings(&settings)));
        VARIANT_BOOL flag = VARIANT_TRUE;
        REQUIRE(SUCCEEDED(settings->get_DisallowStartIfOnBatteries(&flag)));
        REQUIRE_EQ(flag, VARIANT_FALSE);
        REQUIRE(SUCCEEDED(settings->get_StopIfGoingOnBatteries(&flag)));
        REQUIRE_EQ(flag, VARIANT_FALSE);
        REQUIRE(SUCCEEDED(settings->get_StartWhenAvailable(&flag)));
        REQUIRE_EQ(flag, VARIANT_TRUE);
        BSTR duration = nullptr;
        REQUIRE(SUCCEEDED(settings->get_ExecutionTimeLimit(&duration)));
        const std::wstring limit(duration);
        SysFreeString(duration);
        REQUIRE_EQ(limit, L"PT0S");
        int restart_count = 0;
        REQUIRE(SUCCEEDED(settings->get_RestartCount(&restart_count)));
        REQUIRE_EQ(restart_count, 3);
        TASK_INSTANCES_POLICY instances{};
        REQUIRE(SUCCEEDED(settings->get_MultipleInstances(&instances)));
        REQUIRE_EQ(instances, TASK_INSTANCES_IGNORE_NEW);
        ComPtr<IPrincipal> principal;
        REQUIRE(SUCCEEDED(definition->get_Principal(&principal)));
        TASK_LOGON_TYPE logon{};
        REQUIRE(SUCCEEDED(principal->get_LogonType(&logon)));
        REQUIRE_EQ(logon, TASK_LOGON_INTERACTIVE_TOKEN);
        TASK_RUNLEVEL_TYPE run_level{};
        REQUIRE(SUCCEEDED(principal->get_RunLevel(&run_level)));
        REQUIRE_EQ(run_level, TASK_RUNLEVEL_HIGHEST);
        ComPtr<ITriggerCollection> triggers;
        ComPtr<ITrigger> trigger;
        ComPtr<ILogonTrigger> logon_trigger;
        REQUIRE(SUCCEEDED(definition->get_Triggers(&triggers)));
        REQUIRE(SUCCEEDED(triggers->get_Item(1, &trigger)));
        REQUIRE(SUCCEEDED(trigger.As(&logon_trigger)));
        BSTR actual_delay = nullptr;
        REQUIRE(SUCCEEDED(logon_trigger->get_Delay(&actual_delay)));
        const std::wstring delay(actual_delay);
        SysFreeString(actual_delay);
        REQUIRE_EQ(delay, L"PT10S");
        BSTR actual_user = nullptr;
        REQUIRE(SUCCEEDED(logon_trigger->get_UserId(&actual_user)));
        const std::wstring user(actual_user);
        SysFreeString(actual_user);
        REQUIRE_EQ(user, L"S-1-5-21-1000-1000-1000-1001");
        ComPtr<IActionCollection> actions;
        ComPtr<IAction> action;
        ComPtr<IExecAction> exec;
        REQUIRE(SUCCEEDED(definition->get_Actions(&actions)));
        REQUIRE(SUCCEEDED(actions->get_Item(1, &action)));
        REQUIRE(SUCCEEDED(action.As(&exec)));
        BSTR actual_path = nullptr;
        REQUIRE(SUCCEEDED(exec->get_Path(&actual_path)));
        const std::wstring restored_path(actual_path);
        SysFreeString(actual_path);
        REQUIRE_EQ(restored_path, path);
        BSTR actual_directory = nullptr;
        REQUIRE(SUCCEEDED(exec->get_WorkingDirectory(&actual_directory)));
        const std::wstring directory(actual_directory);
        SysFreeString(actual_directory);
        REQUIRE_EQ(directory, L"C:\\Program Files\\剪贴板 & <工具>");
    }
    CoUninitialize();
}
