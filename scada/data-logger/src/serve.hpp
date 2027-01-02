#pragma once

// The logger's side of its screens: the port, docs/scada-service-design.md, and the beat of it
// all. A round of reading is done: the screens get it, and then the file. Once a second, and at
// the same moment how things are now is saved, as often as the file says.

#include "feed.hpp"
#include "logger.hpp"
#include "net.hpp"

#include <stdint.h>

#include <string>
#include <vector>

struct Serve
{
    ServeSettings settings;
    bool used = false;    // otherwise the logger runs by its own timers
    Feed* feed = nullptr; // null without a port
    bool open = false;    // the port is
    int64_t next_open_ms = 0;

    int64_t beat = -1; // the last second that was sent
    int64_t next_live_ms = 0;
    bool saving = false; // how things are now is on its way to the file
    int64_t rounds = 0;
    bool more = false; // the feed has something left to do

    int list_changes = -1;
    std::vector<int> points; // those in the feed's list, by their order there
    std::vector<FeedValue> values;
    std::vector<FeedPlcState> plcs;
    std::vector<FeedActive> active;
    std::vector<NetWatch> watches;

    int longest_pack_us = 0; // to gather and pack a round
    int longest_pass_us = 0; // of the whole loop
    int64_t pass_from_us = 0;
    int64_t settled_beat = 0; // the longest ones are noted from here on, when the start is over
};

// By the file's settings. False with the reason in error when the port can't be opened. It is tried
// again while the logger runs: the network may come up later than the logger.
bool serve_start(Serve& serve, Logger& logger, std::string& error);

// Before and after logger_tick.
void serve_before(Serve& serve, Logger& logger);
void serve_after(Serve& serve, Logger& logger);

// Sleeps until a PLC, a screen or a clock wants something. Instead of logger_wait.
void serve_wait(Serve& serve, Logger& logger);

// The last round for the file, and no more for the screens. Before logger_stop.
void serve_stop(Serve& serve, Logger& logger);
