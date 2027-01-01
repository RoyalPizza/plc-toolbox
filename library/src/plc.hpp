#pragma once

// The types, enums and limits every part of the library shares. Nothing here knows about a project
// file: those types are in project.hpp. See docs/library-design.md section 5.3.

#include <stdint.h>

// ---------------------------------------------------------------------------
//  Limits. Fixed arrays, no allocation anywhere on the polling path. Expected
//  scale is 2-3 PLCs and tens of tags, so these are already generous.
// ---------------------------------------------------------------------------

#define MAX_TAGS 512 // in one poll, and in one project
#define MAX_NAME 512 // a Logix path runs to a few hundred characters
#define MAX_ADDRESS 128
#define MAX_EVENT 512
#define MAX_PATH_CHARS 1024 // UTF-8 bytes

#define PALETTE_COUNT 8

#define MIN_PERIOD_MS 10     // below this is not real over TCP (section 5.7)
#define RECONNECT_MS 5000    // fixed retry while a PLC is down
#define POLL_TIMEOUT_MS 2000 // one-shot calls only; the tick loop never blocks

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
    int writing;         // the engine has a write on its way
    int64_t retry_at_ms; // next reconnect attempt while disconnected
    int health;
    char health_text[MAX_NAME];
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

// ---------------------------------------------------------------------------
//  Shared helpers (plc.cpp).
//
//  Every fallible function in the library returns an int: zero or a count on
//  success, negative on failure, with the explanation in plc_last_error().
// ---------------------------------------------------------------------------

const char* plc_version(void);

const char* plc_last_error(void);
void plc_set_error(const char* fmt, ...);

int64_t plc_monotonic_ms(void); // scheduling: immune to the clock moving
int64_t plc_wall_ms(void);      // row timestamps: unix ms, UTC

int plc_value_changed(Value a, Value b);
int plc_value_text(Value v, char* buf, int size);
int plc_value_parse(int type, const char* text, Value* out);

// 0, or -1 if the number is too large for a tag of this type. Writing it would put another number in
// the PLC.
int plc_value_fits(const char* tag_name, int type, Value v);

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
