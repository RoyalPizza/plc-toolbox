// The simulated PLC. Section 5.5.
//
// Per-PLC state is a seeded xorshift RNG plus up to 64 { name, Value } entries
// created on first touch. Per tag per poll there is a 1-in-4 chance of change:
// bools flip, numerics take a fresh value from a hardcoded per-type range. A
// write stores into the entry, so a read-back shows what was written until the
// RNG changes it again.

#include "sim.h"

#include <stdlib.h>
#include <string.h>

#define SIM_MAX_ENTRIES 64

struct SimEntry {
    char  name[MAX_NAME];
    Value value;
};

struct SimState {
    uint32_t rng;
    int      ready;                          // set by poll_begin, cleared by poll_read
    int      count;
    SimEntry entries[SIM_MAX_ENTRIES];
};

// The browse list. Twelve tags, four of each type.
static const char *g_browse_names[] = {
    "SimBool0", "SimBool1", "SimBool2", "SimBool3",
    "SimInt0",  "SimInt1",  "SimInt2",  "SimInt3",
    "SimReal0", "SimReal1", "SimReal2", "SimReal3",
};
static const unsigned char g_browse_types[] = {
    TAG_BOOL, TAG_BOOL, TAG_BOOL, TAG_BOOL,
    TAG_INT,  TAG_INT,  TAG_INT,  TAG_INT,
    TAG_REAL, TAG_REAL, TAG_REAL, TAG_REAL,
};
#define BROWSE_COUNT ((int)(sizeof(g_browse_names) / sizeof(g_browse_names[0])))

static uint32_t sim_rand(SimState *s)
{
    uint32_t x = s->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s->rng = x;
    return x;
}

// Hardcoded per-type ranges. Nothing here is meant to look like a real process.
static Value sim_fresh_value(SimState *s, unsigned char type)
{
    Value v;
    v.type = type;
    v.good = 1;
    v.i    = 0;
    v.f    = 0.0f;

    switch (type) {
    case TAG_BOOL: v.i = (int32_t)(sim_rand(s) & 1);              break;
    case TAG_INT:  v.i = (int32_t)(sim_rand(s) % 1001);           break;  // 0 .. 1000
    case TAG_DINT: v.i = (int32_t)(sim_rand(s) % 1000001);        break;  // 0 .. 1000000
    case TAG_REAL: v.f = (float)(sim_rand(s) % 100000) / 1000.0f; break;  // 0.000 .. 99.999
    }
    return v;
}

static SimEntry *sim_entry(SimState *s, const char *name, unsigned char type)
{
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->entries[i].name, name) == 0)
            return &s->entries[i];

    if (s->count >= SIM_MAX_ENTRIES)
        return 0;

    SimEntry *e = &s->entries[s->count++];
    strncpy(e->name, name, MAX_NAME - 1);
    e->name[MAX_NAME - 1] = 0;
    e->value = sim_fresh_value(s, type);
    return e;
}

int sim_connect(Plc *plc)
{
    if (plc->state)                          // reconnect without a disconnect
        free(plc->state);

    SimState *s = (SimState *)calloc(1, sizeof(SimState));
    if (!s) {
        plc_set_error("sim: out of memory connecting to '%s'", plc->name);
        return -1;
    }

    // Seed from the device name so a given project simulates the same way every
    // run. xorshift dies on zero, hence the odd starting constant.
    s->rng = 2463534242u;
    for (const char *c = plc->name; *c; c++)
        s->rng = s->rng * 31u + (unsigned char)*c;
    if (s->rng == 0)
        s->rng = 1;

    plc->state = s;
    plc->sock  = -1;
    return 0;
}

void sim_disconnect(Plc *plc)
{
    free(plc->state);
    plc->state = 0;
}

int sim_browse(Plc *plc, char names[][MAX_NAME], unsigned char *types, int max)
{
    (void)plc;

    int count = BROWSE_COUNT < max ? BROWSE_COUNT : max;
    for (int i = 0; i < count; i++) {
        strncpy(names[i], g_browse_names[i], MAX_NAME - 1);
        names[i][MAX_NAME - 1] = 0;
        types[i] = g_browse_types[i];
    }
    return count;
}

int sim_poll_begin(Plc *plc, Tag *tags, int count)
{
    (void)tags;
    (void)count;

    SimState *s = (SimState *)plc->state;
    if (!s) {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }

    s->ready = 1;
    return 0;
}

int sim_poll_read(Plc *plc, Tag *tags, int count, Value *out)
{
    SimState *s = (SimState *)plc->state;
    if (!s) {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }
    if (!s->ready)
        return 0;
    s->ready = 0;

    for (int i = 0; i < count; i++) {
        SimEntry *e = sim_entry(s, tags[i].name, tags[i].type);
        if (!e) {
            // More than SIM_MAX_ENTRIES distinct tags on one simulated PLC.
            // Report it as bad quality rather than failing the whole poll.
            out[i].type = tags[i].type;
            out[i].good = 0;
            out[i].i    = 0;
            out[i].f    = 0.0f;
            continue;
        }

        if ((sim_rand(s) & 3) == 0) {
            if (tags[i].type == TAG_BOOL)
                e->value.i = !e->value.i;
            else
                e->value = sim_fresh_value(s, tags[i].type);
        }

        out[i] = e->value;
    }

    return 1;
}

int sim_write(Plc *plc, Tag *tag, Value value)
{
    SimState *s = (SimState *)plc->state;
    if (!s) {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }

    SimEntry *e = sim_entry(s, tag->name, tag->type);
    if (!e) {
        plc_set_error("sim: '%s' holds no more than %d tags", plc->name, SIM_MAX_ENTRIES);
        return -1;
    }

    value.type = tag->type;
    value.good = 1;
    e->value   = value;
    return 0;
}
