#pragma once

#include "bulk.hpp"
#include "reader.hpp"

#include <stdint.h>

#include <map>
#include <string>
#include <vector>

struct Options
{
    std::string address;
    bool identify = false; // and nothing else
    bool list = false;
    std::string tags_file;
    int seconds = 30;    // of steady polling
    int every_ms = 1000; // how often a tag is read
    bool guide_mode = false;
    bool guide_download = false;
    bool guide_cable = false;
    int wait_s = 180; // for a person to do their part
    std::vector<std::string> writes;
    std::string folder;
    std::string stem; // folder and name of this run's files, without what tells them apart
};

// The library's bulk reading, and what it has told.
struct Poller
{
    Bulk* bulk = nullptr;
    std::vector<std::string> names; // by request
    std::vector<int> updates;
    std::vector<int64_t> updated_ms;
    int64_t longest_gap_ms = 0;
    bool indexed = false;
    std::map<std::string, int> leaf_by_name;
};

struct Check
{
    Options options;
    Reader reader;
    Poller poller;
    std::vector<std::string> picked; // what may be read, as the PLC spells it
    ReaderIdentity identity;
};

// How values read by number and by name compare.
struct Tally
{
    int compared = 0;
    int same = 0;
    int different = 0;
    int changing = 0;   // too fast to tell
    int unreadable = 0; // by name, or never by number
    int distinct = 0;   // values: if all are zero, being the same says little
    bool lost = false;  // the connection went
    std::string first;  // of those that are wrong
};

// Set by Ctrl+C. Everything that waits looks at it.
extern volatile long stopping;

// Connects, and says what the PLC is: no more than that is asked.
bool check_identify(Check& check);

// What the PLC has. No tag's value is read.
bool check_plc(Check& check);

// Writes the whole list and a suggestion of what to pick, and counts the kinds.
void check_write_lists(Check& check);

// Chooses the tags to read: those in the file, or the test tags. False when there are none.
bool check_pick(Check& check);

// Reads them, by number and by name.
void check_values(Check& check);

// Ticks the poller for so long.
void check_pass(Check& check, int ms);

// Compares these requests' values, a part of them if they are many.
void check_compare(Check& check, const std::vector<int>& requests, Tally& tally);
std::string check_tally_text(const Tally& tally);

bool check_reconnect(Check& check, int ms);

// The steps that need a person, and the writes.
void guided_run(Check& check);
void write_run(Check& check, const std::string& tag);
