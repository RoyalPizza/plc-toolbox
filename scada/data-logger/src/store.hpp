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
    std::string type; // as last seen in the PLC: "DINT[200]", or a UDT's name
    LogStatus status = LogStatus::NEVER_READ;
    std::string error; // more on why it can't be read
};

struct ConfigDeadband
{
    int plc = 0;
    std::string name; // and everything under it
    double amount = 0.0;
    std::string problem; // why it does nothing, or empty
};

// What was set by hand for a name and everything under it. The longest name wins, for each of the
// two by itself.
struct ConfigHistory
{
    int plc = 0;
    std::string name;
    int history = -1; // 1 keep one, 0 keep none, -1 not said
    int days = -1;    // how long, 0 for ever, -1 not said
    std::string problem;
};

// Everything that is set up. In the order it was added.
struct Config
{
    std::vector<ConfigPlc> plcs;
    std::vector<ConfigGroup> groups;
    std::vector<ConfigTag> tags;
    std::vector<ConfigDeadband> deadbands;
    std::vector<ConfigHistory> histories;
    std::vector<AlarmSeverity> severities;
    std::vector<Alarm> alarms;
    int keep_days = 0;       // values, unless said otherwise for a name; 0 for ever
    int keep_alarm_days = 0; // alarms that are over
};

// One value: a plain tag, or a member of a UDT. Known by its PLC and name, so that its history
// goes on whatever happens to the PLC's program.
struct Point
{
    int64_t id = 0;
    int plc = 0;
    std::string name;
    BulkType type = BulkType::INTEGER;
    int64_t tag_id = 0; // the tag it came with, 0 when no tag asks for it
    bool history = true;

    // Now. The value is the last good one, whatever the status is.
    BulkValue live;
    LogStatus live_status = LogStatus::NEVER_READ;
    int64_t changed_ms = 0; // the value; 0 when there never was one
    int64_t status_changed_ms = 0;

    // The last row in its history.
    BulkValue last;
    LogStatus last_status = LogStatus::NEVER_READ;
    int64_t last_ms = 0;
    bool have_last = false;

    // running
    double deadband = 0.0;
    int first_alarm = -1;     // on the value itself
    int first_bit_alarm = -1; // on its bits
    bool bits_known = false;  // those were looked at with the value in bits
    int64_t bits = 0;
    int bits_waiting = 0; // alarms on bits whose delay runs
    int width_now = 0;    // of an integer, in bits; 0 if not known
    bool watched = false;
    int request = -1; // the one of the PLC's that it belongs to; none if no tag asks for it
    BulkType type_now = BulkType::INTEGER; // as the PLC has it, when watched
    int days = 0;                          // how long its history is kept, 0 for ever
    bool dirty = false;                    // the file has an older value or status
    std::vector<int64_t> recent_ids;       // its rows in the recent table, oldest first
};

enum class RowKind
{
    POINT,         // id, plc_id, name, value.type, end_ms: tag_id, flag: history
    POINT_CHANGED, // the same
    VALUE,
    ALARM_BEGAN,      // id, time_ms, value
    ALARM_ENDED,      // id, time_ms of its beginning, end_ms, flag: the end was seen
    PLC_STATE,        // id, time_ms, flag: up, number: BulkMode, text: error
    TAG_STATUS,       // id, status, text: the error
    TAG_TYPE,         // id, text
    ALARM_PROBLEM,    // id, text
    DEADBAND_PROBLEM, // plc_id, name, text
    HISTORY_PROBLEM,  // the same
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
    LogStatus status = LogStatus::NEVER_READ; // VALUE: there is a value only when it is good
    BulkValue value;
    std::string name;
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
    sqlite3_stmt* live = nullptr;
    sqlite3_stmt* clear_alarm = nullptr;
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

// In one transaction, or not at all: writes count rows from the first, and how the live points are
// now, moves rows out of the
// recent table and forgets those there before keep_from, and renews alive_ms. The n-th VALUE row
// gets number next_recent_id + n in the recent table.
bool store_write(Store& store, const Row* rows, size_t count,
                 const std::vector<const Point*>& live, const std::vector<StoreMove>& moves,
                 int64_t keep_from, int64_t alive_ms);
bool store_write_busy(Store& store, int64_t plc_id, int busy_percent);

// Deleting what is older than a time. Of every point, and of every PLC's states, the newest row
// before it stays: it says what held at that time. Alarms still on stay as well.
// In one transaction, until about max_rows are gone: done says how many of the points are
// finished.
struct StoreLimit
{
    int64_t point_id = 0;
    int64_t before_ms = 0;
};
bool store_purge_values(Store& store, const std::vector<StoreLimit>& limits, int max_rows,
                        size_t& done, int64_t& deleted);
bool store_purge_events(Store& store, const Config& config, int64_t alarms_before_ms,
                        int64_t states_before_ms, int max_rows, int64_t& deleted);

// How much there is from before those times. 0 for alarms or states to leave them out.
struct StoreOld
{
    int64_t values = 0;
    int64_t alarms = 0;
    int64_t states = 0;
};
bool store_count_old(Store& store, const std::vector<StoreLimit>& limits, int64_t alarms_before_ms,
                     int64_t states_before_ms, StoreOld& old);
// For the whole file. 0 for ever.
bool store_set_keep(Store& store, int days);
bool store_set_keep_alarms(Store& store, int days);
// How long each point's values are kept, by the settings in config.
std::vector<int> store_days_of(const Config& config, const std::vector<Point>& points);

// Configuration.
bool store_add_plc(Store& store, const std::string& name, const std::string& address);
bool store_add_group(Store& store, const Config& config, int plc, const std::string& name,
                     int period_ms);
// Adds them all or none. skipped counts those the PLC has already.
// History for a name and everything under it: 1 on, 0 off, -1 as it would be by itself; and how
// many days, 0 for ever, -1 as the file has it.
bool store_set_history(Store& store, int64_t plc_id, const std::string& name, int history);
bool store_set_days(Store& store, int64_t plc_id, const std::string& name, int days);
bool store_add_tags(Store& store, const Config& config, int group,
                    const std::vector<std::string>& names, int& skipped);
bool store_set_deadband(Store& store, int64_t plc_id, const std::string& name, double amount);
int64_t store_default_severity(const Config& config);
bool store_add_alarm(Store& store, int64_t plc_id, const Alarm& alarm, int64_t& id);
// A list, all or none. One whose name has an alarm already changes that one, and leaves its delay
// and deadband; where a name has several, those with the same condition belong together.
bool store_add_alarms(Store& store, const Config& config, int plc,
                      const std::vector<Alarm>& alarms, int64_t now_ms, int& added, int& changed);
// And everything logged from it, in steps. If that is broken off, the next one to open the file to
// change it or to log goes on with it.
bool store_remove_plc(Store& store, int64_t plc_id);
// With the end of the alarms that were on for something in it.
bool store_remove_group(Store& store, int64_t group_id, int64_t now_ms);
bool store_remove_tag(Store& store, int64_t tag_id, int64_t now_ms);
// Adds it when its id is 0. Two can't have one name.
bool store_put_severity(Store& store, const AlarmSeverity& severity);
bool store_remove_severity(Store& store, int64_t id); // not while an alarm has it
bool store_remove_alarm(Store& store, int64_t alarm_id, int64_t now_ms);

// Looking back. Newest last.
struct HistoryRow
{
    int64_t time_ms = 0;
    LogStatus status = LogStatus::NEVER_READ;
    BulkValue value;
};
// As it was when it began, whatever became of the alarm since.
struct AlarmRow
{
    std::string plc;
    std::string severity;
    Alarm alarm; // what it is about, title, description, began_ms, and on if it has not ended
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
// How far a counter went up in a span of time. One that runs over its highest number goes on from
// there; any other drop is a reset, after which it counts from 0. It starts from the last good
// value before from_ms, so that spans next to each other add up.
struct CountUp
{
    int values = 0; // good ones, the one it starts from too; with fewer than one nothing is known
    bool whole = true;
    int64_t integer = 0;
    double real = 0.0; // when it is not whole
};
bool store_count_up(Store& store, int64_t point_id, int64_t from_ms, int64_t to_ms, CountUp& up);
bool store_active_alarms(Store& store, int count, std::vector<AlarmRow>& rows); // newest last
bool store_past_alarms(Store& store, int count, std::vector<AlarmRow>& rows);   // by their end
// The alarms that are on, by the name of their severity, the last one in the list first.
struct AlarmCount
{
    std::string severity;
    int64_t count = 0;
};
bool store_count_on(Store& store, std::vector<AlarmCount>& counts);
bool store_plc_now(Store& store, int64_t plc_id, PlcNow& now);
bool store_is_running(const char* path); // another program holds the file

// For screens: the port that the logger opens for them, and how often it saves how things are now.
constexpr int SAVE_WITH_SCREENS = 60; // seconds between saving how things are now, when a port is
                                      // set and the file does not say

struct ServeSettings
{
    int port = 0; // 0 for none
    std::string address = "127.0.0.1";
    int live_seconds = -1; // 0 with every write, else at the end of a round; -1 when not said
};
bool store_load_serve(Store& store, ServeSettings& settings);
bool store_set_serve(Store& store, int port, const std::string& address);
bool store_set_live_seconds(Store& store, int seconds);

// Tells a program that reads the file that tag_values_live is whole again, and whether the points
// are others than before.
bool store_mark_round(Store& store, int64_t round, int64_t list);
bool store_read_round(Store& store, int64_t& round, int64_t& list);
