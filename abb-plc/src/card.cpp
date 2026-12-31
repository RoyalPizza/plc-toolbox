#include "card.hpp"

#include "file.hpp"
#include "ini.hpp"
#include "log.hpp"
#include "utf8.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

constexpr const char* INI_NAME = "sdcard.ini";
constexpr const char* RESULT_NAME = "sdcard.rdy";
constexpr const char* VERSION_NAME = "version.txt";
constexpr const char* FIRMWARE_GROUP = "FirmwareUpdate";
constexpr const char* PROGRAM_GROUP = "UserProg";
constexpr size_t MAX_FILES = 20000; // a card has dozens; stops a scan of a whole hard disk
constexpr uint64_t MAX_TEXT_FILE = 1024 * 1024;
constexpr int MODE_ALWAYS = 11;
constexpr int MODE_IF_DIFFERENT = 12;
constexpr int MODE_IF_NEWER = 13;

// Firmware versions where the rules change.
constexpr const char* VERSION_TXT_SINCE = "3.2";  // p. 1603
constexpr const char* REVISION_3_NEEDS = "3.6";   // p. 378
constexpr const char* CM589_NEEDS = "3.5";        // p. 1708
constexpr const char* IP_FROM_CARD_SINCE = "3.9"; // p. 1639

// FunctionOfCard, p. 1605-1606.
struct CardFunction
{
    const char* text;
    bool program;
    bool firmware;
};

constexpr std::array<CardFunction, 7> FUNCTIONS = { {
    { "Nothing (switched off)", false, false },
    { "Program, then asks for a manual restart", true, false },
    { "Firmware, then asks for a manual restart", false, true },
    { "Firmware and program, then asks for a manual restart", true, true },
    { "Program, then restarts by itself", true, false },
    { "Firmware, then restarts by itself", false, true },
    { "Firmware and program, then restarts by itself", true, true },
} };

// What SDCARD.INI can switch on, p. 1604-1606. The path is path_key in [section].
struct KnownItem
{
    const char* group;
    const char* key;
    const char* name;
    const char* section;
    const char* path_key;
    const char* companion; // added to the file name; "=.crc" replaces the extension
};

constexpr std::array<KnownItem, 7> KNOWN_ITEMS = { {
    { FIRMWARE_GROUP, "CPUFW", "CPU system firmware", "CPU", "CPUFW", ".sig" },
    { FIRMWARE_GROUP, "BootFW", "CPU boot firmware", "CPU", "BootFW", ".sig" },
    { FIRMWARE_GROUP, "UpdateFW", "CPU update firmware", "CPU", "UpdateFW", ".sig" },
    { FIRMWARE_GROUP, "DisplayFW", "Display firmware", "CPU", "DisplayFW", ".sig" },
    { FIRMWARE_GROUP, "UpdateHook", "CPU patch (UpdateHook)", "CPU", "UpdateHook", "" },
    { FIRMWARE_GROUP, "ImportLicense", "License import", "CPU", "ImportLicense", "" },
    { PROGRAM_GROUP, "UserProgram", "Program", "CPU", "UserProgram", "=.crc" },
} };

static void scan_files(CardReport& report);
static void find_control_files(CardReport& report, const std::string& card);
static bool nearer_first(const std::string& a, const std::string& b);
static bool in_card(const CardReport& report, const std::string& path);
static void read_items(CardReport& report, const IniFile& ini);
static void add_item(CardReport& report, const IniFile& ini, const IniEntry& entry,
                     const char* group, bool active);
static void add_module_items(CardReport& report, const IniFile& ini, const CardItem& base);
static void resolve_file(CardReport& report, CardItem& item, const char* companion);
static void read_results(CardReport& report);
static void build_facts(CardReport& report, const IniFile& ini);
static void build_findings(CardReport& report);
static void check_items(CardReport& report);
static void check_firmware(CardReport& report);
static bool worse_first(const CardFinding& a, const CardFinding& b);
static void add_finding(CardReport& report, Severity severity, const std::string& text);
static void add_fact(CardReport& report, const char* label, const std::string& value,
                     Severity severity);
static int find_file(const CardReport& report, const std::string& path);
static const CardItem* find_item(const CardReport& report, const char* key);
static const CardItem* find_safety_item(const CardReport& report);
static int find_safety_file(const CardReport& report);
static int find_loose_firmware(const CardReport& report);
static std::string file_name_of(const std::string& path);
static std::string lower(const std::string& text);
static bool ends_with(const std::string& text, const char* end);
static bool contains(const std::string& text, const char* part);
static std::string clean_path(const std::string& value);
static std::string ip_addresses(const IniFile& ini);

bool card_load(const std::string& folder, const std::string& card, CardReport& out)
{
    out = CardReport{};
    out.folder = folder;
    if (!out.folder.empty() && out.folder.back() != '\\' && out.folder.back() != '/')
    {
        out.folder += '\\';
    }
    std::string trimmed = out.folder.substr(0, out.folder.empty() ? 0 : out.folder.size() - 1);
    out.name = file_name_of(trimmed);

    std::vector<wchar_t> wide;
    std::error_code error;
    if (!utf8_to_wide(out.folder, wide) ||
        !std::filesystem::is_directory(std::filesystem::path(wide.data()), error))
    {
        log_error("can't read the folder %s", folder.c_str());
        return false;
    }

    scan_files(out);
    find_control_files(out, card);

    IniFile ini;
    std::vector<int> bad_lines;
    if (out.ini_file >= 0)
    {
        ini_parse(out.ini_text, ini, bad_lines);
        int status = ini_find_section(ini, "Status");
        std::string function = ini_get(ini, status, "FunctionOfCard", "");
        if (!function.empty() && isdigit((unsigned char)function[0]))
        {
            out.function_of_card = atoi(function.c_str());
        }
        read_items(out, ini);
    }
    read_results(out);
    build_facts(out, ini);
    build_findings(out);
    log_info("read a card: %d files, SDCARD.INI %s, %d items on, %d results",
             (int)out.files.size(), out.ini_file >= 0 ? "found" : "missing", (int)out.items.size(),
             (int)out.results.size());
    return true;
}

bool card_is_present(const std::string& folder)
{
    return file_exists(folder + INI_NAME);
}

std::string card_report_text(const CardReport& report)
{
    std::string text = "AC500 card report: " + report.name + "\r\n";
    if (report.cards.size() > 1)
    {
        text += "This folder holds " + std::to_string(report.cards.size()) +
                " cards. This report is for: " + report.base + "\r\n";
    }
    text += "\r\n";
    for (const CardFact& fact : report.facts)
    {
        text += fact.label + ": " + fact.value + "\r\n";
    }
    text += "\r\nFindings\r\n";
    for (const CardFinding& finding : report.findings)
    {
        text +=
            std::string("[") + card_severity_text(finding.severity) + "] " + finding.text + "\r\n";
    }
    text += "\r\nFiles\r\n";
    for (const CardFile& file : report.files)
    {
        text += file.path + "  " + std::to_string(file.size) + " bytes  " +
                card_time_text(file.write_time) + "\r\n";
    }
    text += "\r\n--- SDCARD.INI ---\r\n" + report.ini_text;
    text += "\r\n--- SDCARD.RDY ---\r\n" + report.result_text;
    return text;
}

std::string card_version_in_name(const std::string& name)
{
    // The longest run of numbers joined by dots, with at least one dot. "V3_" has none, and
    // the "2" of ".tar.bz2" stands alone.
    std::string best;
    size_t i = 0;
    while (i < name.size())
    {
        if (!isdigit((unsigned char)name[i]))
        {
            i++;
            continue;
        }
        size_t end = i;
        int dots = 0;
        while (end < name.size())
        {
            bool digit = isdigit((unsigned char)name[end]) != 0;
            bool dot = name[end] == '.' && end + 1 < name.size() &&
                       isdigit((unsigned char)name[end + 1]) != 0;
            if (!digit && !dot)
            {
                break;
            }
            dots += dot ? 1 : 0;
            end++;
        }
        if (dots > 0 && end - i > best.size())
        {
            best = name.substr(i, end - i);
        }
        i = end;
    }
    return best;
}

int card_compare_versions(const std::string& a, const std::string& b)
{
    const char* left = a.c_str();
    const char* right = b.c_str();
    while (*left != '\0' || *right != '\0')
    {
        char* left_end = nullptr;
        char* right_end = nullptr;
        long x = strtol(left, &left_end, 10);
        long y = strtol(right, &right_end, 10);
        if (x != y)
        {
            return x < y ? -1 : 1;
        }
        // Past the number and its dot. Anything else ends the version.
        left = *left_end == '.' ? left_end + 1 : "";
        right = *right_end == '.' ? right_end + 1 : "";
    }
    return 0;
}

const char* card_mode_text(int mode)
{
    switch (mode)
    {
        case MODE_ALWAYS:
            return "always";
        case MODE_IF_DIFFERENT:
            return "if different";
        case MODE_IF_NEWER:
            return "if newer";
        default:
            return "unknown";
    }
}

const char* card_severity_text(Severity severity)
{
    switch (severity)
    {
        case Severity::PROBLEM:
            return "PROBLEM";
        case Severity::WARNING:
            return "CHECK";
        case Severity::INFO:
            return "NOTE";
        case Severity::OK:
            return "OK";
    }
    return "";
}

std::string card_size_text(uint64_t size)
{
    constexpr double KILO = 1024.0;
    char text[32];
    double value = (double)size;
    if (value < KILO)
    {
        snprintf(text, sizeof(text), "%d bytes", (int)size);
    }
    else if (value < KILO * KILO)
    {
        snprintf(text, sizeof(text), "%.1f KB", value / KILO);
    }
    else
    {
        snprintf(text, sizeof(text), "%.1f MB", value / (KILO * KILO));
    }
    return text;
}

std::string card_time_text(uint64_t write_time)
{
    FILETIME utc = { (DWORD)(write_time & 0xFFFFFFFF), (DWORD)(write_time >> 32) };
    SYSTEMTIME system;
    SYSTEMTIME local;
    if (!FileTimeToSystemTime(&utc, &system) ||
        !SystemTimeToTzSpecificLocalTime(nullptr, &system, &local))
    {
        return "";
    }
    char text[32];
    snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d", local.wYear, local.wMonth, local.wDay,
             local.wHour, local.wMinute);
    return text;
}

static void scan_files(CardReport& report)
{
    std::vector<wchar_t> wide;
    if (!utf8_to_wide(report.folder, wide))
    {
        return;
    }
    std::filesystem::path root(wide.data());
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, error);
    std::filesystem::recursive_directory_iterator end;
    while (!error && it != end)
    {
        std::error_code entry_error;
        std::string folder;
        if (it->is_directory(entry_error) &&
            utf8_from_wide(it->path().generic_wstring().c_str(), folder))
        {
            report.folders.push_back(folder.substr(std::min(report.folder.size(), folder.size())));
        }
        if (it->is_regular_file(entry_error))
        {
            if (report.files.size() >= MAX_FILES)
            {
                report.files_cut_off = true;
                break;
            }
            std::string full;
            if (utf8_from_wide(it->path().generic_wstring().c_str(), full))
            {
                CardFile file;
                file.path = full.substr(std::min(report.folder.size(), full.size()));
                file_stamp(full, file.write_time, file.size);
                report.files.push_back(file);
            }
        }
        it.increment(error);
    }
    if (error)
    {
        add_finding(report, Severity::PROBLEM,
                    "Some of the card can't be read. The card itself may be failing.");
    }
}

// The wanted card's SDCARD.INI, else the one nearest the top, and the SDCARD.RDY next to it.
static void find_control_files(CardReport& report, const std::string& card)
{
    for (const CardFile& file : report.files)
    {
        if (lower(file_name_of(file.path)) == INI_NAME)
        {
            report.cards.push_back(file.path.substr(0, file.path.size() - strlen(INI_NAME)));
        }
    }
    std::stable_sort(report.cards.begin(), report.cards.end(), nearer_first);
    if (!report.cards.empty())
    {
        bool found =
            std::find(report.cards.begin(), report.cards.end(), card) != report.cards.end();
        report.base = found ? card : report.cards.front();
        report.ini_file = find_file(report, INI_NAME);
    }
    if (report.ini_file >= 0)
    {
        const std::string& path = report.files[(size_t)report.ini_file].path;
        if (report.files[(size_t)report.ini_file].size <= MAX_TEXT_FILE)
        {
            file_read_all(report.folder + path, report.ini_text);
        }
    }

    report.result_file = find_file(report, RESULT_NAME);
    if (report.result_file >= 0 && report.files[(size_t)report.result_file].size <= MAX_TEXT_FILE)
    {
        file_read_all(report.folder + report.files[(size_t)report.result_file].path,
                      report.result_text);
    }
}

static bool nearer_first(const std::string& a, const std::string& b)
{
    return std::count(a.begin(), a.end(), '/') < std::count(b.begin(), b.end(), '/');
}

// A folder can hold several cards: only files under the chosen one count for it.
static bool in_card(const CardReport& report, const std::string& path)
{
    return path.compare(0, report.base.size(), report.base) == 0;
}

static void read_items(CardReport& report, const IniFile& ini)
{
    int function = report.function_of_card;
    bool known = function >= 0 && function < (int)FUNCTIONS.size();
    bool firmware = known && FUNCTIONS[(size_t)function].firmware;
    bool program = known && FUNCTIONS[(size_t)function].program;
    int firmware_section = ini_find_section(ini, FIRMWARE_GROUP);
    int program_section = ini_find_section(ini, PROGRAM_GROUP);
    for (const IniEntry& entry : ini.entries)
    {
        if (entry.section < 0)
        {
            continue;
        }
        if (entry.section == firmware_section)
        {
            add_item(report, ini, entry, FIRMWARE_GROUP, firmware);
        }
        else if (entry.section == program_section)
        {
            add_item(report, ini, entry, PROGRAM_GROUP, program);
        }
    }
}

static void add_item(CardReport& report, const IniFile& ini, const IniEntry& entry,
                     const char* group, bool active)
{
    int mode = atoi(entry.value.c_str());
    if (mode < MODE_ALWAYS || mode > MODE_IF_NEWER)
    {
        return; // 0: switched off
    }

    CardItem item;
    item.key = entry.key;
    item.name = entry.key;
    item.mode = mode;
    item.active = active;
    for (const KnownItem& known : KNOWN_ITEMS)
    {
        if (ini_same_text(known.group, group) && ini_same_text(known.key, entry.key))
        {
            item.name = known.name;
            item.has_file = true;
            item.path =
                clean_path(ini_get(ini, ini_find_section(ini, known.section), known.path_key, ""));
            resolve_file(report, item, known.companion);
            report.items.push_back(item);
            return;
        }
    }

    std::string key = lower(entry.key);
    // "CouplerConfig1" loads a module's program: Config in [Coupler1]. Not in the manual, but on
    // cards Automation Builder makes. For an SM560-S it is the safety program.
    if (key.rfind("couplerconfig", 0) == 0)
    {
        std::string slot = entry.key.substr(strlen("couplerconfig"));
        std::string section = "Coupler" + slot;
        item.path = clean_path(ini_get(ini, ini_find_section(ini, section), "Config", ""));
        item.has_file = true;
        item.name = contains(lower(item.path), "sm560") ? "Safety program"
                                                        : "Module in slot " + slot + " program";
        resolve_file(report, item, "");
        item.version.clear(); // the number in the name is the slot
        report.items.push_back(item);
        return;
    }
    if (key.rfind("coupler", 0) == 0)
    {
        std::string slot = entry.key.substr(strlen("coupler"));
        item.name = slot == "0" ? "Built-in module" : "Module in slot " + slot;
        item.name += ini_same_text(group, FIRMWARE_GROUP) ? " firmware" : " program";
        add_module_items(report, ini, item);
        return;
    }
    if (key.rfind("setip", 0) == 0)
    {
        item.name = "IP address (" + entry.key.substr(strlen("setip")) + ")";
    }
    else if (key == "exportlicense")
    {
        item.name = "License export";
    }
    else
    {
        // Not in ABB's manual: look for a path under the same key, so nothing is hidden.
        item.name = entry.key + " (not in the manual)";
        item.path = clean_path(ini_get(ini, ini_find_section(ini, "CPU"), entry.key, ""));
        item.has_file = !item.path.empty();
        resolve_file(report, item, "");
    }
    report.items.push_back(item);
}

// A module's section can name several files ("Firmware", "Boot"): one item for each.
static void add_module_items(CardReport& report, const IniFile& ini, const CardItem& base)
{
    int section = ini_find_section(ini, base.key);
    int added = 0;
    for (const IniEntry& entry : ini.entries)
    {
        std::string path = clean_path(entry.value);
        if (section < 0 || entry.section != section || path.empty() ||
            ini_same_text(entry.key, "Config") || contains(lower(entry.key), "_ip_"))
        {
            continue;
        }
        CardItem item = base;
        item.has_file = true;
        item.path = path;
        if (!ini_same_text(entry.key, "Firmware"))
        {
            item.name += " (" + entry.key + ")";
        }
        resolve_file(report, item, "");
        report.items.push_back(item);
        added++;
    }
    if (added == 0)
    {
        CardItem item = base;
        item.has_file = true;
        report.items.push_back(item);
    }
}

static void resolve_file(CardReport& report, CardItem& item, const char* companion)
{
    if (item.path.empty())
    {
        return;
    }
    item.file = find_file(report, item.path);
    item.version = card_version_in_name(file_name_of(item.path));
    if (companion[0] == '\0')
    {
        return;
    }
    if (companion[0] == '=')
    {
        size_t dot = item.path.find_last_of('.');
        item.companion = item.path.substr(0, dot) + (companion + 1);
    }
    else
    {
        item.companion = item.path + companion;
    }
    item.companion_found = find_file(report, item.companion) >= 0;
}

// Lines are "key=code;text" with ';' comments between (p. 1630). ABB doesn't list the codes, so
// the text decides, and the code is shown as it is.
static void read_results(CardReport& report)
{
    size_t start = 0;
    while (start < report.result_text.size())
    {
        size_t end = report.result_text.find('\n', start);
        end = end == std::string::npos ? report.result_text.size() : end;
        std::string line = ini_trim(report.result_text.substr(start, end - start));
        start = end + 1;
        size_t equals = line.find('=');
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[' ||
            equals == std::string::npos)
        {
            continue;
        }

        CardResult result;
        result.key = ini_trim(line.substr(0, equals));
        result.text = ini_trim(line.substr(equals + 1));
        std::string text = lower(result.text);
        bool failed = contains(text, "error") || contains(text, "fail") ||
                      contains(text, "missing") || contains(text, "incompatib") ||
                      contains(text, "not found") || contains(text, "mismatch");
        bool worked = contains(text, "success") || contains(text, "done") ||
                      ends_with(text, ";ok") || ends_with(text, " ok");
        if (contains(text, "no error"))
        {
            failed = false;
            worked = true;
        }
        result.severity = failed ? Severity::PROBLEM : worked ? Severity::OK : Severity::INFO;
        report.results.push_back(result);
    }
}

static void build_facts(CardReport& report, const IniFile& ini)
{
    int function = report.function_of_card;
    if (report.ini_file < 0)
    {
        add_fact(report, "Card loads", "Nothing: no SDCARD.INI", Severity::PROBLEM);
    }
    else if (function < 0 || function >= (int)FUNCTIONS.size())
    {
        add_fact(report, "Card loads", "Unknown: FunctionOfCard is missing or not 0 to 6",
                 Severity::PROBLEM);
    }
    else
    {
        add_fact(report, "Card loads", FUNCTIONS[(size_t)function].text,
                 function == 0 ? Severity::PROBLEM : Severity::OK);
    }

    const CardItem* firmware = find_item(report, "CPUFW");
    int loose = find_loose_firmware(report);
    if (firmware != nullptr && firmware->active)
    {
        std::string version =
            firmware->version.empty() ? file_name_of(firmware->path) : firmware->version;
        add_fact(report, "CPU firmware",
                 version + " (loads " + card_mode_text(firmware->mode) + ")",
                 firmware->file >= 0 ? Severity::OK : Severity::PROBLEM);
    }
    else if (loose >= 0)
    {
        std::string name = file_name_of(report.files[(size_t)loose].path);
        std::string version = card_version_in_name(name);
        add_fact(report, "CPU firmware",
                 (version.empty() ? name : version) + " is on the card, but not set to load",
                 Severity::WARNING);
    }
    else
    {
        add_fact(report, "CPU firmware", "None on this card. The PLC keeps what it has.",
                 Severity::INFO);
    }

    const CardItem* program = find_item(report, "UserProgram");
    if (program != nullptr && program->file >= 0)
    {
        const CardFile& file = report.files[(size_t)program->file];
        std::string value = file_name_of(file.path) + ", " + card_size_text(file.size) + ", " +
                            card_time_text(file.write_time);
        value += program->active ? "" : " (not set to load)";
        add_fact(report, "Normal program", value,
                 program->active ? Severity::OK : Severity::WARNING);
    }
    else
    {
        add_fact(report, "Normal program",
                 program == nullptr ? "None set to load" : "File is missing",
                 program == nullptr ? Severity::WARNING : Severity::PROBLEM);
    }

    const CardItem* safety = find_safety_item(report);
    int loose_safety = find_safety_file(report);
    if (safety != nullptr && safety->file >= 0)
    {
        const CardFile& file = report.files[(size_t)safety->file];
        add_fact(report, "Safety program",
                 file_name_of(file.path) + ", " + card_size_text(file.size) + ", " +
                     card_time_text(file.write_time) +
                     (safety->active ? "" : " (not set to load)"),
                 safety->active ? Severity::OK : Severity::WARNING);
    }
    else if (safety != nullptr)
    {
        add_fact(report, "Safety program", "File is missing", Severity::PROBLEM);
    }
    else if (loose_safety >= 0)
    {
        add_fact(report, "Safety program",
                 "Maybe " + report.files[(size_t)loose_safety].path + ", but it isn't set to load",
                 Severity::WARNING);
    }
    else
    {
        add_fact(report, "Safety program", "None on this card", Severity::WARNING);
    }

    std::string addresses = ip_addresses(ini);
    if (!addresses.empty())
    {
        add_fact(report, "IP addresses", addresses, Severity::INFO);
    }

    int failed = 0;
    for (const CardResult& result : report.results)
    {
        failed += result.severity == Severity::PROBLEM ? 1 : 0;
    }
    if (report.result_file < 0)
    {
        add_fact(report, "Last load", "No SDCARD.RDY, so no record of one", Severity::INFO);
    }
    else
    {
        std::string when = card_time_text(report.files[(size_t)report.result_file].write_time);
        add_fact(report, "Last load",
                 failed > 0 ? when + ": " + std::to_string(failed) + " failed"
                            : when + ": no errors recognized",
                 failed > 0 ? Severity::PROBLEM : Severity::INFO);
    }
}

static void build_findings(CardReport& report)
{
    if (report.files_cut_off)
    {
        add_finding(report, Severity::WARNING,
                    "This folder has more than 20,000 files, so it probably isn't a memory card.");
    }
    if (report.ini_file < 0)
    {
        add_finding(report, Severity::PROBLEM,
                    "No SDCARD.INI. The PLC needs it to load anything from a card.");
        return;
    }
    if (!report.base.empty())
    {
        add_finding(report, Severity::WARNING,
                    "SDCARD.INI is inside \"" + report.base.substr(0, report.base.size() - 1) +
                        "\". On the real card, that folder's contents belong at the top of the "
                        "card, not the folder itself (p. 1600).");
    }
    if (report.function_of_card == 0)
    {
        add_finding(report, Severity::PROBLEM,
                    "FunctionOfCard is 0, so the PLC ignores this card. Cards that restart the "
                    "PLC by themselves are set back to 0 after they load (p. 1604).");
    }

    check_items(report);
    check_firmware(report);

    for (const CardResult& result : report.results)
    {
        if (result.severity == Severity::PROBLEM)
        {
            add_finding(report, Severity::PROBLEM,
                        "The last load reported " + result.key + " = " + result.text);
        }
    }
    const CardItem* safety = find_safety_item(report);
    if (safety != nullptr && safety->active)
    {
        add_finding(report, Severity::INFO,
                    "The safety CPU only takes this program if it has none already. Setting its "
                    "switches to FE at power-up deletes the old one (safety manual p. 40, 44).");
    }
    if (report.function_of_card > 0 && find_item(report, "CPUFW") == nullptr)
    {
        add_finding(report, Severity::WARNING,
                    "This card loads no CPU firmware, so the PLC must already have firmware that "
                    "fits this program. Press VAL on the PLC to see its version.");
    }
    std::stable_sort(report.findings.begin(), report.findings.end(), worse_first);
}

static void check_items(CardReport& report)
{
    int active = 0;
    for (size_t i = 0; i < report.items.size(); i++)
    {
        const CardItem item = report.items[i];
        if (!item.active)
        {
            if (report.function_of_card != 0)
            {
                add_finding(report, Severity::WARNING,
                            item.name + " is switched on, but FunctionOfCard leaves it out, so "
                                        "it won't load.");
            }
            continue;
        }
        active++;
        if (item.has_file && item.path.empty())
        {
            add_finding(report, Severity::PROBLEM,
                        item.name + " is switched on, but SDCARD.INI gives no file for it.");
        }
        else if (item.has_file && item.file < 0)
        {
            add_finding(report, Severity::PROBLEM,
                        item.name + ": the file is missing from the card (" + item.path + ").");
        }
        else if (!item.companion.empty() && !item.companion_found)
        {
            add_finding(report, Severity::PROBLEM,
                        item.name + ": " + file_name_of(item.companion) +
                            " is missing. The PLC needs both files (p. 1603).");
        }
    }
    if (active == 0 && report.function_of_card > 0)
    {
        add_finding(report, Severity::PROBLEM,
                    "The card is set to load something, but nothing it covers is switched on.");
    }
}

static void check_firmware(CardReport& report)
{
    bool sets_ip = false;
    for (const CardItem& item : report.items)
    {
        sets_ip = sets_ip || (item.active && lower(item.key).rfind("setip", 0) == 0);
    }
    if (sets_ip)
    {
        add_finding(report, Severity::INFO,
                    "This card also sets IP addresses, which needs firmware 3.9 (p. 1639).");
    }

    const CardItem* found = find_item(report, "CPUFW");
    if (found == nullptr || !found->active || found->version.empty())
    {
        return;
    }
    const std::string version = found->version;
    if (card_compare_versions(version, VERSION_TXT_SINCE) >= 0)
    {
        if (find_file(report, VERSION_NAME) < 0 ||
            find_file(report, std::string(VERSION_NAME) + ".sig") < 0)
        {
            add_finding(report, Severity::PROBLEM,
                        "Version.txt or Version.txt.sig is missing next to SDCARD.INI. Firmware "
                        "3.2 and newer won't load without both (p. 1603).");
        }
    }
    if (card_compare_versions(version, REVISION_3_NEEDS) < 0)
    {
        add_finding(report, Severity::WARNING,
                    "Firmware " + version +
                        " can't run on a CPU whose part number ends in "
                        "R0378. Those need 3.6 or newer (p. 378).");
    }
    else
    {
        add_finding(report, Severity::INFO,
                    "If the PLC is on 3.4 or older now, it has to go to 3.5 with Automation "
                    "Builder before it can take " +
                        version + " (p. 1597).");
    }
    if (card_compare_versions(version, CM589_NEEDS) < 0)
    {
        add_finding(report, Severity::WARNING,
                    "Firmware " + version +
                        " is too old for a CM589 PROFINET module. It needs "
                        "3.5, and the CM589-PNIO-4 needs 3.6 (p. 1708).");
    }
    if (sets_ip && card_compare_versions(version, IP_FROM_CARD_SINCE) < 0)
    {
        add_finding(report, Severity::WARNING,
                    "The card sets IP addresses, but its firmware " + version +
                        " is older than 3.9 and can't do that (p. 1639).");
    }
}

static bool worse_first(const CardFinding& a, const CardFinding& b)
{
    return (int)a.severity < (int)b.severity;
}

static void add_finding(CardReport& report, Severity severity, const std::string& text)
{
    report.findings.push_back({ severity, text });
}

static void add_fact(CardReport& report, const char* label, const std::string& value,
                     Severity severity)
{
    report.facts.push_back({ label, value, severity });
}

// path is as in SDCARD.INI: from the top of the card, '/' or '\', any case. -1 if missing.
static int find_file(const CardReport& report, const std::string& path)
{
    std::string wanted = path;
    std::replace(wanted.begin(), wanted.end(), '\\', '/');
    size_t first = 0;
    while (first < wanted.size() && (wanted[first] == '/' || wanted[first] == '.'))
    {
        first++;
    }
    wanted = lower(report.base + wanted.substr(first));
    for (size_t i = 0; i < report.files.size(); i++)
    {
        if (lower(report.files[i].path) == wanted)
        {
            return (int)i;
        }
    }
    return -1;
}

static const CardItem* find_item(const CardReport& report, const char* key)
{
    for (const CardItem& item : report.items)
    {
        if (ini_same_text(item.key, key))
        {
            return &item;
        }
    }
    return nullptr;
}

static const CardItem* find_safety_item(const CardReport& report)
{
    for (const CardItem& item : report.items)
    {
        if (lower(item.key).rfind("couplerconfig", 0) == 0 && contains(lower(item.path), "sm560"))
        {
            return &item;
        }
    }
    return nullptr;
}

// A safety program lying on the card that SDCARD.INI doesn't mention. A guess: something named
// after the safety CPU or safety, or a .prg (the older AC500 programming system, which safety CPUs
// still use).
static int find_safety_file(const CardReport& report)
{
    for (size_t i = 0; i < report.files.size(); i++)
    {
        std::string path = lower(report.files[i].path);
        bool firmware = contains(path, "firmware") || ends_with(path, ".sig");
        bool named = contains(path, "sm560") || contains(path, "safety");
        if (in_card(report, report.files[i].path) &&
            (ends_with(path, ".prg") || (named && !firmware)))
        {
            return (int)i;
        }
    }
    return -1;
}

static int find_loose_firmware(const CardReport& report)
{
    for (size_t i = 0; i < report.files.size(); i++)
    {
        std::string name = lower(file_name_of(report.files[i].path));
        if (in_card(report, report.files[i].path) && contains(name, "systemfirmware") &&
            !ends_with(name, ".sig"))
        {
            return (int)i;
        }
    }
    return -1;
}

static std::string file_name_of(const std::string& path)
{
    size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

static std::string lower(const std::string& text)
{
    std::string result = text;
    for (char& c : result)
    {
        c = (char)tolower((unsigned char)c);
    }
    return result;
}

static bool ends_with(const std::string& text, const char* end)
{
    size_t len = strlen(end);
    return text.size() >= len && text.compare(text.size() - len, len, end) == 0;
}

static bool contains(const std::string& text, const char* part)
{
    return text.find(part) != std::string::npos;
}

// Without a comment stuck to the value, or quotes.
static std::string clean_path(const std::string& value)
{
    std::string path = ini_trim(value.substr(0, value.find(';')));
    path.erase(std::remove(path.begin(), path.end(), '"'), path.end());
    return path;
}

// "ETH1 192.168.0.10, ETH2 192.168.1.10", from every section, p. 1640.
static std::string ip_addresses(const IniFile& ini)
{
    std::string text;
    for (const IniEntry& entry : ini.entries)
    {
        size_t at = lower(entry.key).find("_ip_address");
        if (at == std::string::npos || entry.section < 0 || entry.value.empty())
        {
            continue;
        }
        const std::string& section = ini.sections[(size_t)entry.section];
        text += text.empty() ? "" : ", ";
        text += ini_same_text(section, "CPU") ? "" : section + " ";
        text += entry.key.substr(0, at) + " " + entry.value;
    }
    return text;
}
