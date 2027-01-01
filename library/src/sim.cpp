// The simulated PLC. Section 5.5.
//
// Per-PLC state is a seeded xorshift RNG plus up to 64 { name, Value } entries
// created on first touch. Per tag per poll there is a 1-in-4 chance of change:
// bools flip, numerics take a fresh value from a hardcoded per-type range. A
// write stores into the entry, so a read-back shows what was written until the
// RNG changes it again.

#include "sim.hpp"

#include <stdlib.h>
#include <string.h>

#define SIM_MAX_ENTRIES 64

struct SimEntry
{
    char name[MAX_NAME];
    Value value;
};

struct SimState
{
    uint32_t rng;
    int ready; // set by poll_begin, cleared by poll_read
    int count;
    SimEntry entries[SIM_MAX_ENTRIES];
};

// The browse list. Twelve tags, four of each type.
static const char* BROWSE_NAMES[] = {
    "SimBool0", "SimBool1", "SimBool2", "SimBool3", "SimInt0",  "SimInt1",
    "SimInt2",  "SimInt3",  "SimReal0", "SimReal1", "SimReal2", "SimReal3",
};
static const unsigned char BROWSE_TYPES[] = {
    TAG_BOOL, TAG_BOOL, TAG_BOOL, TAG_BOOL, TAG_INT,  TAG_INT,
    TAG_INT,  TAG_INT,  TAG_REAL, TAG_REAL, TAG_REAL, TAG_REAL,
};
#define BROWSE_COUNT ((int)(sizeof(BROWSE_NAMES) / sizeof(BROWSE_NAMES[0])))

static uint32_t sim_rand(SimState* state)
{
    uint32_t x = state->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state->rng = x;
    return x;
}

// Hardcoded per-type ranges. Nothing here is meant to look like a real process.
static Value sim_fresh_value(SimState* state, unsigned char type)
{
    Value v;
    v.type = type;
    v.good = 1;
    v.i = 0;
    v.f = 0.0f;

    switch (type)
    {
        case TAG_BOOL:
            v.i = (int32_t)(sim_rand(state) & 1);
            break;
        case TAG_INT:
            v.i = (int32_t)(sim_rand(state) % 1001);
            break; // 0 .. 1000
        case TAG_DINT:
            v.i = (int32_t)(sim_rand(state) % 1000001);
            break; // 0 .. 1000000
        case TAG_REAL:
            v.f = (float)(sim_rand(state) % 100000) / 1000.0f;
            break; // 0.000 .. 99.999
    }
    return v;
}

static SimEntry* sim_entry(SimState* state, const char* name, unsigned char type)
{
    for (int i = 0; i < state->count; i++)
    {
        if (strcmp(state->entries[i].name, name) == 0)
        {
            return &state->entries[i];
        }
    }

    if (state->count >= SIM_MAX_ENTRIES)
    {
        return 0;
    }

    SimEntry* entry = &state->entries[state->count++];
    strncpy(entry->name, name, MAX_NAME - 1);
    entry->name[MAX_NAME - 1] = 0;
    entry->value = sim_fresh_value(state, type);
    return entry;
}

int sim_connect(Plc* plc)
{
    if (plc->state) // reconnect without a disconnect
    {
        free(plc->state);
    }

    SimState* state = (SimState*)calloc(1, sizeof(SimState));
    if (!state)
    {
        plc_set_error("sim: out of memory connecting to '%s'", plc->name);
        return -1;
    }

    // Seed from the device name so a given project simulates the same way every
    // run. xorshift dies on zero, hence the odd starting constant.
    state->rng = 2463534242u;
    for (const char* c = plc->name; *c; c++)
    {
        state->rng = state->rng * 31u + (unsigned char)*c;
    }
    if (state->rng == 0)
    {
        state->rng = 1;
    }

    plc->state = state;
    plc->sock = -1;
    return 0;
}

void sim_disconnect(Plc* plc)
{
    free(plc->state);
    plc->state = 0;
}

int sim_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max)
{
    (void)plc;

    int count = BROWSE_COUNT < max ? BROWSE_COUNT : max;
    for (int i = 0; i < count; i++)
    {
        strncpy(names[i], BROWSE_NAMES[i], MAX_NAME - 1);
        names[i][MAX_NAME - 1] = 0;
        types[i] = BROWSE_TYPES[i];
    }
    return count;
}

int sim_poll_begin(Plc* plc, Tag* tags, int count)
{
    (void)tags;
    (void)count;

    SimState* state = (SimState*)plc->state;
    if (!state)
    {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }

    state->ready = 1;
    return 0;
}

int sim_poll_read(Plc* plc, Tag* tags, int count, Value* out)
{
    SimState* state = (SimState*)plc->state;
    if (!state)
    {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }
    if (!state->ready)
    {
        return 0;
    }
    state->ready = 0;

    for (int i = 0; i < count; i++)
    {
        SimEntry* entry = sim_entry(state, tags[i].name, tags[i].type);
        if (!entry)
        {
            // More than SIM_MAX_ENTRIES distinct tags on one simulated PLC.
            // Report it as bad quality rather than failing the whole poll.
            out[i].type = tags[i].type;
            out[i].good = 0;
            out[i].i = 0;
            out[i].f = 0.0f;
            continue;
        }

        if ((sim_rand(state) & 3) == 0)
        {
            if (tags[i].type == TAG_BOOL)
            {
                entry->value.i = !entry->value.i;
            }
            else
            {
                entry->value = sim_fresh_value(state, tags[i].type);
            }
        }

        out[i] = entry->value;
    }

    return 1;
}

int sim_write(Plc* plc, Tag* tag, Value value)
{
    if (plc_value_fits(tag->name, tag->type, value) < 0)
    {
        return -1;
    }
    SimState* state = (SimState*)plc->state;
    if (!state)
    {
        plc_set_error("sim: '%s' is not connected", plc->name);
        return -1;
    }

    SimEntry* entry = sim_entry(state, tag->name, tag->type);
    if (!entry)
    {
        plc_set_error("sim: '%s' holds no more than %d tags", plc->name, SIM_MAX_ENTRIES);
        return -1;
    }

    value.type = tag->type;
    value.good = 1;
    entry->value = value;
    return 0;
}
