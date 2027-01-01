#pragma once

// Live tags, for an app with a screen: a short list of tags on one PLC, what changed since the
// last look, and writes that report back. No project file, no history, no threads, and nothing
// here waits for the network. See docs/library-design.md section 14.
//
//     live_init(&live, "Press", PROTO_ABCIP, "192.168.1.10", 100);
//     int start = live_add_tag(&live, "Press.Start", TAG_BOOL);
//     each pass of the app's loop:
//         live_tick(&live);
//         for (int i = 0; i < live.event_count; i++) ... live.events[i] ...
//     live_close(&live);

#include "plc.hpp"

#define LIVE_MAX_TAGS 256
#define LIVE_MAX_WRITES 32

// The worst tick: every tag changes, then the connection drops and every tag goes bad, every write
// fails, and the PLC is lost.
#define LIVE_MAX_EVENTS (2 * LIVE_MAX_TAGS + LIVE_MAX_WRITES + 4)

enum
{
    LIVE_CONNECTED,
    LIVE_CONNECT_FAILED, // text says why. Said once, not on every retry
    LIVE_LOST,           // text says why. Every tag then changes to a bad value
    LIVE_CHANGED,        // tag_index; the value is in tags[tag_index].last
    LIVE_WRITTEN,        // tag_index, value: the PLC took it
    LIVE_WRITE_FAILED    // tag_index, value, and text says why
};

struct LiveEvent
{
    int type;
    int tag_index; // -1 when it is about the PLC
    Value value;
    char text[MAX_EVENT];
};

struct LiveWrite
{
    int tag_index;
    Value value;
};

enum
{
    LIVE_IDLE,
    LIVE_POLLING,
    LIVE_WRITING // write_queue[0]
};

// About 450 KB, so static or on the heap rather than on the stack.
struct Live
{
    Plc plc;
    int period_ms;
    int tag_count;
    Tag tags[LIVE_MAX_TAGS]; // last is good = 0 until the first poll, and while disconnected
    int polls;               // finished since the connection was made

    int event_count; // what the last live_tick found; gone at the next one
    LiveEvent events[LIVE_MAX_EVENTS];

    // Private to live.cpp.
    int request; // the one request in flight
    int64_t next_poll_ms;
    int write_count;
    LiveWrite write_queue[LIVE_MAX_WRITES];
    Value scratch[LIVE_MAX_TAGS];
};

// Forgets everything. Connecting starts at the first tick.
void live_init(Live* live, const char* name, int protocol, const char* address, int period_ms);

// Before the first tick. Returns the tag's index, or -1.
int live_add_tag(Live* live, const char* name, int type);

// One pass: connects or reconnects, sends what is due, takes what has arrived, and returns. Call
// it every 10 ms or so, and again at once if it is going to be a while.
void live_tick(Live* live);

// Queues a write and returns. LIVE_WRITTEN or LIVE_WRITE_FAILED follows. -1 when there is no
// connection: a button pressed while the PLC was away must not act when it comes back.
int live_write(Live* live, int tag_index, Value value);
int live_write_bool(Live* live, int tag_index, bool on);

// Writes not finished yet.
int live_writes_pending(const Live* live);

// Disconnects, which can take up to half a second. Queued writes are dropped and every
// value is bad. Safe to call twice.
void live_close(Live* live);
