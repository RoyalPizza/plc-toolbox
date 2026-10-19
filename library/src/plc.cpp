// Shared helpers: version, the error buffer, the two clocks, value compare and
// value-to-text, and the protocol table itself.

#include "plc.h"
#include "protocol.h"
#include "abcip.h"
#include "sim.h"
#include "sqlite3.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define PLC_VERSION "0.1.0"

// ---------------------------------------------------------------------------
//  The protocol table. Allen-Bradley and Siemens are name-only for now; every
//  slot is null, so anything that reaches for them reports the gap plainly.
// ---------------------------------------------------------------------------

Protocol g_protocols[PROTO_COUNT] = {
    // name          connect        disconnect        browse        tag_check
    //               poll_begin        poll_read        write        idle
    {  "sim",        sim_connect,   sim_disconnect,   sim_browse,   0,
                     sim_poll_begin,   sim_poll_read,   sim_write,   0 },
    {  "abcip",      abcip_connect, abcip_disconnect, abcip_browse, 0,
                     abcip_poll_begin, abcip_poll_read, abcip_write, abcip_idle },
    {  "s7",         0, 0, 0, 0, 0, 0, 0, 0 },
};

// ---------------------------------------------------------------------------
//  Error reporting. One static buffer, safe because the library is single
//  threaded. See docs/library-design.md section 5.2.
// ---------------------------------------------------------------------------

static char g_error[512] = "no error";

const char *plc_last_error(void)
{
    return g_error;
}

void plc_set_error(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(g_error, sizeof(g_error), fmt, args);
    va_end(args);
}

// ---------------------------------------------------------------------------
//  Two clocks. Scheduling uses the monotonic one so a system clock correction
//  cannot stall or stampede the loop; rows are stamped with the wall clock so a
//  trend lines up with what a human saw. Section 5.7.
// ---------------------------------------------------------------------------

int64_t plc_monotonic_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;

    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart * 1000) / freq.QuadPart);
}

int64_t plc_wall_ms(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);

    // FILETIME is 100 ns ticks since 1601-01-01. Shift it to unix milliseconds.
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (int64_t)(ticks / 10000) - 11644473600000LL;
}

// ---------------------------------------------------------------------------
//  Values.
// ---------------------------------------------------------------------------

// Exact compare, no deadband. Quality participates, so a PLC dropping writes
// one good = 0 row per tag on the transition rather than one per poll for as
// long as it is down. Section 5.10.
int plc_value_changed(Value a, Value b)
{
    return (a.i != b.i) || (a.f != b.f) || (a.good != b.good);
}

int plc_value_text(Value v, char *buf, int size)
{
    if (size <= 0)
        return -1;

    if (!v.good)
        return snprintf(buf, (size_t)size, "%s", "bad");

    switch (v.type) {
    case TAG_BOOL: return snprintf(buf, (size_t)size, "%s", v.i ? "true" : "false");
    case TAG_INT:
    case TAG_DINT: return snprintf(buf, (size_t)size, "%d", v.i);
    case TAG_REAL: return snprintf(buf, (size_t)size, "%g", (double)v.f);
    }

    return snprintf(buf, (size_t)size, "%s", "?");
}

// Case-insensitive compare. Somebody typing REAL on a command line means real,
// and there is no reason to make them find out the hard way.
static int same_word(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

// Text to Value. The type is declared by the tag, never guessed from the text,
// so "0" into a REAL tag is 0.0 and not an integer.
int plc_value_parse(int type, const char *text, Value *out)
{
    char *end = 0;

    out->type = (unsigned char)type;
    out->good = 1;
    out->i    = 0;
    out->f    = 0.0f;

    if (!text || !*text) {
        plc_set_error("no value given");
        return -1;
    }

    switch (type) {
    case TAG_BOOL:
        if (same_word(text, "true")  || same_word(text, "on")  || same_word(text, "1"))
            out->i = 1;
        else if (same_word(text, "false") || same_word(text, "off") || same_word(text, "0"))
            out->i = 0;
        else {
            plc_set_error("'%s' is not a bool; use true or false", text);
            return -1;
        }
        return 0;

    case TAG_INT:
    case TAG_DINT: {
        long v = strtol(text, &end, 10);
        if (end == text || *end) {
            plc_set_error("'%s' is not a whole number", text);
            return -1;
        }
        if (type == TAG_INT && (v < -32768 || v > 32767)) {
            plc_set_error("%ld does not fit in an int; use a dint", v);
            return -1;
        }
        out->i = (int32_t)v;
        return 0;
    }

    case TAG_REAL: {
        double v = strtod(text, &end);
        if (end == text || *end) {
            plc_set_error("'%s' is not a number", text);
            return -1;
        }
        out->f = (float)v;
        return 0;
    }
    }

    plc_set_error("tag type %d is not one this build knows", type);
    return -1;
}

const char *plc_type_name(int type)
{
    switch (type) {
    case TAG_BOOL: return "bool";
    case TAG_INT:  return "int";
    case TAG_DINT: return "dint";
    case TAG_REAL: return "real";
    }
    return "?";
}

int plc_type_from_name(const char *name)
{
    for (int i = 0; i < TAG_TYPE_COUNT; i++)
        if (same_word(name, plc_type_name(i)))
            return i;
    return -1;
}

const char *plc_protocol_name(int protocol)
{
    if (protocol < 0 || protocol >= PROTO_COUNT)
        return "?";
    return g_protocols[protocol].name;
}

int plc_protocol_from_name(const char *name)
{
    for (int i = 0; i < PROTO_COUNT; i++)
        if (same_word(name, g_protocols[i].name))
            return i;
    return -1;
}

const char *plc_health_name(int health)
{
    switch (health) {
    case HEALTH_GOOD: return "good";
    case HEALTH_BAD:  return "bad";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------

const char *plc_version(void)
{
    return PLC_VERSION;
}

const char *plc_sqlite_version(void)
{
    return sqlite3_libversion();
}

// ---------------------------------------------------------------------------
//  Chart series palette. Eight colors that stay apart from each other on a
//  white plot, assigned in order as tags are added to a chart.
// ---------------------------------------------------------------------------

static const unsigned int g_palette[PALETTE_COUNT] = {
    0x4E79A7, 0xF28E2B, 0xE15759, 0x76B7B2,
    0x59A14F, 0xEDC948, 0xB07AA1, 0xFF9DA7,
};

unsigned int plc_palette_color(int index)
{
    if (index < 0)
        index = 0;
    return g_palette[index % PALETTE_COUNT];
}
