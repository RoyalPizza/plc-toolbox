#include "version_search.hpp"

#include "file.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

constexpr uint64_t MAX_FILE = 64 * 1024 * 1024;
constexpr int MIN_PARTS = 3;
constexpr int MAX_PARTS = 4;
constexpr size_t MAX_DIGITS = 5;
constexpr size_t MAX_AROUND = 60; // characters to each side
constexpr std::array<const char*, 4> PACKED = { ".bz2", ".zip", ".gz", ".itb" };

static void search_text(const std::string& text, int file, std::vector<VersionHit>& hits);
static void take_wide(const std::string& bytes, size_t offset, std::string& text);
static size_t version_len(const std::string& text, size_t at);
static std::string around(const std::string& text, size_t at, size_t len);
static std::string hint_for(const std::string& version);
static bool is_packed(const std::string& path);
static bool is_printable(char c);
static bool program_first(const VersionHit& a, const VersionHit& b);
static bool is_digit(char c);

void version_search(const CardReport& report, std::vector<VersionHit>& hits, int& skipped)
{
    hits.clear();
    skipped = 0;
    std::string bytes;
    for (size_t i = 0; i < report.files.size(); i++)
    {
        const CardFile& file = report.files[i];
        if (is_packed(file.path) || file.size > MAX_FILE ||
            !file_read_all(report.folder + file.path, bytes))
        {
            skipped++;
            continue;
        }
        version_search_bytes(bytes, (int)i, hits);
    }
    for (VersionHit& hit : hits)
    {
        std::string path = report.files[(size_t)hit.file].path;
        bool program = path.size() >= 4 && path.compare(path.size() - 4, 4, ".app") == 0 &&
                       path.find("Firmware") == std::string::npos;
        hit.hint = (program ? "In the program. " : "") + hit.hint;
    }
    std::stable_sort(hits.begin(), hits.end(), program_first);
}

void version_search_bytes(const std::string& bytes, int file, std::vector<VersionHit>& hits)
{
    search_text(bytes, file, hits);
    std::string text;
    take_wide(bytes, 0, text);
    search_text(text, file, hits);
    take_wide(bytes, 1, text);
    search_text(text, file, hits);
}

static void search_text(const std::string& text, int file, std::vector<VersionHit>& hits)
{
    size_t i = 0;
    while (i < text.size())
    {
        bool starts =
            is_digit(text[i]) && (i == 0 || (!is_digit(text[i - 1]) && text[i - 1] != '.'));
        size_t len = starts ? version_len(text, i) : 0;
        if (len == 0)
        {
            i++;
            continue;
        }
        std::string version = text.substr(i, len);
        bool known = false;
        for (VersionHit& hit : hits)
        {
            if (hit.file == file && hit.version == version)
            {
                hit.count++;
                known = true;
                break;
            }
        }
        if (!known)
        {
            hits.push_back({ version, file, 1, around(text, i, len), hint_for(version) });
        }
        i += len;
    }
}

// Every second byte where the one after it is 0; anything else becomes a gap.
static void take_wide(const std::string& bytes, size_t offset, std::string& text)
{
    text.clear();
    for (size_t i = offset; i + 1 < bytes.size(); i += 2)
    {
        text += bytes[i + 1] == '\0' ? bytes[i] : '\1';
    }
}

// The length of "3.8.1" or "3.8.1.58" at this place, 0 if it is anything else.
static size_t version_len(const std::string& text, size_t at)
{
    int parts = 0;
    size_t i = at;
    while (true)
    {
        size_t start = i;
        while (i < text.size() && is_digit(text[i]))
        {
            i++;
        }
        if (i == start || i - start > MAX_DIGITS)
        {
            return 0;
        }
        parts++;
        if (i + 1 >= text.size() || text[i] != '.' || !is_digit(text[i + 1]))
        {
            break;
        }
        i++;
    }
    return parts >= MIN_PARTS && parts <= MAX_PARTS ? i - at : 0;
}

static std::string around(const std::string& text, size_t at, size_t len)
{
    size_t start = at;
    while (start > 0 && at - start < MAX_AROUND && is_printable(text[start - 1]))
    {
        start--;
    }
    size_t end = at + len;
    while (end < text.size() && end - at - len < MAX_AROUND && is_printable(text[end]))
    {
        end++;
    }
    return text.substr(start, end - start);
}

// Hints only. ABB's CPU firmware is 3.0 to 3.9 so far, and CODESYS, which it is built on, 3.5.x.
static std::string hint_for(const std::string& version)
{
    int first = atoi(version.c_str());
    int second = atoi(version.c_str() + version.find('.') + 1);
    int parts = (int)std::count(version.begin(), version.end(), '.') + 1;
    if (first == 3 && second == 5)
    {
        return "Probably CODESYS, the software under ABB's, not the PLC's firmware.";
    }
    if (first == 3 && second <= 9)
    {
        return "Could be the CPU firmware.";
    }
    if (parts == MAX_PARTS && (first == 10 || first == 127 || (first == 192 && second == 168)))
    {
        return "Looks like an IP address.";
    }
    return "";
}

static bool is_packed(const std::string& path)
{
    for (const char* ending : PACKED)
    {
        std::string end = ending;
        if (path.size() >= end.size() &&
            path.compare(path.size() - end.size(), end.size(), end) == 0)
        {
            return true;
        }
    }
    return false;
}

static bool is_printable(char c)
{
    return c >= ' ' && c <= '~';
}

static bool program_first(const VersionHit& a, const VersionHit& b)
{
    bool a_program = a.hint.rfind("In the program", 0) == 0;
    bool b_program = b.hint.rfind("In the program", 0) == 0;
    return a_program && !b_program;
}

static bool is_digit(char c)
{
    return isdigit((unsigned char)c) != 0;
}
