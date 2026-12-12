#pragma once

#include <windows.h>
#include <shellapi.h>
#include <string>

namespace pb::vdd::tasks {

// The registration snippet itself is passed inside powershell.exe -Command
// "...". Construct the two quotes *inside* PowerShell, not in that outer
// command line, so Task Scheduler receives one -File argument even with spaces.
inline constexpr wchar_t kAssignArguments[] =
    L"$a.Arguments='-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ' + [char]34 + $script + [char]34 + ' -Enabled ' + $en; ";

inline bool valid_arguments(const std::wstring& arguments, const std::wstring& script, bool enable) {
    // Parse as the child process will. A substring match also accepts broken
    // unquoted paths such as -File C:\Program Files\PadBridge\... .
    int count = 0;
    auto argv = CommandLineToArgvW((L"powershell.exe " + arguments).c_str(), &count);
    if (!argv) return false;
    bool valid = false;
    for (int i = 1; i + 3 < count; ++i) {
        if (_wcsicmp(argv[i], L"-File") != 0) continue;
        valid = i + 4 == count && _wcsicmp(argv[i+1], script.c_str()) == 0 &&
                _wcsicmp(argv[i+2], L"-Enabled") == 0 && wcscmp(argv[i+3], enable ? L"1" : L"0") == 0;
        break;
    }
    LocalFree(argv);
    return valid;
}

} // namespace pb::vdd::tasks
