#pragma once

#include <functional>
#include <optional>
#include <string>

namespace ClipSoul {

inline constexpr wchar_t kStartupTaskName[] = L"ClipSoul";

enum class StartupEntryState { Missing, Enabled, Disabled, Error };

struct StartupTaskSnapshot {
    StartupEntryState state = StartupEntryState::Error;
    std::wstring xml;
};

// The executable is an Exec action path, not a nested shell command line.
std::wstring BuildStartupTaskXml(const std::wstring& executable_path, const std::wstring& user_sid);
std::wstring BuildStartupRunCommand(const std::wstring& executable_path);
StartupTaskSnapshot ReadStartupTask();
bool RegisterStartupTask(const std::wstring& executable_path);
bool RestoreStartupTask(const StartupTaskSnapshot& snapshot);
bool DeleteStartupTask();

// Injectable operations keep migration failure tests away from the real task and Run key.
struct StartupRegistrationOperations {
    std::function<bool()> install_task;
    std::function<bool()> restore_task;
    std::function<bool()> remove_task;
    std::function<bool()> install_run;
    std::function<bool()> remove_run;
};

bool ApplyStartupRegistration(bool enabled, bool elevated, StartupEntryState task_state,
                              const StartupRegistrationOperations& operations);
std::optional<bool> ResolveStartupEnabled(StartupEntryState task, StartupEntryState run);

} // namespace ClipSoul
