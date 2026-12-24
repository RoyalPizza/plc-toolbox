#pragma once

// Every shared type, enum, and limit in the library. project.hpp and engine.hpp
// include this; a caller that only wants the types includes this alone.
// See docs/library-design.md section 5.3.

#include <stdint.h>

struct sqlite3;

// ---------------------------------------------------------------------------
//  Limits. Fixed arrays, no allocation anywhere on the polling path. Expected
//  scale is 2-3 PLCs and tens of tags, so these are already generous.
// ---------------------------------------------------------------------------

#define MAX_PLCS 8
#define MAX_GROUPS 64
#define MAX_TAGS 512
#define MAX_NAME 512 // a Logix path runs to a few hundred characters
#define MAX_ADDRESS 128
#define MAX_WRITE_QUEUE 32
#define MAX_EVENT 512
#define MAX_PATH_CHARS 1024 // UTF-8 bytes

// Charts, milestone 3. MAX_PLOT_POINTS is per series per draw: a chart asks for
// window_ms / interval_ms points and gets no more than this however wide the
// window is opened.
#define MAX_CHARTS 32
#define MAX_CHART_TAGS 512 // chart_tags rows across the whole project
#define MAX_PLOT_POINTS 4096
#define PALETTE_COUNT 8

#define MIN_PERIOD_MS 10     // below this is not real over TCP (section 5.7)
#define RECONNECT_MS 5000    // fixed retry while a PLC is down
#define POLL_TIMEOUT_MS 2000 // one-shot calls only; the tick loop never blocks
#define SCHEMA_VERSION 1

enum
{
    TAG_BOOL,
    TAG_INT,
    TAG_DINT,
    TAG_REAL,
    TAG_TYPE_COUNT
};
enum
{
    PROTO_SIM,
    PROTO_ABCIP,
    PROTO_S7,
    PROTO_COUNT
};
enum
{
    HEALTH_UNKNOWN,
    HEALTH_GOOD,
    HEALTH_BAD
};

// What protocol_write says. Refused leaves the connection fine; broken does not.
enum
{
    WRITE_REFUSED = -1,
    WRITE_BROKEN = -2
};

// No union. One less thing to misread in a debugger, and printing it is a
// switch. STRING arrives with Allen-Bradley, where real string tags exist.
struct Value
{
    unsigned char type;
    unsigned char good;
    int32_t i; // BOOL (0/1), INT, DINT
    float f;   // REAL
};

struct Plc
{
    int id; // sqlite rowid
    char name[MAX_NAME];
    int protocol;
    char address[MAX_ADDRESS];
    // runtime
    int connected;
    int connecting;      // started, not answered yet
    int sock;            // -1 until a real protocol needs it
    void* state;         // protocol-owned, freed by disconnect
    int64_t retry_at_ms; // next reconnect attempt while disconnected
    int health;
    char health_text[MAX_NAME];
};

struct Group
{
    int id, plc_index;
    char name[MAX_NAME];
    int period_ms;
    // runtime
    int first_tag, tag_count; // this group's slice of Project.tags
    int64_t next_due_ms;
    int pending;
};

struct Tag
{
    int id, group_index;
    char name[MAX_NAME];
    unsigned char type;
    // runtime
    Value last;
    int have_last;
    int health;
};

struct WriteRequest
{
    int tag_index;
    Value value;
};

// A saved chart, and one tag on it. Sliced the same way a group's tags are:
// chart_tags arrive ordered by chart, so a chart's series are the contiguous
// slice &p->chart_tags[c->first_series] of c->series_count entries.
struct Chart
{
    int id; // sqlite rowid
    char name[MAX_NAME];
    int window_ms, interval_ms;
    int y_auto;
    double y_min, y_max;
    // runtime
    int first_series, series_count;
};

struct ChartTag
{
    int chart_index, tag_index;
    unsigned int color; // 0xRRGGBB
};

// Tags are stored sorted by group, so a group's tags are the contiguous slice
// &p->tags[g->first_tag] of g->tag_count entries. The tick loop never searches
// and never allocates. Array indices do not survive a configuration change --
// the sqlite rowid is the stable identity, not the index.
struct Project
{
    sqlite3* db;
    char path[MAX_PATH_CHARS];
    int plc_count;
    Plc plcs[MAX_PLCS];
    int group_count;
    Group groups[MAX_GROUPS];
    int tag_count;
    Tag tags[MAX_TAGS];
    int chart_count;
    Chart charts[MAX_CHARTS];
    int chart_tag_count;
    ChartTag chart_tags[MAX_CHART_TAGS];
    int running;
    int64_t stop_at_ms;     // auto-stop deadline, 0 for no budget
    int64_t recorded_to_ms; // wall clock of the last tick, or of the newest row in the file
    int value_rows;         // rows in tag_values, kept here because counting them is slow

    // The last thing that happened inside the tick loop, where there is no caller to return
    // an error to. event_count going up is how a caller knows there is a new one.
    int event_count;
    int event_failed;
    char event_text[MAX_EVENT];

    int writes_done;
    int writes_failed;
    int write_count;
    WriteRequest write_queue[MAX_WRITE_QUEUE];
};

// ---------------------------------------------------------------------------
//  Shared helpers (plc.cpp).
//
//  Every fallible function in the library returns an int: zero or a count on
//  success, negative on failure, with the explanation in plc_last_error().
// ---------------------------------------------------------------------------

const char* plc_version(void);
const char* plc_sqlite_version(void);

const char* plc_last_error(void);
void plc_set_error(const char* fmt, ...);

int64_t plc_monotonic_ms(void); // scheduling: immune to the clock moving
int64_t plc_wall_ms(void);      // row timestamps: unix ms, UTC

int plc_value_changed(Value a, Value b);
int plc_value_text(Value v, char* buf, int size);
int plc_value_parse(int type, const char* text, Value* out);

// Names to and from the enums. The CLI takes them off a command line and the
// GUI will put them in a combo box, so they belong here rather than in either.
const char* plc_type_name(int type);
int plc_type_from_name(const char* name); // -1 if unknown
const char* plc_protocol_name(int protocol);
const char* plc_protocol_label(int protocol); // the full name, for a screen
int plc_protocol_from_name(const char* name); // -1 if unknown
const char* plc_health_name(int health);

// The preset chart palette (section 7.5). Adding a tag to a chart takes the next
// color; the stored column is still 0xRRGGBB, so a full picker can replace this
// later without touching a project file. The index wraps.
unsigned int plc_palette_color(int index);

// ---------------------------------------------------------------------------
//  One-shot operations (engine.cpp, section 5.8). Bounded: connect, do one
//  thing, disconnect. No engine state, no persistent connections, no retries.
//  All three are diagnostic and never write to tag_values, which is what
//  separates them from running the engine for a while.
// ---------------------------------------------------------------------------

int plc_read_all(Project* project, Value* out, int max);
int plc_health_check(Project* project);
int plc_browse(Project* project, int plc_index, char names[][MAX_NAME], unsigned char* types,
               int max);
