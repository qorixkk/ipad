#include "host.hpp"

// A hidden, process-local combo exercises the panel without opening the engine
// or touching the user's display, network or connection settings.
int main() {
    HWND combo = CreateWindowW(L"COMBOBOX", L"", WS_POPUP | CBS_DROPDOWNLIST,
                               0, 0, 120, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!combo) return 1;
    auto load = [&](int fieldIndex, std::initializer_list<const wchar_t*> values) {
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        for (auto value : values)
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value));
        return readChoices(combo, fieldIndex);
    };
    if (!load(4, {L"120 FPS", L"90 FPS", L"60 FPS", L"30 FPS"}) ||
        options[4][2] != L"60 FPS") return 2;
    data.val[4] = 3;
    if (!load(4, {L"60 FPS", L"30 FPS"}) || data.val[4] != 0 ||
        options[4].size() != 2 || options[4][0] != L"60 FPS") return 3;
    if (!load(4, {L"60 FPS", L"30 FPS", L"45 FPS"}) || options[4][2] != L"45 FPS") return 4;
    if (!load(5, {L"自动", L"35 Mbps", L"12 Mbps"})) return 5;
    savedNumber(5, 12, L" Mbps");
    if (data.val[5] != 2 || options[5].size() != 3) return 6;
    if (!load(1, {L"extend", L"mirror", L"existing"}) ||
        options[1].size() != 3 || options[1][2] != L"existing") return 7;
    if (load(4, {}) || options[4].size() != 3) return 8;
    DestroyWindow(combo);
    return 0;
}
