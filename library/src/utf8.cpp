#include "utf8.hpp"

#include <windows.h>

std::wstring utf8_to_wide(const char* text)
{
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0); // counts the terminator
    if (size <= 1)
    {
        return std::wstring();
    }
    std::wstring wide((size_t)size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), size);
    wide.resize((size_t)size - 1);
    return wide;
}

std::string utf8_from_wide(const wchar_t* text)
{
    int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1)
    {
        return std::string();
    }
    std::string narrow((size_t)size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, narrow.data(), size, nullptr, nullptr);
    narrow.resize((size_t)size - 1);
    return narrow;
}
