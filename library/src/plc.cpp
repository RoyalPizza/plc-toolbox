// Shared helpers: version, the error buffer, the two clocks, value compare and
// value-to-text, and the protocol table itself.

#include "plc.hpp"
#include "version.hpp"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const char* PROTOCOL_NAMES[PROTO_COUNT] = { "sim", "abcip", "s7" };

// ---------------------------------------------------------------------------
//  Error reporting. One static buffer, safe because the library is single
//  threaded. See docs/library-design.md section 5.2.
// ---------------------------------------------------------------------------

static char last_error[MAX_NAME + 512] = "no error";

const char* plc_last_error(void)
{
    return last_error;
}

void plc_set_error(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(last_error, sizeof(last_error), fmt, args);
    va_end(args);
}

// ---------------------------------------------------------------------------
//  Two clocks. Scheduling uses the monotonic one so a system clock correction
//  cannot stall or stampede the loop; rows are stamped with the wall clock so a
//  trend lines up with what a human saw. Section 5.7.
// ---------------------------------------------------------------------------

static LARGE_INTEGER clock_frequency; // zero until first asked

int64_t plc_monotonic_ms(void)
{
    LARGE_INTEGER now;

    if (clock_frequency.QuadPart == 0)
    {
        QueryPerformanceFrequency(&clock_frequency);
    }
    QueryPerformanceCounter(&now);
    return (int64_t)((now.QuadPart * 1000) / clock_frequency.QuadPart);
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
    bool same_f = a.f == b.f || (isnan(a.f) && isnan(b.f)); // a NaN is not equal to itself
    return (a.i != b.i) || !same_f || (a.good != b.good);
}

int plc_value_text(Value v, char* buf, int size)
{
    if (size <= 0)
    {
        return -1;
    }

    if (!v.good)
    {
        return snprintf(buf, (size_t)size, "%s", "bad");
    }

    switch (v.type)
    {
        case TAG_BOOL:
            return snprintf(buf, (size_t)size, "%s", v.i ? "true" : "false");
        case TAG_INT:
        case TAG_DINT:
            return snprintf(buf, (size_t)size, "%d", v.i);
        case TAG_REAL:
            return snprintf(buf, (size_t)size, "%g", (double)v.f);
    }

    return snprintf(buf, (size_t)size, "%s", "?");
}

// Case-insensitive compare. Somebody typing REAL on a command line means real,
// and there is no reason to make them find out the hard way.
static int same_word(const char* a, const char* b)
{
    while (*a && *b)
    {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
        {
            return 0;
        }
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

// Text to Value. The type is declared by the tag, never guessed from the text,
// so "0" into a REAL tag is 0.0 and not an integer.
int plc_value_parse(int type, const char* text, Value* out)
{
    char* end = 0;

    out->type = (unsigned char)type;
    out->good = 1;
    out->i = 0;
    out->f = 0.0f;

    if (!text || !*text)
    {
        plc_set_error("no value given");
        return -1;
    }

    switch (type)
    {
        case TAG_BOOL:
            if (same_word(text, "true") || same_word(text, "on") || same_word(text, "1"))
            {
                out->i = 1;
            }
            else if (same_word(text, "false") || same_word(text, "off") || same_word(text, "0"))
            {
                out->i = 0;
            }
            else
            {
                plc_set_error("'%s' is not a bool; use true or false", text);
                return -1;
            }
            return 0;

        case TAG_INT:
        case TAG_DINT:
        {
            errno = 0;
            long v = strtol(text, &end, 10);
            if (end == text || *end)
            {
                plc_set_error("'%s' is not a whole number", text);
                return -1;
            }
            if (errno == ERANGE)
            {
                // strtol hands back the nearest limit, which nobody typed.
                plc_set_error("'%s' does not fit in a dint", text);
                return -1;
            }
            if (type == TAG_INT && (v < -32768 || v > 32767))
            {
                plc_set_error("%ld does not fit in an int; use a dint", v);
                return -1;
            }
            out->i = (int32_t)v;
            return 0;
        }

        case TAG_REAL:
        {
            double v = strtod(text, &end);
            if (end == text || *end)
            {
                plc_set_error("'%s' is not a number", text);
                return -1;
            }
            if (!isfinite((float)v))
            {
                plc_set_error("'%s' does not fit in a real", text);
                return -1;
            }
            out->f = (float)v;
            return 0;
        }
    }

    plc_set_error("tag type %d is not one this build knows", type);
    return -1;
}

int plc_value_fits(const char* tag_name, int type, Value v)
{
    if (type == TAG_INT && (v.i < INT16_MIN || v.i > INT16_MAX))
    {
        plc_set_error("'%s' not written: %d does not fit in an int", tag_name, v.i);
        return -1;
    }
    return 0;
}

const char* plc_type_name(int type)
{
    switch (type)
    {
        case TAG_BOOL:
            return "bool";
        case TAG_INT:
            return "int";
        case TAG_DINT:
            return "dint";
        case TAG_REAL:
            return "real";
    }
    return "?";
}

int plc_type_from_name(const char* name)
{
    for (int i = 0; i < TAG_TYPE_COUNT; i++)
    {
        if (same_word(name, plc_type_name(i)))
        {
            return i;
        }
    }
    return -1;
}

const char* plc_protocol_name(int protocol)
{
    if (protocol < 0 || protocol >= PROTO_COUNT)
    {
        return "?";
    }
    return PROTOCOL_NAMES[protocol];
}

const char* plc_protocol_label(int protocol)
{
    switch (protocol)
    {
        case PROTO_SIM:
            return "Simulated PLC";
        case PROTO_ABCIP:
            return "Allen-Bradley";
        case PROTO_S7:
            return "Siemens S7";
    }
    return "?";
}

int plc_protocol_from_name(const char* name)
{
    for (int i = 0; i < PROTO_COUNT; i++)
    {
        if (same_word(name, PROTOCOL_NAMES[i]))
        {
            return i;
        }
    }
    return -1;
}

const char* plc_health_name(int health)
{
    switch (health)
    {
        case HEALTH_GOOD:
            return "good";
        case HEALTH_BAD:
            return "bad";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------

const char* plc_version(void)
{
    return VERSION_TEXT;
}

// ---------------------------------------------------------------------------
//  Chart series palette. Eight colors that stay apart from each other on a
//  white plot, assigned in order as tags are added to a chart.
// ---------------------------------------------------------------------------

static const unsigned int PALETTE[PALETTE_COUNT] = {
    0x4E79A7, 0xF28E2B, 0xE15759, 0x76B7B2, 0x59A14F, 0xEDC948, 0xB07AA1, 0xFF9DA7,
};

unsigned int plc_palette_color(int index)
{
    if (index < 0)
    {
        index = 0;
    }
    return PALETTE[index % PALETTE_COUNT];
}
