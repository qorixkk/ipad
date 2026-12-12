#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace pb::win {

inline std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) return {};
    const auto n = static_cast<int>(text.size());
    int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), n, nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), n, out.data(), len);
    return out;
}

inline std::string wide_to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const auto n = static_cast<int>(text.size());
    int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), n, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), n, out.data(), len, nullptr, nullptr);
    return out;
}

inline std::string wide_to_utf8(const wchar_t* text) {
    return text ? wide_to_utf8(std::wstring_view(text)) : std::string{};
}

} // namespace pb::win
