#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Reads an ABB AC500 V3 memory card (or a folder copied from one) and works out what it would do
// to the PLC. Never writes to it. Formats: ABB 3ADR010583 (AC500 V3 PLC Automation manual, for
// Automation Builder 2.9.1), p. 1597-1607 and 1639-1641. Page numbers in card.cpp are from it.

enum class Severity
{
    PROBLEM,
    WARNING,
    INFO,
    OK,
};

// A file on the card.
struct CardFile
{
    std::string path; // from the opened folder, with '/'
    uint64_t size = 0;
    uint64_t write_time = 0; // FILETIME
};

// Something SDCARD.INI switches on: a firmware part, the program, an IP address.
struct CardItem
{
    std::string name;      // for people: "CPU system firmware"
    std::string key;       // as in SDCARD.INI: "CPUFW"
    int mode = 0;          // 11 always, 12 if different, 13 if newer
    bool active = false;   // FunctionOfCard includes this item's group
    bool has_file = false; // false for settings such as an IP address
    std::string path;      // as written in SDCARD.INI
    int file = -1;         // into CardReport::files, -1 if missing
    std::string companion; // the .sig or .crc that must sit next to it, or ""
    bool companion_found = false;
    std::string version; // from the file name, or ""
};

// One line of SDCARD.RDY, the PLC's own record of the last load.
struct CardResult
{
    std::string key;
    std::string text;
    Severity severity = Severity::INFO;
};

// One line of the overview.
struct CardFact
{
    std::string label;
    std::string value;
    Severity severity = Severity::INFO;
};

struct CardFinding
{
    Severity severity = Severity::INFO;
    std::string text;
};

struct CardReport
{
    std::string folder; // UTF-8, with a trailing backslash
    std::string name;   // short name for the status bar
    std::vector<CardFile> files;
    std::vector<std::string> folders; // every folder, so empty ones show too
    std::vector<std::string> cards;   // folders with an SDCARD.INI: "" or "x/", nearest first
    bool files_cut_off = false;       // too many files to be a memory card
    std::string base;                 // folder of SDCARD.INI inside the card, "" or "x/"
    int ini_file = -1;
    int result_file = -1;
    int function_of_card = -1; // -1: not given
    std::string ini_text;
    std::string result_text;
    std::vector<CardItem> items;
    std::vector<CardResult> results;
    std::vector<CardFact> facts;       // the overview, most important first
    std::vector<CardFinding> findings; // worst first
};

// Reads the card in folder (UTF-8). Returns false if the folder can't be read; a folder that
// isn't a memory card still gives a report that says so. card picks one of CardReport::cards when
// the folder holds several; "" takes the first.
bool card_load(const std::string& folder, const std::string& card, CardReport& out);

// True if an SDCARD.INI is at the top of folder.
bool card_is_present(const std::string& folder);

// The whole report as plain text, for pasting into a message.
std::string card_report_text(const CardReport& report);

// "3.7.0.99" out of "AC500_V3_SystemFirmware_V3.7.0.99_zzz.tar.bz2"; "" if there is none.
std::string card_version_in_name(const std::string& name);

// Compares dotted versions number by number: below zero if a is older, 0 if equal, above if newer.
int card_compare_versions(const std::string& a, const std::string& b);

// "always", "if different", "if newer".
const char* card_mode_text(int mode);

// "PROBLEM", "CHECK", "NOTE", "OK".
const char* card_severity_text(Severity severity);

// "1.4 MB".
std::string card_size_text(uint64_t size);

// "2026-12-30 17:08", local time.
std::string card_time_text(uint64_t write_time);
