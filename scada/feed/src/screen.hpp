#pragma once

// A screen's side of the feed: connects, takes the list and the updates, and checks them. It draws
// nothing. Never waits, and connects again by itself. docs/scada-service-design.md.

#include "feed.hpp"
#include "messages.hpp"

#include <stdint.h>

#include <string>
#include <vector>

constexpr int SCREEN_LOST_MS = 3000; // without an update: nothing may be shown as if it were live

struct ScreenValue
{
    int64_t bits = 0; // BOOL and INTEGER: the number. REAL: screen_real
    uint8_t status = 0;
};

enum class ScreenStep
{
    AWAY,
    CONNECTING,
    LISTENING,
};

enum class ScreenEventKind
{
    CONNECTED,
    LIST,
    UPDATE,
    LOST, // ScreenData.error says why
};

struct ScreenData
{
    std::string address;
    int port = 0;
    ScreenStep step = ScreenStep::AWAY;
    std::string error; // why it is away
    int sock = -1;

    bool live = false; // what is below was heard of within SCREEN_LOST_MS
    FeedList list;
    std::vector<ScreenValue> values;
    std::vector<std::string>
        texts; // of the TEXT tags, by the tag's number; empty if there are none
    std::vector<FeedPlcState> plcs;
    std::vector<FeedActive> active;
    int64_t time_ms = 0; // of the last update, by the service's clock
    int updates = 0;     // used, since the start
    int unused = 0;      // thrown away: by another list, or with another count

    // Private to screen.cpp.
    uint64_t run = 0;
    uint32_t list_number = 0;
    bool has_list = false;
    int64_t since_ms = 0;
    int64_t retry_ms = 0;
    int64_t heard_ms = 0; // the last update
    int64_t byte_ms = 0;  // the last anything
    MessageBytes received;
    size_t received_size = 0;
    bool list_waits = false; // in received, for the next tick
};

// Starts at the next tick.
void screen_init(ScreenData& screen, const std::string& address, int port);
void screen_close(ScreenData& screen);

// One pass: takes at most most_bytes, and appends what happened to events. Returns the bytes
// taken. After an UPDATE the list and the values are still those that it goes by: a list behind it
// is left for the next tick.
int screen_tick(ScreenData& screen, int most_bytes, std::vector<ScreenEventKind>& events);

double screen_real(const ScreenValue& value);
