#pragma once

#include <string>
#include <vector>

// INI files, hand-parsed: "[section]" lines, "key = value" lines, comments on their own line
// starting with ';' or '#', or after a value as " ; comment". A section name may repeat; each
// occurrence is its own section (one [switch] per switch).

struct IniEntry
{
    int section = -1; // index into IniFile::sections, -1 before the first section
    int line = 0;     // 1-based, for error messages
    std::string key;
    std::string value;
};

struct IniFile
{
    std::vector<std::string> sections; // names, in file order
    std::vector<int> section_lines;    // the line each section starts on
    std::vector<IniEntry> entries;     // in file order
};

// Parses INI text. Lines that are neither a section, a key nor a comment are listed in
// bad_lines (1-based).
void ini_parse(const std::string& text, IniFile& out, std::vector<int>& bad_lines);

// First value of key in section, or fallback. Keys compare without case.
std::string ini_get(const IniFile& file, int section, const std::string& key,
                    const std::string& fallback);

// True if key appears in section.
bool ini_has(const IniFile& file, int section, const std::string& key);

// The first section with this name (without case), or -1.
int ini_find_section(const IniFile& file, const std::string& name);

// text without spaces, tabs and carriage returns at either end.
std::string ini_trim(const std::string& text);

// Splits a comma-separated list, trimming each item and dropping empty ones.
void ini_split_list(const std::string& text, std::vector<std::string>& out);

// True if a and b are equal ignoring ASCII case.
bool ini_same_text(const std::string& a, const std::string& b);
