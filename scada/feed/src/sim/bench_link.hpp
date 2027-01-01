#pragma once

// What the bench (on the computer under test) and screen-sim (perhaps on another) say to each
// other. The same framing as the feed's own messages. Only these orders exist, and every number in
// them is held within bounds: screen-sim does nothing else for anybody.

#include "messages.hpp"

#include <stdint.h>

constexpr int LINK_PORT = 47111;
constexpr uint32_t LINK_MOST_SCREENS = 250;
constexpr uint32_t LINK_MOST_SECONDS = 600;
constexpr uint32_t LINK_MOST_SIZE = 4096; // bytes of a message

enum class LinkKind : uint8_t
{
    CLOCK_ASK = 100,  // screen-sim: i64 its time
    CLOCK_TELL = 101, // bench: i64 that time back, i64 its own
    RUN = 102,        // bench: LinkRun
    RESULT = 103,     // screen-sim: LinkResult
    GOODBYE = 104,    // bench: that was all
};

// Be so many screens, to the bench's own address and no other.
struct LinkRun
{
    uint32_t port = 0;
    uint32_t screens = 0; // slow and frozen ones besides
    uint32_t slow = 0;    // take an update in two and a half seconds
    uint32_t frozen = 0;  // take nothing after the second update
    uint32_t seconds = 0; // measured, after every good screen is right
    uint32_t network = 0; // all of them together take at most so many MB a second; 0 for no limit
};

// Of the good screens, unless it says otherwise.
struct LinkResult
{
    int64_t settled_us = 0; // until every one had its list and an update
    int64_t updates = 0;
    int64_t wrong = 0; // updates that were older than the one before, or by another list, and
                       // values that went back in time
    int64_t lost = 0;  // connections, or more than 3 s without an update
    int64_t bytes = 0;
    int64_t samples = 0; // delays: from a value's change to a screen having it, every one
    int64_t delay_usual_us = 0;
    int64_t delay_most_us = 0; // 99 of 100 are quicker
    int64_t delay_worst_us = 0;
    int64_t fresh_usual_us = 0; // only of the newest value in each update: how old an update is
    int64_t fresh_most_us = 0;
    int64_t gap_us = 0;      // the longest that any screen was without an update
    int64_t off_from_us = 0; // UTC, by the service's clock: the first update in which nothing is
    int64_t off_to_us = 0;   // good, and the first good one after that
    int64_t clock_doubt_us = 0; // how wrong the delay may be by the two computers' clocks
    int64_t slow_updates = 0;
    int64_t frozen_lost = 0;
    int64_t processor_us = 0; // of screen-sim
    int64_t longest_us = 0;   // its longest pass
};

// UTC in microseconds, as exact as Windows has it.
int64_t link_now_us();

void link_begin(MessageBytes& out, LinkKind kind);
void link_put_run(MessageBytes& out, const LinkRun& run);
void link_put_result(MessageBytes& out, const LinkResult& result);
bool link_take_run(MessageReader& reader, LinkRun& run); // false if it is out of bounds
bool link_take_result(MessageReader& reader, LinkResult& result);

struct LinkPipe
{
    int sock = -1;
    MessageBytes received;
};

// The next whole message, its kind and a reader of the rest. 1, 0 for none yet, -1 when it is
// over.
int link_receive(LinkPipe& pipe, MessageBytes& message);
