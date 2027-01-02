#include "utf8.hpp"

#include <windows.h>

bool utf8_from_wide(const wchar_t* wide, std::string& out)
{
    out.clear();
    if (wide[0] == L'\0')
    {
        return true;
    }

    int len =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0)
    {
        return false;
    }

    // len counts the null terminator; std::string keeps its own.
    out.resize((size_t)len);
    int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out.data(), len,
                                      nullptr, nullptr);
    if (written != len)
    {
        out.clear();
        return false;
    }

    out.resize((size_t)len - 1);
    return true;
}

// RFC 3629: 1 to 4 bytes per code point; the first byte says how many follow.
void utf8_decode(std::string_view text, std::vector<uint32_t>& out)
{
    constexpr uint32_t REPLACEMENT = 0xFFFD;
    out.clear();
    size_t i = 0;
    while (i < text.size())
    {
        uint8_t first = (uint8_t)text[i];
        int extra = 0;
        uint32_t value = 0;
        if (first < 0x80)
        {
            value = first;
        }
        else if ((first & 0xE0) == 0xC0)
        {
            extra = 1;
            value = first & 0x1F;
        }
        else if ((first & 0xF0) == 0xE0)
        {
            extra = 2;
            value = first & 0x0F;
        }
        else if ((first & 0xF8) == 0xF0)
        {
            extra = 3;
            value = first & 0x07;
        }
        else
        {
            out.push_back(REPLACEMENT);
            i++;
            continue;
        }

        bool valid = i + (size_t)extra < text.size();
        for (int k = 1; valid && k <= extra; k++)
        {
            uint8_t next = (uint8_t)text[i + (size_t)k];
            valid = (next & 0xC0) == 0x80;
            value = (value << 6) | (next & 0x3F);
        }
        if (!valid)
        {
            out.push_back(REPLACEMENT);
            i++;
            continue;
        }
        out.push_back(value);
        i += 1 + (size_t)extra;
    }
}

void utf8_append(uint32_t code_point, std::string& out)
{
    if (code_point < 0x80)
    {
        out += (char)code_point;
    }
    else if (code_point < 0x800)
    {
        out += (char)(0xC0 | (code_point >> 6));
        out += (char)(0x80 | (code_point & 0x3F));
    }
    else if (code_point < 0x10000)
    {
        out += (char)(0xE0 | (code_point >> 12));
        out += (char)(0x80 | ((code_point >> 6) & 0x3F));
        out += (char)(0x80 | (code_point & 0x3F));
    }
    else
    {
        out += (char)(0xF0 | (code_point >> 18));
        out += (char)(0x80 | ((code_point >> 12) & 0x3F));
        out += (char)(0x80 | ((code_point >> 6) & 0x3F));
        out += (char)(0x80 | (code_point & 0x3F));
    }
}

bool utf8_to_wide(std::string_view text, std::vector<wchar_t>& out)
{
    out.clear();
    if (text.empty())
    {
        out.push_back(L'\0');
        return true;
    }

    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(),
                                  nullptr, 0);
    if (len <= 0)
    {
        return false;
    }

    out.resize((size_t)len + 1);
    int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(),
                                      out.data(), len);
    if (written != len)
    {
        out.clear();
        return false;
    }

    out[(size_t)len] = L'\0';
    return true;
}
