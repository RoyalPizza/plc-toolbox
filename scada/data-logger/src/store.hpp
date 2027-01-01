#pragma once

// The logger's SQLite file: what to log, and what was logged. Schema in docs/datalogger-design.md
// D11. Every function that can fail returns false with the reason in store_error().

#include "decide.hpp"

#include <stdint.h>

#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

struct ConfigPlc
{
    int64_t id = 0;
    std::string name;
    std::string address;
};

struct ConfigGroup
{
    int64_t id = 0;
    int plc = 0; // index
    std::string name;
    int period_ms = 0;
};

struct ConfigTag
{
    int64_t id = 0;
    int group = 0; // index
    std::string name;
    std::string error; // why it could not be read, as of the last look
};

struct ConfigDeadband
{
    int plc = 0;
    std::string name; // and everything under it
    double amount = 0.0;
    std::string problem; // why it does nothing, or empty
};

// Everything that is set up. In the order it was added.
struct Config
{
    std::vector<ConfigPlc> plcs;
    std::vector<ConfigGroup> groups;
    std::vector<ConfigTag> tags;
    std::vector<ConfigDeadband> deadbands;
    std::vector<Alarm> alarms;
    int keep_days = 0; // 0 for ever
};

// One thing that is logged: a plain tag, or a member of a UDT. Known by its PLC and name, so that
// its history goes on whatever happens to the PLC's program.
struct Point
{
    int64_t id = 0;
    int plc = 0;
    std::string name;
    BulkValue last; // the last one logged; its type is the point's
    int64_t last_ms = 0;
    bool have_last = false;

    // running
    double deadband = 0.0;
    int first_alarm = -1;
    bool watched = false;
    BulkType type_now = BulkType::INTEGER; // as the PLC has it, when watched
    std::vector<int64_t> recent_ids;       // its rows in the recent table, oldest first
};

enum class RowKind
{
    POINT,         // id, plc_id, name, value.type
    POINT_CHANGED, // the same: its spelling or its type
    VALUE,
    ALARM_BEGAN,      // id, time_ms, value
    ALARM_ENDED,      // id, time_ms of its beginning, end_ms, flag: the end was seen
    PLC_STATE,        // id, time_ms, flag: up, number: BulkMode, text: error
    TAG_ERROR,        // id, text
    ALARM_PROBLEM,    // id, text
    DEADBAND_PROBLEM, // plc_id, name, text
};

// Something to write.
struct Row
{
    RowKind kind = RowKind::VALUE;
    int64_t id = 0;
    int64_t time_ms = 0;
    int64_t end_ms = 0;
    int64_t plc_id = 0;
    int point = -1; // VALUE: index in the logger's points
    bool flag = false;
    int number = 0;
    BulkValue value;
    std::string name; // POINT and DEADBAND_PROBLEM
    std::string text;
};

// Values that were logged to the recent table and are to be moved to where they stay.
struct StoreMove
{
    int64_t point_id = 0;
    std::vector<int64_t> recent_ids;
};

enum class StoreUse
{
    READ,      // look only; a logger may be running
    CONFIGURE, // refused while a logger runs
    RUN,
};

struct Store
{
    sqlite3* db = nullptr;
    void* lock = nullptr; // held by whoever changes the file's configuration or logs to it
    int64_t run_id = 0;   // 0 until the first write
    int64_t started_ms = 0;
    int64_t next_recent_id = 1;
    std::vector<sqlite3_stmt*> statements; // by RowKind
    sqlite3_stmt* alive = nullptr;
    sqlite3_stmt* move = nullptr;
    sqlite3_stmt* forget = nullptr;
    sqlite3_stmt* purge_newest = nullptr;
    sqlite3_stmt* purge_cut = nullptr;
    sqlite3_stmt* purge = nullptr;
};

struct OpenAlarm
{
    int64_t alarm_id = 0;
    int64_t began_ms = 0;
};

const char* store_error();

bool store_create(const char* path); // refuses a file that exists
bool store_open(Store& store, const char* path, StoreUse use);
void store_close(Store& store);

bool store_load_config(Store& store, Config& config);
bool store_load_points(Store& store, const Config& config, std::vector<Point>& points);
bool store_load_open_alarms(Store& store, std::vector<OpenAlarm>& alarms);
bool store_last_alive(Store& store, int64_t& alive_ms); // 0 if it never ran

// Gets ready to write. The run is recorded by the first write, together with the gap before it: a
// run that ends before that has never been.
bool store_begin_run(Store& store, int64_t now_ms);

// In one transaction, or not at all: writes count rows from the first, moves rows out of the
// recent table and forgets those there before keep_from, and renews alive_ms. The n-th VALUE row
// gets number next_recent_id + n in the recent table.
bool store_write(Store& store, const Row* rows, size_t count, const std::vector<StoreMove>& moves,
                 int64_t keep_from, int64_t alive_ms);
bool store_write_busy(Store& store, int64_t plc_id, int busy_percent);

// Deleting what is older than a time. Of every point, and of every PLC's states, the newest row
// before it stays: it says what held at that time. Alarms still on stay as well.
// In one transaction, until about max_rows are gone: done says how many of the points are
// finished.
bool store_purge_values(Store& store, const std::vector<int64_t>& point_ids, int64_t before_ms,
                        int max_rows, size_t& done, int64_t& deleted);
bool store_purge_events(Store& store, const Config& config, int64_t before_ms, int max_rows,
                        int64_t& deleted);

// How much of it there is.
struct StoreOld
{
    int64_t values = 0;
    int64_t all_values = 0;
    int64_t alarms = 0;
    int64_t states = 0;
};
bool store_count_old(Store& store, int64_t before_ms, StoreOld& old);
bool store_set_keep(Store& store, int days);

// Configuration.
bool store_add_plc(Store& store, const std::string& name, const std::string& address);
bool store_add_group(Store& store, const Config& config, int plc, const std::string& name,
                     int period_ms);
// Adds them all or none. skipped counts those the PLC has already.
bool store_add_tags(Store& store, const Config& config, int group,
                    const std::vector<std::string>& names, int& skipped);
bool store_set_deadband(Store& store, int64_t plc_id, const std::string& name, double amount);
bool store_add_alarm(Store& store, int64_t plc_id, const Alarm& alarm, int64_t& id);
bool store_remove_plc(Store& store, int64_t plc_id); // and everything logged from it
bool store_remove_group(Store& store, int64_t group_id);
bool store_remove_tag(Store& store, int64_t tag_id);
bool store_remove_alarm(Store& store, int64_t alarm_id, int64_t now_ms);
// Ends the alarms that are on for something that no tag asks for any more.
bool store_end_unwatched_alarms(Store& store, int64_t now_ms);

// Looking back. Newest last.
struct HistoryRow
{
    int64_t time_ms = 0;
    BulkValue value;
};
struct AlarmRow
{
    std::string plc;
    Alarm alarm; // began_ms, and on if it has not ended
    BulkValue value;
    int64_t ended_ms = 0;
    bool end_seen = true;
};
struct PlcNow
{
    bool known = false;
    bool up = false;
    BulkMode mode = BulkMode::UNKNOWN;
    std::string error;
    int64_t since_ms = 0;
    int busy_percent = 0;
};
bool store_history(Store& store, const Point& point, int count, std::vector<HistoryRow>& rows);
bool store_alarm_rows(Store& store, int count, bool only_on, std::vector<AlarmRow>& rows);
bool store_plc_now(Store& store, int64_t plc_id, PlcNow& now);
bool store_is_running(const char* path); // another program holds the file
