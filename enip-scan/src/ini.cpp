#include "ini.hpp"

#include <cctype>
#include <cstdint>

void ini_parse(const std::string& input, IniFile& out, std::vector<int>& bad_lines)
{
    out = IniFile{};
    bad_lines.clear();
    std::string text = input;
    // A UTF-8 byte order mark (Notepad may add one) isn't part of the first line.
    if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB &&
        (uint8_t)text[2] == 0xBF)
    {
        text.erase(0, 3);
    }

    int section = -1;
    int line_number = 0;
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string::npos)
        {
            end = text.size();
        }
        std::string line = ini_trim(text.substr(start, end - start));
        start = end + 1;
        line_number++;

        if (line.empty() || line[0] == ';' || line[0] == '#')
        {
            continue;
        }
        if (line.front() == '[' && line.back() == ']')
        {
            out.sections.push_back(ini_trim(line.substr(1, line.size() - 2)));
            out.section_lines.push_back(line_number);
            section = (int)out.sections.size() - 1;
            continue;
        }

        size_t equals = line.find('=');
        if (equals == std::string::npos)
        {
            bad_lines.push_back(line_number);
            continue;
        }
        std::string value = line.substr(equals + 1);
        size_t comment = value.find(" ;");
        if (comment != std::string::npos)
        {
            value = value.substr(0, comment);
        }

        IniEntry entry;
        entry.section = section;
        entry.line = line_number;
        entry.key = ini_trim(line.substr(0, equals));
        entry.value = ini_trim(value);
        out.entries.push_back(entry);
    }
}

std::string ini_get(const IniFile& file, int section, const std::string& key,
                    const std::string& fallback)
{
    for (const IniEntry& entry : file.entries)
    {
        if (entry.section == section && ini_same_text(entry.key, key))
        {
            return entry.value;
        }
    }
    return fallback;
}

bool ini_has(const IniFile& file, int section, const std::string& key)
{
    for (const IniEntry& entry : file.entries)
    {
        if (entry.section == section && ini_same_text(entry.key, key))
        {
            return true;
        }
    }
    return false;
}

int ini_find_section(const IniFile& file, const std::string& name)
{
    for (size_t i = 0; i < file.sections.size(); i++)
    {
        if (ini_same_text(file.sections[i], name))
        {
            return (int)i;
        }
    }
    return -1;
}

std::string ini_trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos)
    {
        return "";
    }
    size_t last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

void ini_split_list(const std::string& text, std::vector<std::string>& out)
{
    out.clear();
    size_t start = 0;
    while (start <= text.size())
    {
        size_t comma = text.find(',', start);
        if (comma == std::string::npos)
        {
            comma = text.size();
        }
        std::string item = ini_trim(text.substr(start, comma - start));
        if (!item.empty())
        {
            out.push_back(item);
        }
        start = comma + 1;
    }
}

bool ini_same_text(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++)
    {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
        {
            return false;
        }
    }
    return true;
}
