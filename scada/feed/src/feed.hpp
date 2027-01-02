#pragma once

// The feed: every live value and every active alarm, once a second, to every screen that connects.
// The same bytes for all of them, packed once. Design: docs/scada-service-design.md.
//
// It knows nothing of where the values come from. A program uses it like this:
//
//     Feed* feed = feed_create();
//     feed_listen(feed, "127.0.0.1", FEED_PORT, error);
//     feed_set_list(feed, list);              // and again whenever the list changes
//     each pass of the program's loop:
//         if (a round of reading is done) feed_update(feed, round);
//         bool more = feed_tick(feed);        // never waits
//         watches.clear(); feed_watch(feed, watches);
//         net_watch(watches, more ? 0 : until the program has something to do itself);

#include <stdint.h>

#include <string>
#include <vector>

struct NetWatch;

constexpr int FEED_PORT = 47110;
constexpr int FEED_MOST_SCREENS = 200;

enum class FeedType : uint8_t
{
    BOOL,
    INTEGER,
    REAL,
    TEXT,
};

struct FeedTag
{
    int plc = 0;
    FeedType type = FeedType::INTEGER;
    std::string name;
};

struct FeedAlarm
{
    int plc = 0;
    int severity = 0;        // in FeedList.severities
    std::string name;        // the tag it is on
    std::string title;       // short, for a list of alarms
    std::string description; // more, or nothing
};

struct FeedSeverity
{
    std::string name;
    uint32_t color = 0; // 0xRRGGBB
};

// What goes to a screen once. Updates go by the order of it.
struct FeedList
{
    std::vector<std::string> plcs;
    std::vector<FeedTag> tags;
    std::vector<FeedSeverity> severities;
    std::vector<FeedAlarm> alarms;
};

// One value of a round. Only the member of the tag's type is looked at.
struct FeedValue
{
    uint8_t status = 0;    // 0 bad, 1 good; the rest is the program's to give a meaning
    int64_t integer = 0;   // BOOL (0/1) and INTEGER
    double real = 0.0;     // REAL
    const char* text = ""; // TEXT: UTF-8, text_size bytes
    uint32_t text_size = 0;
};

struct FeedPlcState
{
    uint8_t state = 0; // 0 down, 1 connecting, 2 looking up, 3 reading, as in BulkState
    uint8_t mode = 0;  // 0 unknown, 1 run, 2 program, 3 faulted, as in BulkMode
    std::string error; // why it is down
};

struct FeedActive
{
    uint32_t alarm = 0;   // in FeedList.alarms
    int64_t began_ms = 0; // UTC
};

// Everything there is at one moment. The arrays are the caller's, and only needed during the call.
struct FeedRound
{
    int64_t time_ms = 0;                // UTC
    const FeedPlcState* plcs = nullptr; // one for each of FeedList.plcs
    size_t plc_count = 0;
    const FeedValue* values = nullptr; // one for each of FeedList.tags
    size_t value_count = 0;
    const FeedActive* active = nullptr;
    size_t active_count = 0;
};

struct FeedStatus
{
    int screens = 0;     // that have said hello
    int64_t updates = 0; // rounds packed
    int64_t sent = 0;    // updates sent whole, over all screens
    int64_t skipped =
        0; // rounds that a screen never got, because it was still taking an older one
    int64_t dropped = 0;  // screens that took nothing for too long, or sent what no screen would
    int64_t bytes = 0;    // sent, lists included
    int update_bytes = 0; // the size of the last one
    int list_bytes = 0;
    std::string last_drop; // why the last one was dropped
};

struct Feed;

Feed* feed_create();
void feed_destroy(Feed* feed); // closes every connection

// Starts taking screens. False with the reason, such as a port that is in use. The address is one
// of this computer's; "0.0.0.0" is all of them.
bool feed_listen(Feed* feed, const char* address, int port, std::string& error);

// Closes the port and every screen. The list stays.
void feed_stop(Feed* feed);

// What the updates from now on go by. Every screen gets it before the next update.
void feed_set_list(Feed* feed, const FeedList& list);

// Packs a round and starts sending it. False if it does not fit the list: nothing is sent then.
bool feed_update(Feed* feed, const FeedRound& round);

// Takes new screens and sends what they take. Never waits. True when it left something to do for
// the next pass, because this one had gone on long enough.
bool feed_tick(Feed* feed);

// Adds its sockets, so that the program can sleep until one of them needs feed_tick.
void feed_watch(const Feed* feed, std::vector<NetWatch>& watches);

const FeedStatus& feed_status(const Feed* feed);
