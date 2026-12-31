#include "card_tree.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

enum class Match
{
    NAME,   // the whole name
    ENDS,   // the end of the name
    HAS,    // anywhere in the name
    INSIDE, // the name of a folder it is in
};

struct Purpose
{
    Match match;
    const char* pattern; // lower case
    Certainty certainty;
    const char* text;
};

// One file or folder on its way into the tree. The key sorts parents before what is in them and
// folders before files.
struct Entry
{
    std::string key;
    std::string path;
    int file = -1;
};

// The first match wins. Pages: 3ADR010583.
constexpr std::array<Purpose, 21> FOLDERS = { {
    { Match::NAME, "firmware", Certainty::LIKELY, "Firmware files, one folder for each part." },
    { Match::NAME, "cpufw", Certainty::MANUAL,
      "The CPU's main firmware. Its version is the C number under VAL (p. 1602)." },
    { Match::NAME, "bootfw", Certainty::MANUAL,
      "Boot firmware: starts the CPU's other firmware (p. 1602)." },
    { Match::NAME, "updatefw", Certainty::MANUAL,
      "Update firmware: the part of the CPU that loads from the SD card (p. 1602)." },
    { Match::NAME, "displayfw", Certainty::MANUAL,
      "Firmware for the CPU's screen. Its version is the d number under VAL (p. 1602)." },
    { Match::HAS, "cm589", Certainty::LIKELY, "Firmware for the CM589 PROFINET module." },
    { Match::HAS, "sm560", Certainty::LIKELY, "Firmware for the SM560-S safety CPU." },
    { Match::NAME, "userdata", Certainty::LIKELY, "The programs and their data." },
    { Match::NAME, "userprg", Certainty::LIKELY, "The normal CPU's program." },
    { Match::NAME, "coupler", Certainty::LIKELY,
      "Programs for the modules left of the CPU, such as the safety CPU." },
    { Match::NAME, "confdata", Certainty::LIKELY, "Saved configuration data. Often empty." },
    { Match::NAME, "retdat", Certainty::LIKELY,
      "Saved values the PLC keeps without power (retain data). Often empty." },
    { Match::NAME, "userdat", Certainty::LIKELY,
      "Data files the program itself saves. Often empty." },
    { Match::NAME, "userproj", Certainty::LIKELY,
      "Room for the project's source. If it holds a project, keep a copy: it is the original." },
    { Match::NAME, "plclogic", Certainty::LIKELY, "Extra files that go with the program." },
    { Match::NAME, "visu", Certainty::LIKELY,
      "The program's own screens, shown as a web page by the PLC." },
    { Match::NAME, "memory card", Certainty::MANUAL,
      "A card made by Automation Builder. What is in it goes on the card, not the folder "
      "(p. 1600)." },
    { Match::HAS, "updatefirmware", Certainty::LIKELY,
      "A whole card that loads firmware. Copy what is in it to the SD card." },
    { Match::HAS, "updatebootproject", Certainty::LIKELY,
      "A whole card that loads the programs. Copy what is in it to the SD card." },
    { Match::NAME, "system volume information", Certainty::LIKELY,
      "Made by Windows. Nothing to do with the PLC." },
    { Match::NAME, "license", Certainty::MANUAL, "License files for the PLC (p. 1630)." },
} };

constexpr std::array<Purpose, 32> FILES = { {
    { Match::NAME, "sdcard.ini", Certainty::MANUAL,
      "The instructions: tells the PLC what to load from this card (p. 1604)." },
    { Match::NAME, "sdcard.rdy", Certainty::MANUAL,
      "Written by the PLC after loading: what worked and what failed (p. 1603)." },
    { Match::NAME, "version.txt", Certainty::MANUAL,
      "Which firmware versions go together. Needed to load firmware (p. 1603)." },
    { Match::NAME, "version.txt.sig", Certainty::MANUAL,
      "Proves Version.txt is ABB's. Needed to load firmware (p. 1603)." },
    { Match::ENDS, ".vinfo", Certainty::LIKELY,
      "An empty file whose name repeats the version. The PLC shouldn't need it." },
    { Match::ENDS, ".sig", Certainty::MANUAL,
      "Signature: proves the file with the same name is real and unchanged (p. 1603)." },
    { Match::NAME, "application.app", Certainty::MANUAL,
      "The normal program itself, compiled. Can't be turned back into the project (p. 1603)." },
    { Match::NAME, "application.crc", Certainty::MANUAL,
      "Checksum: lets the PLC see that Application.app isn't damaged (p. 1603)." },
    { Match::NAME, "application.err", Certainty::MANUAL,
      "A program the PLC refused to load and renamed (p. 4928)." },
    { Match::HAS, "systemfirmware", Certainty::MANUAL,
      "The CPU's main firmware, the one that matters most (p. 1602)." },
    { Match::HAS, "bootfirmware", Certainty::MANUAL,
      "Boot firmware: starts the CPU's other firmware (p. 1602)." },
    { Match::HAS, "updatefirmware", Certainty::MANUAL,
      "Update firmware: the part of the CPU that loads from the SD card (p. 1602)." },
    { Match::HAS, "displayfirmware", Certainty::MANUAL, "Firmware for the screen (p. 1602)." },
    { Match::HAS, "sm560-s_config", Certainty::LIKELY,
      "The safety program, packed, for the SM560-S." },
    { Match::HAS, "sm560-s_couplerfirmware", Certainty::LIKELY,
      "Firmware for the SM560-S safety CPU. New firmware means testing the safety again." },
    { Match::HAS, "sm560-s_couplerboot", Certainty::LIKELY,
      "Boot code for the SM560-S safety CPU." },
    { Match::HAS, "cm589", Certainty::LIKELY, "Firmware for the CM589 PROFINET module." },
    { Match::HAS, "couplerfirmware", Certainty::LIKELY, "Firmware for a module." },
    { Match::HAS, "_config_", Certainty::LIKELY, "The configuration or program of a module." },
    { Match::NAME, "webvisu.htm", Certainty::MANUAL,
      "The web page to open in a browser: http://<PLC address>/webvisu.htm (p. 73)." },
    { Match::NAME, "webvisu.cfg.json", Certainty::LIKELY, "Settings for the web page." },
    { Match::NAME, "webvisu.js", Certainty::LIKELY, "The code that runs the web page." },
    { Match::NAME, "webvisu-support.js", Certainty::LIKELY, "More code for the web page." },
    { Match::HAS, "diag_cm589", Certainty::LIKELY,
      "Error texts for the CM589. Worth opening in Notepad to look up a message." },
    { Match::HAS, "diag_v3_sm560", Certainty::LIKELY,
      "Error texts for the safety CPU. Worth opening in Notepad to look up a message." },
    { Match::HAS, "diag_", Certainty::LIKELY,
      "Error texts shown on the screens. Worth opening in Notepad to look up a message." },
    { Match::HAS, "imagepool", Certainty::LIKELY, "List of the pictures the screens use." },
    { Match::HAS, "alarm", Certainty::LIKELY, "Texts for the alarm list on the screens." },
    { Match::HAS, "textlist", Certainty::LIKELY, "Texts shown on the screens." },
    { Match::INSIDE, "visu", Certainty::LIKELY, "Part of the program's screens." },
    { Match::INSIDE, "userproj", Certainty::LIKELY,
      "Maybe the project's source. Keep a copy of it." },
    { Match::ENDS, ".nxf", Certainty::LIKELY, "Firmware for a communication module." },
} };

static void add_entry(std::vector<Entry>& entries, const std::string& path, int file);
static bool matches(const Purpose& purpose, const std::string& name, const std::string& path);
static bool by_key(const Entry& a, const Entry& b);
static bool same_key(const Entry& a, const Entry& b);
static bool is_version_folder(const std::string& name);
static std::string last_name(const std::string& path);
static std::string lower(const std::string& text);

void card_tree_build(const CardReport& report, std::vector<CardNode>& nodes)
{
    std::vector<Entry> entries;
    for (const std::string& folder : report.folders)
    {
        add_entry(entries, folder, -1);
    }
    for (size_t i = 0; i < report.files.size(); i++)
    {
        add_entry(entries, report.files[i].path, (int)i);
    }
    std::sort(entries.begin(), entries.end(), by_key);
    entries.erase(std::unique(entries.begin(), entries.end(), same_key), entries.end());

    nodes.clear();
    std::vector<int> open; // the folders around the current entry
    for (const Entry& entry : entries)
    {
        CardNode node;
        node.name = last_name(entry.path);
        node.depth = (int)std::count(entry.path.begin(), entry.path.end(), '/');
        node.file = entry.file;
        node.purpose = card_purpose(entry.path, entry.file < 0, node.certainty);
        int index = (int)nodes.size();
        while ((int)open.size() > node.depth)
        {
            nodes[(size_t)open.back()].next = index;
            open.pop_back();
        }
        node.next = index + 1;
        nodes.push_back(node);
        if (entry.file < 0)
        {
            open.push_back(index);
        }
    }
    for (int index : open)
    {
        nodes[(size_t)index].next = (int)nodes.size();
    }
}

std::string card_purpose(const std::string& path, bool is_folder, Certainty& certainty)
{
    std::string whole = lower(path);
    std::string name = last_name(whole);
    certainty = Certainty::UNKNOWN;
    if (is_folder)
    {
        if (is_version_folder(name))
        {
            certainty = Certainty::LIKELY;
            std::replace(name.begin(), name.end(), '_', '.');
            return "Version " + name + ".";
        }
        for (const Purpose& purpose : FOLDERS)
        {
            if (matches(purpose, name, whole))
            {
                certainty = purpose.certainty;
                return purpose.text;
            }
        }
        return "";
    }
    for (const Purpose& purpose : FILES)
    {
        if (matches(purpose, name, whole))
        {
            certainty = purpose.certainty;
            return purpose.text;
        }
    }
    return "";
}

// Also adds the folders it is in; the same one twice is dropped later.
static void add_entry(std::vector<Entry>& entries, const std::string& path, int file)
{
    std::string small = lower(path);
    std::string key;
    size_t start = 0;
    size_t slash = small.find('/');
    while (slash != std::string::npos)
    {
        key += '\1' + small.substr(start, slash - start) + '\0';
        entries.push_back({ key, path.substr(0, slash), -1 });
        start = slash + 1;
        slash = small.find('/', start);
    }
    key += (file < 0 ? '\1' : '\2') + small.substr(start) + '\0';
    entries.push_back({ key, path, file });
}

static bool matches(const Purpose& purpose, const std::string& name, const std::string& path)
{
    size_t len = strlen(purpose.pattern);
    switch (purpose.match)
    {
        case Match::NAME:
            return name == purpose.pattern;
        case Match::ENDS:
            return name.size() >= len &&
                   name.compare(name.size() - len, len, purpose.pattern) == 0;
        case Match::HAS:
            return name.find(purpose.pattern) != std::string::npos;
        case Match::INSIDE:
            return ("/" + path).find("/" + std::string(purpose.pattern) + "/") !=
                   std::string::npos;
    }
    return false;
}

static bool by_key(const Entry& a, const Entry& b)
{
    return a.key < b.key;
}

static bool same_key(const Entry& a, const Entry& b)
{
    return a.key == b.key;
}

// "3_8_1"
static bool is_version_folder(const std::string& name)
{
    return !name.empty() && isdigit((unsigned char)name[0]) &&
           name.find('_') != std::string::npos &&
           name.find_first_not_of("0123456789_") == std::string::npos;
}

static std::string last_name(const std::string& path)
{
    size_t slash = path.find_last_of('/');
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
