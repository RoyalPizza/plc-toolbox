#pragma once

#include <string>

// Text is UTF-8 inside the program; Windows wants UTF-16. Bad input converts to an empty string.
std::wstring utf8_to_wide(const char* text);
std::string utf8_from_wide(const wchar_t* text);
