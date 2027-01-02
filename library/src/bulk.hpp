#pragma once

// Bulk reading, for programs that poll a great many tags of a PLC all day: a data logger. Reads by
// symbol instance, takes UDTs apart with the PLC's own definitions, and notices when the PLC's
// program changed. Never writes, never waits. See docs/library-design.md section 16.
//
//     Bulk* bulk = bulk_create("Press", "192.168.1.10/1/0");
//     bulk_add(bulk, "Pump1", 1000);
//     each tick: bulk_tick(bulk), then look at bulk_events(bulk)

#include <stdint.h>

#include <string>
#include <vector>

enum class BulkType
{
    BOOL,
    INTEGER, // every whole number up to 64 bits; ULINT above the signed range wraps
    REAL,    // REAL and LREAL
    STRING,
};

struct BulkValue
{
    BulkType type = BulkType::INTEGER;
    bool good = false;
    int64_t integer = 0; // BOOL (0/1) and INTEGER
    double real = 0.0;
    std::string text;
};

// One value: a plain tag, or one member of a UDT or element of an array that was asked for.
struct BulkLeaf
{
    std::string name; // "Pump1.Motor.Speed", "Program:Main.Count": spelled as the PLC does
    int request = 0;  // what bulk_add returned
    int bits = 0;     // of an INTEGER: 8, 16, 32 or 64
    BulkValue value;
};

// Why a request can't be read, for a program to act on; the text beside it is for people.
enum class BulkProblem
{
    NONE,
    NOT_FOUND, // no such tag, member or element
    REFUSED,   // it is there, and the PLC will not give it
    UNUSABLE,  // it is there, and can't be used: its kind, its size, or a name that makes no sense
};

// One thing asked for. Its leaves are first_leaf .. first_leaf + leaf_count - 1.
struct BulkRequest
{
    std::string name;
    // As the PLC has it: "DINT", "DINT[200]", "BOOL[64]", a UDT's name. Empty until looked up, or
    // when it is not found.
    std::string type;
    int period_ms = 0;
    int first_leaf = 0;
    int leaf_count = 0;
    std::string error;                       // why it can't be read, or empty
    BulkProblem problem = BulkProblem::NONE; // always set together with error
    std::string note; // something left out, such as a member of a kind that can't be read
};

enum class BulkState
{
    DOWN, // not connected; tries again by itself
    CONNECTING,
    LOOKING_UP, // listing tags and definitions
    READING,
};

enum class BulkMode
{
    UNKNOWN,
    RUN,
    PROGRAM,
    FAULTED,
};

struct BulkStatus
{
    BulkState state = BulkState::DOWN;
    BulkMode mode = BulkMode::UNKNOWN;
    std::string error;    // why it is down; kept until it reads again
    bool by_name = false; // the PLC can't be read by instance
    int lookups = 0;      // times the tags were listed
    int busy_percent =
        0; // time spent reading against the time the rates allow; over 100 is behind
    int round_trip_us = 0; // of the last message
};

enum class BulkEventKind
{
    STATE,   // state, mode or error changed
    LAYOUT,  // the leaves were made anew: every leaf index from before is void
    UPDATED, // this request's leaves were just read, or went bad
};

struct BulkEvent
{
    BulkEventKind kind = BulkEventKind::STATE;
    int request = -1; // UPDATED
};

struct NetWatch;
struct Bulk;

Bulk* bulk_create(const char* name, const char* address);
void bulk_destroy(Bulk* bulk);

// Asks for a tag, an element, a member, or a whole UDT or array. Any time. Returns its number.
int bulk_add(Bulk* bulk, const char* name, int period_ms);

// One pass. Connects, looks up, reads what is due, takes what has arrived.
void bulk_tick(Bulk* bulk);

// What the last tick brought. Good until the next one. Leaves are bad until their first UPDATED. A
// request that can't be read at all has no leaves and no UPDATED, only an error after LAYOUT.
const std::vector<BulkEvent>& bulk_events(const Bulk* bulk);

const std::vector<BulkRequest>& bulk_requests(const Bulk* bulk);
const std::vector<BulkLeaf>& bulk_leaves(const Bulk* bulk);
const BulkStatus& bulk_status(const Bulk* bulk);

// Sleeps until one of these has an answer waiting or something due, or until max_ms passed.
void bulk_wait(Bulk* const* bulks, int count, int max_ms);

// For a program that sleeps on other things too: adds the socket if an answer is waited for, and
// says in how many ms it has something to do by itself.
void bulk_watch(const Bulk* bulk, std::vector<NetWatch>& watches);
int bulk_until_due(const Bulk* bulk);

// Nothing of a round is under way: what was due has been read, or can't be now. Rates are read on
// the whole multiples of their period, so PLCs with the same one begin their rounds together.
bool bulk_is_idle(const Bulk* bulk);

// A tag of the PLC, or a member of a structure, for a person to choose from.
struct BulkListed
{
    std::string name; // "Pump1", "Program:Main.Count"
    std::string type; // "DINT", "STRING", or a UDT's name
    bool is_udt = false;
    int dimensions[3] = {}; // of an array, else zero
    int tag_type = -1;      // TAG_* of plc.hpp that one value of it goes into, or -1
    int structure = -1;     // which one in bulk_lister_structures. Strings have one too
};

struct BulkListedStructure
{
    std::string name;
    bool is_text = false;            // a string
    std::vector<BulkListed> members; // but hidden ones; none when the PLC does not tell
};

// Lists every tag without waiting, over a connection of its own. Tick it until that says it is
// over, then look at the error, and at the rest if there is none. To stop halfway, cancel it and
// go on ticking: it is over when the PLC has given the answer that was on its way, and let go of
// the connection. Destroying it at once is fine too, but a PLC may hold the connection for
// minutes.
struct BulkLister;
BulkLister* bulk_lister_create(const char* address);
void bulk_lister_destroy(BulkLister* lister);
bool bulk_lister_tick(BulkLister* lister); // false when it is over
void bulk_lister_cancel(BulkLister* lister);
const std::string& bulk_lister_error(const BulkLister* lister);
// While it goes on, as far as it got. They may be taken with std::move when it is over.
std::vector<BulkListed>& bulk_lister_tags(BulkLister* lister);
std::vector<BulkListedStructure>& bulk_lister_structures(BulkLister* lister);

// Every tag of the PLC but hidden and system ones. Connects, lists, disconnects, and WAITS for all
// of it, many seconds on a large PLC: not for use inside a loop. False with the reason in error.
bool bulk_list(const char* address, std::vector<BulkListed>& out, std::string& error);
