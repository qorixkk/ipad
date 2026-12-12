#include "display_tasks.hpp"

int main() {
    using namespace pb::vdd::tasks;
    // The registration snippet is nested inside -Command "...". Literal
    // quotes would be consumed before the task is registered.
    if (wcschr(kAssignArguments, L'"')) return 1;

    const std::wstring script = LR"(C:\Program Files\PadBridge\DisplayControl\display_control.ps1)";
    const std::wstring prefix = L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File ";
    for (bool enable : {false, true}) {
        const auto suffix = enable ? L" -Enabled 1" : L" -Enabled 0";
        const auto args = prefix + L"\"" + script + L"\"" + suffix;
        if (!valid_arguments(args, script, enable)) return 2;
        if (valid_arguments(prefix + script + suffix, script, enable)) return 3;
        if (valid_arguments(args, script, !enable)) return 4;
        if (valid_arguments(args, script + L".old", enable)) return 5;
        if (valid_arguments(args + L" extra", script, enable)) return 6;
        if (valid_arguments(prefix, script, enable)) return 7;
    }
    return 0;
}
