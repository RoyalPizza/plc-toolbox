#pragma once

// The running logger: one loop over every PLC. Each pass takes what the PLCs answered, decides
// what is worth keeping, and a few times a second writes it all in one transaction.

#include "store.hpp"

#include <stdint.h>

#include <string>
#include <unordered_map>
#include <vector>

// A PLC while it runs.
struct LoggerPlc
{
    Bulk* bulk = nullptr; // null when it has no tags
    // By folded name: a PLC takes no notice of case.
    std::unordered_map<std::string, int> points_by_name;
    std::unordered_map<std::string, int> deadbands; // index in the configuration
    std::unordered_map<std::string, int> by_hand;   // history set on or off
    std::unordered_map<std::string, int> days;      // how long set
    std::vector<int> tag_of_request;
    std::unordered_map<std::string, int> requests_by_name; // folded
    std::vector<int> point_of_leaf; // -1 for one that another tag logs already
    bool state_known = false;
    bool up = false;
    BulkMode mode = BulkMode::UNKNOWN;
    std::string error;
    bool behind = false;  // told that it can't keep up
    bool checked = false; // its alarms and deadbands, against what there is
};

// A point with rows in the recent table, in the order its oldest one was written.
struct LoggerRecent
{
    int point = 0;
    int64_t first_id = 0;
    int64_t since_ms = 0; // monotonic
};

// Since the last status line.
struct LoggerCounts
{
    int64_t changes = 0;
    int64_t logged = 0;
    int64_t reads = 0;
    int longest_pass_ms = 0;
    int longest_write_ms = 0;
    int longest_purge_ms = 0;
};

struct Logger
{
    Store store;
    Config config;
    std::vector<LoggerPlc> plcs;
    std::vector<Point> points;
    std::vector<Alarm> alarms; // the configuration's, running
    std::unordered_map<int64_t, int> alarms_by_id;
    std::vector<Row> pending; // not in the file yet, from pending_at on
    size_t pending_at = 0;
    std::vector<int> dirty;           // points whose row in tag_values_live is to be written
    std::vector<LoggerRecent> recent; // from recent_at on
    size_t recent_at = 0;
    int64_t forgotten_to = 0; // recent rows before this are gone
    int64_t next_point_id = 1;

    int64_t last_look_ms = 0; // when the loop was last seen to run; monotonic
    int64_t last_look_wall_ms = 0;
    int64_t next_write_ms = 0; // monotonic
    int64_t next_alive_ms = 0; // when to say so at the latest that the logger runs
    int64_t next_busy_ms = 0;
    bool write_failed = false; // said so already

    // Deleting what is older than is kept: every few hours, once through all the points.
    int64_t next_purge_ms = 0; // monotonic
    int64_t purge_now_ms = 0;  // wall clock; 0 when no round is under way
    size_t purge_at = 0;       // the next point
    int64_t purged = 0;        // rows, in this round
    LoggerCounts counts;

    // How things are now, tag_values_live: written with everything else, or only when told. And
    // nothing at all in the middle of a round of reading. See serve.hpp.
    bool live_when_told = false;
    bool live_now = false;
    bool hold_writes = false;
    int list_changes = 0; // goes up when a point comes, or changes its name, type or tag

    // Alarms in this second: the first few are told of one by one, the rest as a number.
    int64_t told_since_ms = 0;
    int alarms_told = 0;
    int more_began = 0;
    int more_ended = 0;
    int errors_told = 0;
    int more_errors = 0;

    // Changed by the tests only.
    int move_after_ms = 600000;   // from the recent table to where values stay, a point's together
    size_t max_pending = 1000000; // rows held while the file can't be written
};

// Opens the file, loads everything, marks the time nobody logged, and starts connecting.
bool logger_start(Logger& logger, const char* path);

// One pass. Does not wait.
void logger_tick(Logger& logger);

// Sleeps until a PLC answers or something is due.
void logger_wait(Logger& logger);

// Writes what is left and closes everything. False if some of it could not be written.
bool logger_stop(Logger& logger);

int logger_plcs_up(const Logger& logger);
int logger_points_watched(const Logger& logger);
size_t logger_waiting_rows(const Logger& logger);
