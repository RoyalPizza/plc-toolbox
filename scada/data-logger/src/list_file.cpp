#include "list_file.hpp"

#include "log.hpp"
#include "plc.hpp"
#include "utf8.hpp"

#define NOMINMAX
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <unordered_map>

constexpr long MAX_LIST_BYTES = 64 * 1024 * 1024;
constexpr int COLUMNS = 5;
constexpr const char* COLUMN_NAMES[COLUMNS] = { "name", "condition", "severity", "title",
                                                "description" };

struct ListRow
{
    int line = 0; // where it begins
    std::vector<std::string> fields;
    bool unfinished = false; // a quote that never closes
};

static std::string to_utf8(const std::string& bytes);
static std::vector<ListRow> split_rows(const std::string& text);
static char divider_of(const std::string& text, size_t& at);
static std::string with_plain_ends(const std::string& text);
static std::string trim(const std::string& text);
static std::vector<std::string> split_words(const std::string& text);
static std::string read_alarm_row(const ListRow& row, const int columns[COLUMNS],
                                  const std::vector<AlarmSeverity>& severities, Alarm& alarm);
static std::string names_of(const std::vector<AlarmSeverity>& severities);

bool list_read(const std::string& path, std::string& text)
{
    FILE* file = _wfopen(utf8_to_wide(path.c_str()).c_str(), L"rb");
    if (file == nullptr)
    {
        log_error("can't open '%s'", path.c_str());
        return false;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    bool ok = size >= 0 && size <= MAX_LIST_BYTES;
    std::string bytes(ok ? (size_t)size : 0, '\0');
    ok = ok && fread(bytes.data(), 1, bytes.size(), file) == bytes.size();
    fclose(file);
    if (!ok)
    {
        log_error("can't read '%s'", path.c_str());
        return false;
    }
    text = to_utf8(bytes);
    return true;
}

std::vector<std::string> list_names(const std::string& text)
{
    std::vector<std::string> names;
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = std::min(text.find_first_of("\r\n", at), text.size());
        std::string name = trim(text.substr(at, std::min(text.find('\t', at), end) - at));
        if (!name.empty())
        {
            names.push_back(name);
        }
        at = end + 1;
    }
    return names;
}

std::vector<Alarm> list_alarms(const std::string& text,
                               const std::vector<AlarmSeverity>& severities,
                               std::vector<std::string>& errors)
{
    std::vector<Alarm> alarms;
    std::vector<ListRow> rows = split_rows(text);
    if (rows.empty())
    {
        errors.push_back("there is nothing in it");
        return alarms;
    }

    int columns[COLUMNS] = { -1, -1, -1, -1, -1 };
    for (size_t i = 0; i < rows[0].fields.size(); i++)
    {
        std::string heading = decide_fold(trim(rows[0].fields[i]));
        bool known = heading.empty();
        for (int c = 0; c < COLUMNS; c++)
        {
            if (heading == COLUMN_NAMES[c])
            {
                known = true;
                columns[c] = (int)i;
            }
        }
        if (!known)
        {
            errors.push_back("line " + std::to_string(rows[0].line) + ": there is no column '" +
                             rows[0].fields[i] +
                             "': name, condition, severity, title, description");
        }
    }
    if (columns[0] < 0 || columns[1] < 0)
    {
        errors.push_back("line " + std::to_string(rows[0].line) +
                         ": the first line must be a heading with at least name and condition");
    }
    if (!errors.empty())
    {
        return alarms;
    }

    std::unordered_map<std::string, int> lines; // by name and condition
    for (size_t i = 1; i < rows.size(); i++)
    {
        Alarm alarm;
        std::string error = read_alarm_row(rows[i], columns, severities, alarm);
        if (error.empty())
        {
            std::string key =
                decide_fold(decide_alarm_name(alarm)) + " " + decide_condition_text(alarm);
            auto other = lines.emplace(key, rows[i].line);
            if (!other.second)
            {
                error = "the same alarm is in line " + std::to_string(other.first->second);
            }
        }
        if (!error.empty())
        {
            errors.push_back("line " + std::to_string(rows[i].line) + ": " + error);
            continue;
        }
        alarms.push_back(alarm);
    }
    if (alarms.empty() && errors.empty())
    {
        errors.push_back("there is a heading, but no alarm under it");
    }
    return alarms;
}

bool list_condition(const std::vector<std::string>& words, size_t& at, Alarm& alarm)
{
    std::string word = at < words.size() ? decide_fold(words[at]) : "";
    at++;
    if (word == "true" || word == "false") // Excel makes TRUE of true
    {
        alarm.kind = word == "true" ? AlarmKind::ON_TRUE : AlarmKind::ON_FALSE;
        return true;
    }
    if (word == "above" && at < words.size())
    {
        alarm.kind = AlarmKind::ABOVE;
        return list_number(words[at++], alarm.high);
    }
    if (word == "below" && at < words.size())
    {
        alarm.kind = AlarmKind::BELOW;
        return list_number(words[at++], alarm.low);
    }
    if (word == "outside" && at + 1 < words.size())
    {
        alarm.kind = AlarmKind::OUTSIDE;
        bool ok = list_number(words[at++], alarm.low);
        at += decide_fold(words[at]) == "to" ? 1 : 0; // as it is shown
        return ok && at < words.size() && list_number(words[at++], alarm.high) &&
               alarm.low <= alarm.high;
    }
    return false;
}

bool list_severity(const std::string& name, const std::vector<AlarmSeverity>& severities,
                   int64_t& id)
{
    for (const AlarmSeverity& severity : severities)
    {
        if (decide_fold(severity.name) == decide_fold(name))
        {
            id = severity.id;
            return true;
        }
    }
    return false;
}

static std::string names_of(const std::vector<AlarmSeverity>& severities)
{
    std::string names;
    for (const AlarmSeverity& severity : severities)
    {
        names += (names.empty() ? "" : ", ") + severity.name;
    }
    return names;
}

bool list_number(const std::string& text, double& number)
{
    char* end = nullptr;
    number = strtod(text.c_str(), &end);
    return end != text.c_str() && *end == 0 && isfinite(number);
}

// Empty when it is right.
static std::string read_alarm_row(const ListRow& row, const int columns[COLUMNS],
                                  const std::vector<AlarmSeverity>& severities, Alarm& alarm)
{
    std::string fields[COLUMNS];
    for (int c = 0; c < COLUMNS; c++)
    {
        bool there = columns[c] >= 0 && columns[c] < (int)row.fields.size();
        fields[c] = there ? trim(row.fields[columns[c]]) : "";
    }
    if (row.unfinished)
    {
        return "a quote is not closed";
    }
    if (fields[0].empty())
    {
        return "there is no name";
    }
    if (fields[0].size() >= MAX_NAME)
    {
        return "the name is too long";
    }
    decide_split_bit(fields[0], alarm.name, alarm.bit);

    std::vector<std::string> words = split_words(fields[1]);
    size_t at = 0;
    if (!list_condition(words, at, alarm) || at != words.size())
    {
        return "'" + fields[1] +
               "' is no condition: true, false, above 5, below 5, or outside 2 8";
    }
    if (!fields[2].empty() && !list_severity(fields[2], severities, alarm.severity_id))
    {
        return "'" + fields[2] + "' is no severity: " + names_of(severities);
    }
    alarm.title = fields[3];
    alarm.description = fields[4];
    alarm.description_given = columns[4] >= 0;
    return decide_alarm_fault(alarm);
}

static std::string to_utf8(const std::string& bytes)
{
    std::wstring wide;
    bool little = bytes.compare(0, 2, "\xFF\xFE") == 0;
    bool big = bytes.compare(0, 2, "\xFE\xFF") == 0;
    if (little || big)
    {
        for (size_t i = 2; i + 1 < bytes.size(); i += 2)
        {
            unsigned char first = (unsigned char)bytes[i];
            unsigned char second = (unsigned char)bytes[i + 1];
            wide += (wchar_t)(little ? first | second << 8 : first << 8 | second);
        }
        return utf8_from_wide(wide.c_str());
    }

    size_t start = bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    int size = (int)(bytes.size() - start);
    if (size == 0 || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + start, size,
                                         nullptr, 0) > 0)
    {
        return bytes.substr(start);
    }
    // Not UTF-8, so what Excel calls plain CSV.
    wide.resize((size_t)MultiByteToWideChar(CP_ACP, 0, bytes.data(), size, nullptr, 0));
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), size, wide.data(), (int)wide.size());
    return utf8_from_wide(wide.c_str());
}

// As Excel writes it: a field in quotes may hold dividers, line ends, and quotes written twice.
// Rows with nothing in them are left out.
static std::vector<ListRow> split_rows(const std::string& raw)
{
    std::vector<ListRow> rows;
    std::string text = with_plain_ends(raw);
    size_t at = 0;
    char divider = divider_of(text, at);
    int line = 1 + (int)std::count(text.begin(), text.begin() + at, '\n');
    while (at < text.size())
    {
        ListRow row;
        row.line = line;
        std::string field;
        bool quoted = false;
        bool empty = true;
        for (; at < text.size(); at++)
        {
            char c = text[at];
            line += c == '\n' ? 1 : 0;
            if (quoted)
            {
                bool twice = c == '"' && at + 1 < text.size() && text[at + 1] == '"';
                quoted = c != '"' || twice;
                field += quoted ? std::string(1, c) : "";
                at += twice ? 1 : 0;
            }
            else if (c == '"' && trim(field).empty())
            {
                quoted = true;
                field.clear();
            }
            else if (c == divider)
            {
                row.fields.push_back(field);
                field.clear();
            }
            else if (c == '\n')
            {
                at++;
                break;
            }
            else if (c != '\r')
            {
                field += c;
            }
            empty = empty && (c == divider || c == ' ' || c == '\r');
        }
        row.fields.push_back(field);
        row.unfinished = quoted;
        if (!empty)
        {
            rows.push_back(row);
        }
    }
    return rows;
}

// Whichever the heading has, which is the first line with something in it. Excel writes semicolons
// where the comma is for decimals, and "sep=;" before the heading says so outright. Sets at to the
// heading.
static char divider_of(const std::string& text, size_t& at)
{
    at = 0;
    while (at < text.size())
    {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        if (line.find_first_not_of(" \t,;") == std::string::npos)
        {
            at = std::min(end + 1, text.size()); // nothing in it
            continue;
        }
        std::string folded = decide_fold(trim(line));
        if (folded.size() == 5 && folded.compare(0, 4, "sep=") == 0)
        {
            at = std::min(end + 1, text.size());
            return folded[4];
        }
        for (char divider : { '\t', ';' })
        {
            if (line.find(divider) != std::string::npos)
            {
                return divider;
            }
        }
        return ',';
    }
    return ',';
}

// Lines end in CR LF, in LF, or in CR alone, as old programs on a Mac write them.
static std::string with_plain_ends(const std::string& text)
{
    std::string plain;
    for (size_t i = 0; i < text.size(); i++)
    {
        bool pair = text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n';
        if (!pair)
        {
            plain += text[i] == '\r' ? '\n' : text[i];
        }
    }
    return plain;
}

static std::string trim(const std::string& text)
{
    size_t start = text.find_first_not_of(" \t\r\n");
    return start == std::string::npos
               ? std::string()
               : text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
}

static std::vector<std::string> split_words(const std::string& text)
{
    std::vector<std::string> words;
    size_t at = text.find_first_not_of(' ');
    while (at < text.size())
    {
        size_t end = std::min(text.find(' ', at), text.size());
        words.push_back(text.substr(at, end - at));
        at = text.find_first_not_of(' ', end);
    }
    return words;
}
