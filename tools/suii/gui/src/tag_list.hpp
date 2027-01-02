#pragma once

// The tags a PLC has, for choosing from while typing a name on the Tags page. Loaded when asked
// to, over a connection of its own, a step at a time between frames. In memory only, by the PLC's
// address, until Suii closes. See docs/gui-design.md section 7.4.

#include "bulk.hpp"

#include <stdint.h>

#include <string>
#include <unordered_map>
#include <vector>

#define TAG_MATCHES_MAX 200 // suggestions shown; more of them only says to type more

struct TagMember // of a structure, or of one inside it: "Motor.Speed"
{
    std::string path;
    std::string lower;
    BulkListed what;
};

struct TagList
{
    std::string address;
    BulkLister* lister = nullptr; // while loading
    bool stopping = false;
    std::string error;      // of the last time it was loaded
    int64_t started_ms = 0; // monotonic
    int64_t loaded_ms = 0;

    std::vector<BulkListed> tags;
    std::vector<BulkListedStructure> structures;
    std::vector<std::string> lower; // the tags' names
    std::unordered_map<std::string, int> by_name;
    std::vector<std::vector<TagMember>> members; // of each structure, worked out when first needed
};

struct TagMatch
{
    std::string name; // whole, as the PLC spells it
    std::string type; // "DINT", "Pump[20]"
    int tag_type = -1;
    char next = 0; // '.' or '[' to open it; 0 when it is a value
};

enum class TagKnown
{
    UNLISTED, // nobody can say
    GOOD,     // tag_type fits it
    DOUBTFUL, // the list says that it will not work, and why
    WRONG,    // it can't be trended, and why
};

// What was typed: what that is, and what it could become.
struct TagSearch
{
    TagKnown known = TagKnown::UNLISTED;
    int tag_type = -1;
    std::string type;
    std::string note;
    std::vector<TagMatch> matches; // the best first
    int found = 0;                 // with those beyond TAG_MATCHES_MAX
};

const TagList* tag_list_find(const char* address); // or nullptr
void tag_list_load(const char* address); // again, when there is one. The old one stays until then
void tag_list_stop(const char* address);
bool tag_lists_tick(); // every pass of the main loop. Whether one is being loaded
void tag_lists_close();

void tag_list_search(const TagList* list, const char* text, TagSearch* search);

// One spelling for each tag: lower case, and "\Main.X" as "program:main.x".
std::string tag_list_key(const char* name);
