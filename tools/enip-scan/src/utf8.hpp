#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Text is UTF-8 inside the program. These convert at the edge, where Windows wants UTF-16.

// Converts a null-terminated UTF-16 string to UTF-8. Returns false if it isn't valid UTF-16.
bool utf8_from_wide(const wchar_t* wide, std::string& out);

// Decodes UTF-8 into Unicode code points. Invalid bytes become U+FFFD.
void utf8_decode(std::string_view text, std::vector<uint32_t>& out);

// Appends one Unicode code point to out as UTF-8.
void utf8_append(uint32_t code_point, std::string& out);

// Converts UTF-8 to a null-terminated UTF-16 buffer for W APIs. Returns false if the input
// isn't valid UTF-8.
bool utf8_to_wide(std::string_view text, std::vector<wchar_t>& out);
