// data-logger-tests.exe: the logger without a PLC. First what it decides, with made-up values and
// times, then the whole loop and its file against fake_bulk. Exit code 1 if anything failed.
//
//     data-logger-tests big <million rows>    what logging costs on a file with so many already
//     data-logger-tests big <million rows> delete     and while all of them are deleted
//     data-logger-tests moves <s> <min>       what is written to disk when a value changes every
//                                             <s> seconds and rows are moved after <min> minutes
//     data-logger-tests size <values> <percent>       what a full hour costs when so many of them
//                                             change each second: memory, disk, deleting
//     data-logger-tests month <percent>       how large a file of 30 days is, for each change
//
// The program itself is tested against data-logger-sim by end_to_end.cpp.

#include "decide.hpp"
#include "fake_bulk.hpp"
#include "list_file.hpp"
#include "log.hpp"
#include "logger.hpp"
#include "plc.hpp"
#include "store.hpp"

#include "sqlite3.h"

#define NOMINMAX
#include <windows.h>
#include <psapi.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

#pragma comment(lib, "psapi.lib")

constexpr const char* PATH = "obj\\tests.datalog";
constexpr int64_t T = 1700000000000;

static int checks = 0;
static int failures = 0;

static void test_changed();
static void test_alarms();
static void test_alarm_times();
static void test_loop();
static void test_gap_and_restart();
static void test_layout();
static void test_locked_file();
static void test_lock_and_files();
static void test_big_start();
static void test_names();
static void test_early_death();
static void test_stall();
static void test_clock_set_back();
static void test_moving();
static void test_giving_up();
static void test_alarm_without_tag();
static void test_old_types();
static void test_keep();
static void test_bit_names();
static void test_bits();
static void test_bits_over_time();
static void test_alarm_list();
static void test_loading_alarms();
static void test_upgrade();
static void test_events_stand_alone();
static void test_many_alarms();
static void test_statuses();
static void test_live_and_history();
static void test_saving_live();
static void test_keep_by_name();
static void test_alarm_moves();
static void test_counting();
static void test_two_spellings();
static void test_lost_endings();
static void test_log_file();
static void test_changed_conditions();
static void test_removing_a_plc();
static void test_away_is_offline();
static void test_many_members();
static int measure_big(int million_rows, bool delete_old);
static int measure_moves(int every_s, int minutes);
static int measure_size(int values, int percent);
static int measure_month(int percent);
static void measure_deleting(Logger& logger, Bulk* bulk);

int main(int argc, char** argv)
{
    if (argc == 3 && strcmp(argv[1], "big") == 0)
    {
        return measure_big(atoi(argv[2]), false);
    }
    if (argc == 4 && strcmp(argv[1], "big") == 0 && strcmp(argv[3], "delete") == 0)
    {
        return measure_big(atoi(argv[2]), true);
    }
    if (argc == 4 && strcmp(argv[1], "moves") == 0)
    {
        return measure_moves(atoi(argv[2]), atoi(argv[3]));
    }
    if (argc == 4 && strcmp(argv[1], "size") == 0)
    {
        return measure_size(atoi(argv[2]), atoi(argv[3]));
    }
    if (argc == 3 && strcmp(argv[1], "month") == 0)
    {
        return measure_month(atoi(argv[2]));
    }
    test_changed();
    test_alarms();
    test_alarm_times();
    test_loop();
    test_gap_and_restart();
    test_layout();
    test_locked_file();
    test_lock_and_files();
    test_big_start();
    test_names();
    test_early_death();
    test_stall();
    test_clock_set_back();
    test_moving();
    test_giving_up();
    test_alarm_without_tag();
    test_old_types();
    test_keep();
    test_bit_names();
    test_bits();
    test_bits_over_time();
    test_alarm_list();
    test_loading_alarms();
    test_upgrade();
    test_events_stand_alone();
    test_many_alarms();
    test_statuses();
    test_live_and_history();
    test_saving_live();
    test_keep_by_name();
    test_alarm_moves();
    test_counting();
    test_two_spellings();
    test_lost_endings();
    test_log_file();
    test_changed_conditions();
    test_removing_a_plc();
    test_away_is_offline();
    test_many_members();
    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s (last store error: %s)", what, store_error());
    }
}

static BulkValue real(double number)
{
    BulkValue value;
    value.type = BulkType::REAL;
    value.good = true;
    value.real = number;
    return value;
}

static BulkValue whole(int64_t number, BulkType type = BulkType::INTEGER)
{
    BulkValue value;
    value.type = type;
    value.good = true;
    value.integer = number;
    return value;
}

static BulkValue text(const char* words)
{
    BulkValue value;
    value.type = BulkType::STRING;
    value.good = true;
    value.text = words;
    return value;
}

static BulkValue bad(BulkValue value)
{
    value.good = false;
    return value;
}

// As the logger asks it: good or not, and the PLC is to blame.
static bool differs(const BulkValue& last, const BulkValue& now, double deadband)
{
    return decide_changed(last, last.good ? LogStatus::GOOD : LogStatus::OFFLINE, now,
                          now.good ? LogStatus::GOOD : LogStatus::OFFLINE, deadband);
}

static void test_changed()
{
    check(decide_fold("\\Main.List[007,010].X0") == decide_fold("program:MAIN.list[7,10].x0") &&
              decide_fold("A[0]") == "a[0]" && decide_fold("A[00]") == "a[0]",
          "names that are one tag to the PLC");
    check(decide_is_under("pump1.speed", "pump1") && !decide_is_under("pump10", "pump1"),
          "a member, and a tag that only begins the same");
    check(!differs(whole(5), whole(5), 0), "the same number");
    check(differs(whole(5), whole(6), 0), "another number");
    check(differs(whole(5), whole(6), 10), "a deadband is not for whole numbers");
    check(differs(whole(1LL << 40), whole((1LL << 40) + 1), 0), "a large LINT");
    check(differs(text("a"), text("b"), 0) && !differs(text("a"), text("a"), 0), "strings");
    check(differs(whole(5), bad(whole(5)), 0) && differs(bad(whole(5)), whole(5), 0), "quality");
    check(!differs(bad(whole(5)), bad(whole(6)), 0), "bad after bad is nothing new");
    check(differs(whole(1), real(1), 0), "another type");
    check(differs(real(1.0), real(1.0001), 0), "without a deadband every change counts");
    check(!differs(real(1.0), real(1.4), 0.5), "within the deadband");
    check(differs(real(1.0), real(1.5), 0.5), "exactly the deadband");
    check(differs(real(1.0), bad(real(1.0)), 0.5), "quality passes the deadband");
    check(!differs(real(NAN), real(NAN), 0), "NaN after NaN is no change");
    check(differs(real(NAN), real(1), 9) && differs(real(1), real(NAN), 9), "to and from NaN is");
    check(!differs(real(INFINITY), real(INFINITY), 0.5), "infinity after infinity");
    check(differs(real(1), real(INFINITY), 0.5), "to infinity");

    // A drift in steps smaller than the deadband still gets logged.
    double last = 0.0;
    int logged = 0;
    for (int i = 1; i <= 1000; i++)
    {
        if (differs(real(last), real(i * 0.01), 0.5))
        {
            last = i * 0.01;
            logged++;
        }
    }
    check(logged >= 19 && logged <= 20, "a slow drift is logged once per deadband");
    check(decide_stamp(T, T + 5) == T + 5 && decide_stamp(T, T - 1000) == T + 1,
          "time never goes back");
    check(decide_changed(bad(whole(5)), LogStatus::OFFLINE, bad(whole(5)), LogStatus::LOGGER_OFF,
                         0) &&
              !decide_changed(bad(whole(5)), LogStatus::REFUSED, bad(whole(5)), LogStatus::REFUSED,
                              0),
          "another reason for having no value is a change by itself");
}

static Alarm make_alarm(AlarmKind kind, double low, double high, double deadband, int delay_ms)
{
    Alarm alarm;
    alarm.kind = kind;
    alarm.low = low;
    alarm.high = high;
    alarm.deadband = deadband;
    alarm.delay_ms = delay_ms;
    return alarm;
}

// With both clocks the same.
static AlarmChange step(Alarm& alarm, const BulkValue& value, int64_t t)
{
    return decide_alarm(alarm, value, t, t);
}

static void test_alarms()
{
    const AlarmChange NONE = AlarmChange::NONE;
    const AlarmChange BEGAN = AlarmChange::BEGAN;
    const AlarmChange ENDED = AlarmChange::ENDED;

    Alarm a = make_alarm(AlarmKind::ON_TRUE, 0, 0, 0, 0);
    check(step(a, whole(0, BulkType::BOOL), T) == NONE, "false is no alarm");
    check(step(a, whole(1, BulkType::BOOL), T + 1) == BEGAN && a.began_ms == T + 1, "true is");
    check(step(a, whole(1, BulkType::BOOL), T + 2) == NONE, "it begins once");
    check(step(a, whole(0, BulkType::BOOL), T + 3) == ENDED, "and ends");

    a = make_alarm(AlarmKind::ON_FALSE, 0, 0, 0, 0);
    check(step(a, whole(0, BulkType::BOOL), T) == BEGAN &&
              step(a, whole(1, BulkType::BOOL), T + 1) == ENDED,
          "on false");

    a = make_alarm(AlarmKind::ABOVE, 0, 80, 5, 0);
    check(step(a, real(80), T) == NONE, "at the limit is not above it");
    check(step(a, real(80.1), T) == BEGAN, "above");
    check(step(a, real(78), T) == NONE, "not far enough back");
    check(step(a, real(75), T) == ENDED, "back past the deadband");

    a = make_alarm(AlarmKind::BELOW, 10, 0, 2, 0);
    check(step(a, whole(9), T) == BEGAN && step(a, whole(11), T) == NONE &&
              step(a, whole(12), T) == ENDED,
          "below, with a whole number");

    a = make_alarm(AlarmKind::OUTSIDE, 2, 8, 1, 0);
    check(step(a, real(5), T) == NONE && step(a, real(9), T) == BEGAN &&
              step(a, real(7.5), T) == NONE && step(a, real(1), T) == NONE &&
              step(a, real(3), T) == ENDED,
          "outside, from one side to the other without ending");

    a = make_alarm(AlarmKind::ABOVE, 0, 80, 0, 0);
    check(step(a, text("90"), T) == NONE, "a string has no limit");
    check(step(a, real(NAN), T) == NONE, "NaN is not known");
    check(step(a, real(90), T) == BEGAN && step(a, bad(real(0)), T) == NONE && a.on,
          "bad quality does not end an alarm");
    check(step(a, real(0), T) == AlarmChange::ENDED_UNSEEN, "ended while the value was not known");
    check(step(a, bad(real(90)), T) == NONE && !a.on, "nor begin one");
}

static void test_alarm_times()
{
    Alarm a = make_alarm(AlarmKind::ABOVE, 0, 80, 0, 1000);
    check(step(a, real(90), T) == AlarmChange::NONE, "the delay runs");
    check(step(a, real(70), T + 900) == AlarmChange::NONE &&
              step(a, real(90), T + 1100) == AlarmChange::NONE,
          "a dip starts it over");
    check(step(a, real(90), T + 2099) == AlarmChange::NONE, "not yet");
    check(step(a, real(90), T + 2100) == AlarmChange::BEGAN, "now");
    check(step(a, real(0), T + 2200) == AlarmChange::ENDED, "it ends without a delay");
    step(a, real(90), T + 3000);
    step(a, bad(real(90)), T + 3500);
    check(step(a, real(90), T + 4100) == AlarmChange::NONE, "a stretch nobody saw does not count");

    // On when the logger stopped.
    a = make_alarm(AlarmKind::ABOVE, 0, 80, 0, 1000);
    a.on = a.unseen = true;
    a.began_ms = T;
    check(step(a, real(90), T + 9000) == AlarmChange::NONE && a.on && a.began_ms == T,
          "still on: the same alarm goes on");
    check(step(a, real(1), T + 9500) == AlarmChange::ENDED, "and its end was seen");
}

// ---------------------------------------------------------------------------
//  The loop and the file.
// ---------------------------------------------------------------------------

static BulkLeaf leaf(const char* name, const BulkValue& value)
{
    BulkLeaf made;
    made.name = name;
    made.value = bad(value);
    return made;
}

static bool make_file(const std::vector<std::string>& tags)
{
    DeleteFileA(PATH);
    DeleteFileA("obj\\tests.datalog-wal");
    DeleteFileA("obj\\tests.datalog-shm");
    Store store;
    Config config;
    int skipped = 0;
    bool ok = store_create(PATH) && store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_add_plc(store, "P", "nowhere") && store_load_config(store, config) &&
              store_add_group(store, config, 0, "G", 1000) && store_load_config(store, config) &&
              store_add_tags(store, config, 0, tags, skipped);
    store_close(store);
    return ok;
}

static int64_t add_alarm(const char* name, AlarmKind kind, double high)
{
    Store store;
    Alarm alarm = make_alarm(kind, 0, high, 0, 0);
    alarm.name = name;
    alarm.severity_id = 2;
    int64_t id = 0;
    bool ok = store_open(store, PATH, StoreUse::CONFIGURE) && store_add_alarm(store, 1, alarm, id);
    store_close(store);
    return ok ? id : 0;
}

// The alarms that are on and those that are over, as one table called alarm_events.
static const char* ALARM_EVENTS =
    "(SELECT alarm_id, began, NULL AS ended, NULL AS end_seen, plc, tag, bit, title, description, "
    "severity, color, value, value_type FROM alarms_active UNION ALL SELECT alarm_id, began, "
    "ended, "
    "end_seen, plc, tag, bit, title, description, severity, color, value, value_type "
    "FROM alarm_history)";

static std::string with_events(std::string sql)
{
    for (size_t at = sql.find("alarm_events"); at != std::string::npos;
         at = sql.find("alarm_events", at + strlen(ALARM_EVENTS)))
    {
        sql.replace(at, strlen("alarm_events"), ALARM_EVENTS);
    }
    return sql;
}

// One number out of the file, by SQL. -1 if there is none.
static int64_t ask(const char* sql)
{
    sqlite3* db = nullptr;
    sqlite3_stmt* statement = nullptr;
    int64_t answer = -1;
    sqlite3_open(PATH, &db);
    if (sqlite3_prepare_v2(db, with_events(sql).c_str(), -1, &statement, nullptr) != SQLITE_OK)
    {
        log_error("%s: %s", sql, sqlite3_errmsg(db));
    }
    else if (sqlite3_step(statement) == SQLITE_ROW &&
             sqlite3_column_type(statement, 0) != SQLITE_NULL)
    {
        answer = sqlite3_column_int64(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return answer;
}

static void pass(Logger& logger)
{
    logger_tick(logger);
    Sleep(3); // so that two changes never share a millisecond
}

static void flush(Logger& logger)
{
    logger.next_write_ms = 0;
    logger_tick(logger);
}

static void test_loop()
{
    check(make_file({ "Count", "Name", "Temp" }), "make a file");
    int64_t alarm = add_alarm("Temp", AlarmKind::ABOVE, 80);
    check(alarm == 1, "add an alarm");

    Logger logger;
    check(logger_start(logger, PATH), "start");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    fake_bulk_layout(bulk,
                     { leaf("Count", whole(0)), leaf("Name", text("")), leaf("Temp", real(0)) });
    fake_bulk_set(bulk, "Count", whole(1));
    fake_bulk_set(bulk, "Name", text("Zoë's \"label\""));
    fake_bulk_set(bulk, "Temp", real(20.5));
    pass(logger);
    fake_bulk_set(bulk, "Count", whole(1));
    pass(logger);
    fake_bulk_set(bulk, "Count", whole(2));
    fake_bulk_set(bulk, "Temp", real(90));
    pass(logger);
    fake_bulk_state(bulk, BulkState::DOWN, BulkMode::UNKNOWN, "the cable is out");
    fake_bulk_all_bad(bulk);
    pass(logger);
    fake_bulk_all_bad(bulk);
    pass(logger);
    fake_bulk_state(bulk, BulkState::CONNECTING, BulkMode::UNKNOWN, "the cable is out");
    pass(logger);
    fake_bulk_state(bulk, BulkState::READING, BulkMode::PROGRAM, "");
    fake_bulk_set(bulk, "Temp", real(91));
    pass(logger);
    flush(logger);
    check(logger.pending.empty(), "everything is written");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 1") == 3, "1, 2, bad");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 2") == 2, "a name, bad");
    check(ask("SELECT value = 'Zo\xC3\xAB''s \"label\"' FROM tag_values WHERE point_id = 2 "
              "ORDER BY t LIMIT 1") == 1,
          "a string is kept as it was");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 3") == 4, "20.5, 90, bad, 91");
    check(ask("SELECT COUNT(*) FROM alarm_events") == 1 &&
              ask("SELECT ended IS NULL FROM alarm_events") == 1,
          "one alarm, still on through the bad time");
    check(ask("SELECT COUNT(*) FROM plc_states") == 3, "up, down, up in program mode");
    check(ask("SELECT mode FROM plc_states ORDER BY t DESC LIMIT 1") == (int)BulkMode::PROGRAM,
          "the mode is kept");
    check(ask("SELECT COUNT(*) FROM plc_states WHERE error = 'the cable is out'") == 1,
          "the error is kept");
    check(logger_stop(logger), "stop");
}

static void test_gap_and_restart()
{
    // Carries on from the file test_loop left: Temp is 91 and its alarm is on.
    int64_t alive = ask("SELECT alive FROM runs");
    Logger logger;
    Sleep(50);
    check(logger_start(logger, PATH), "start again");
    check(logger.points.size() == 3 && logger.points[0].last.good == false, "points are known");
    check(logger.alarms[0].on && logger.alarms[0].unseen, "the alarm is known to be on");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    fake_bulk_layout(bulk,
                     { leaf("Count", whole(0)), leaf("Name", text("")), leaf("Temp", real(0)) });
    fake_bulk_set(bulk, "Temp", real(91));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 3") == 6, "a gap, then 91 again");
    int64_t gap = ask("SELECT t FROM tag_values WHERE point_id = 3 AND status <> 1 "
                      "ORDER BY t DESC LIMIT 1");
    check(gap == alive + 1, "the gap starts when the logger was last alive");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 1") == 4,
          "what was offline is one more row: now the logger is off");
    check(ask("SELECT COUNT(*) FROM alarm_events") == 1, "the same alarm carries on");
    logger_stop(logger);

    Logger again;
    check(logger_start(again, PATH), "and again");
    bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Temp", real(0)) });
    fake_bulk_set(bulk, "Temp", real(5));
    pass(again);
    flush(again);
    check(ask("SELECT end_seen FROM alarm_events") == 0,
          "an alarm that ended meanwhile is marked");

    // The computer slept.
    again.last_look_ms -= 60000;
    again.last_look_wall_ms -= 60000;
    int64_t slept = again.last_look_wall_ms;
    again.points[2].last_ms = slept - 1;
    fake_bulk_set(bulk, "Temp", real(5));
    pass(again);
    flush(again);
    std::string gap_at = "SELECT status = 1 FROM tag_values WHERE point_id = 3 AND t = ";
    check(ask((gap_at + std::to_string(slept + 1)).c_str()) == 0, "time asleep is a gap");
    check(again.points[2].last.good, "and it goes on after");
    logger_stop(again);
}

static void test_layout()
{
    check(make_file({ "Pump", "Pump.Speed", "Gone" }), "make a file");
    Logger logger;
    check(logger_start(logger, PATH), "start");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    fake_bulk_layout(bulk, { leaf("Pump.Speed", whole(0)), leaf("Pump.Run", whole(0)) });
    fake_bulk_set(bulk, "Pump.Speed", whole(10));
    fake_bulk_set(bulk, "Pump.Run", whole(1));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM points") == 2, "a member asked for twice is one point");
    check(ask("SELECT COUNT(*) FROM tag_values") == 2, "and logged once");
    check(ask("SELECT error = 'no such tag' FROM tags WHERE name = 'Gone'") == 1,
          "a tag that is not there says so");

    // The program changed: members in another order, one gone, one new, one of another type.
    fake_bulk_layout(bulk, { leaf("Pump.Extra", whole(0)), leaf("Pump.Speed", real(0)) });
    fake_bulk_set(bulk, "Pump.Extra", whole(77));
    fake_bulk_set(bulk, "Pump.Speed", real(10.5));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM points") == 3, "a new member is a new point");
    check(ask("SELECT COUNT(*) FROM tag_values v JOIN points p ON p.id = v.point_id "
              "WHERE p.name = 'Pump.Speed'") == 2 &&
              ask("SELECT value = 10.5 FROM tag_values v JOIN points p ON p.id = v.point_id "
                  "WHERE p.name = 'Pump.Speed' ORDER BY t DESC LIMIT 1") == 1,
          "a member keeps its history when it moves");
    check(ask("SELECT type FROM points WHERE name = 'Pump.Speed'") == (int)BulkType::REAL,
          "its new type is kept");
    check(ask("SELECT v.status = 1 FROM tag_values v JOIN points p ON p.id = v.point_id "
              "WHERE p.name = 'Pump.Run' ORDER BY t DESC LIMIT 1") == 0,
          "one that is gone goes bad");
    fake_bulk_layout(bulk, { leaf("Pump.Run", whole(0)) });
    fake_bulk_set(bulk, "Pump.Run", whole(1));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM points") == 3 &&
              ask("SELECT COUNT(*) FROM tag_values v JOIN points p ON p.id = v.point_id "
                  "WHERE p.name = 'Pump.Run'") == 3,
          "one that comes back goes on where it was");
    logger_stop(logger);
}

static void test_locked_file()
{
    check(make_file({ "Count" }), "make a file");
    Logger logger;
    check(logger_start(logger, PATH), "start");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Count", whole(0)) });
    fake_bulk_set(bulk, "Count", whole(1));
    pass(logger);
    flush(logger);

    sqlite3* other = nullptr;
    sqlite3_open(PATH, &other);
    sqlite3_exec(other, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    for (int i = 2; i <= 10; i++)
    {
        fake_bulk_set(bulk, "Count", whole(i));
        int64_t start = plc_monotonic_ms();
        logger.next_write_ms = 0;
        pass(logger);
        check(plc_monotonic_ms() - start < 100, "a locked file does not hold up the loop");
    }
    check(logger.write_failed && logger.pending.size() == 9, "the values wait");
    sqlite3_exec(other, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(other);
    flush(logger);
    check(!logger.write_failed && ask("SELECT COUNT(*) FROM tag_values") == 10 &&
              ask("SELECT COUNT(DISTINCT value) FROM tag_values") == 10,
          "and are all written, once each, when it can be");
    logger_stop(logger);
}

static void test_lock_and_files()
{
    Logger logger;
    check(logger_start(logger, PATH), "start");
    Store second;
    check(!store_open(second, PATH, StoreUse::RUN), "a second logger is refused");
    check(!store_open(second, PATH, StoreUse::CONFIGURE), "so are changes to its setup");
    check(store_open(second, PATH, StoreUse::READ), "looking is not");
    store_close(second);
    check(store_is_running(PATH), "it is known to run");
    logger_stop(logger);
    check(!store_is_running(PATH), "and to have stopped");

    check(!store_create(PATH), "an existing file is not overwritten");
    check(!store_open(second, "obj\\nothing.datalog", StoreUse::READ), "a missing file");
    check(!store_open(second, "build.bat", StoreUse::READ), "a file of another kind");

    Config config;
    int skipped = 0;
    check(store_open(second, PATH, StoreUse::CONFIGURE) && store_load_config(second, config) &&
              store_add_tags(second, config, 0, { "Count", "Other", "Other" }, skipped) &&
              skipped == 2,
          "a tag the plc has already is skipped");
    check(store_remove_plc(second, 1), "remove the plc");
    store_close(second);
    check(ask("SELECT COUNT(*) FROM tag_values") == 0 && ask("SELECT COUNT(*) FROM tags") == 0,
          "and all of it is gone");
}

static void test_big_start()
{
    constexpr int TAGS = 30000;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < TAGS; i++)
    {
        names.push_back("Tag_" + std::to_string(i));
    }
    int64_t start = plc_monotonic_ms();
    check(make_file(names), "a file with very many tags");
    int made_ms = (int)(plc_monotonic_ms() - start);

    // Their points, each with a few values, by SQL.
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    sqlite3_exec(db,
                 "BEGIN;"
                 "INSERT INTO points (id, plc_id, name, type) SELECT id, 1, name, 1 FROM tags;"
                 "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 10) "
                 "INSERT INTO tag_values_history SELECT id, 1000 * i, 1, 1, i FROM points, n;"
                 "INSERT INTO runs (started, alive) VALUES (1000, 20000);"
                 "COMMIT",
                 nullptr, nullptr, nullptr);
    sqlite3_close(db);

    Logger logger;
    start = plc_monotonic_ms();
    check(logger_start(logger, PATH), "start");
    int start_ms = (int)(plc_monotonic_ms() - start);
    check(logger.points.size() == TAGS && logger.points[TAGS - 1].last_ms == 20001,
          "the last value of each is known, and its gap marked");
    start = plc_monotonic_ms();
    while (!logger.pending.empty())
    {
        flush(logger);
    }
    int write_ms = (int)(plc_monotonic_ms() - start);
    logger_stop(logger);
    log_output("  %d tags: %d ms to add, %d ms to start, %d ms to write a row for each", TAGS,
               made_ms, start_ms, write_ms);
}

// A PLC takes no notice of case, so neither may the logger; and what matches nothing must say so.
static void test_names()
{
    check(make_file({ "Pump1", "PUMP1", "Text" }), "make a file");
    check(ask("SELECT COUNT(*) FROM tags") == 2, "the same tag in other letters is skipped");
    int64_t works = add_alarm("PUMP1.motor.RUNNING", AlarmKind::ON_TRUE, 0);
    int64_t on_udt = add_alarm("pump1", AlarmKind::ON_TRUE, 0);
    int64_t nothing = add_alarm("Pump2.Motor.Running", AlarmKind::ON_TRUE, 0);
    int64_t wrong_kind = add_alarm("Text", AlarmKind::ABOVE, 5);
    Store store;
    check(store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_set_deadband(store, 1, "pump1.MOTOR", 0.5) &&
              store_set_deadband(store, 1, "Text", 0.5) && store_set_deadband(store, 1, "Pmp", 1),
          "deadbands");
    store_close(store);

    Logger logger;
    check(logger_start(logger, PATH), "start");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Pump1.Motor.Running", whole(0, BulkType::BOOL)),
                             leaf("Pump1.Motor.Speed", real(0)), leaf("Text", text("")) });
    fake_bulk_set(bulk, "Pump1.Motor.Running", whole(1, BulkType::BOOL));
    fake_bulk_set(bulk, "Pump1.Motor.Speed", real(1));
    pass(logger);
    fake_bulk_set(bulk, "Pump1.Motor.Speed", real(1.2));
    pass(logger);
    flush(logger);
    std::string events = "SELECT COUNT(*) FROM alarm_events WHERE alarm_id = ";
    check(ask((events + std::to_string(works)).c_str()) == 1, "an alarm in other letters works");
    check(ask("SELECT COUNT(*) FROM tag_values v JOIN points p ON p.id = v.point_id "
              "WHERE p.name = 'Pump1.Motor.Speed'") == 1,
          "so does a deadband");
    std::string problem = "SELECT problem <> '' FROM alarms WHERE id = ";
    check(ask((problem + std::to_string(works)).c_str()) == 0 &&
              ask((problem + std::to_string(on_udt)).c_str()) == 1 &&
              ask((problem + std::to_string(nothing)).c_str()) == 1 &&
              ask((problem + std::to_string(wrong_kind)).c_str()) == 1,
          "alarms that do nothing are told of, and only those");
    check(ask("SELECT COUNT(*) FROM deadbands WHERE problem <> ''") == 2 &&
              ask("SELECT problem = '' FROM deadbands WHERE name = 'pump1.motor'") == 1,
          "so are deadbands");

    // The missing tag is made in the PLC, and it spells another differently now.
    fake_bulk_layout(bulk, { leaf("PUMP1.Motor.Running", whole(0, BulkType::BOOL)) });
    fake_bulk_set(bulk, "PUMP1.Motor.Running", whole(1, BulkType::BOOL));
    pass(logger);
    flush(logger);
    check(
        ask("SELECT COUNT(*) FROM points") == 3 &&
            ask("SELECT COUNT(*) FROM points WHERE name = 'PUMP1.Motor.Running' COLLATE BINARY") ==
                1,
        "the point stays the same one and takes the PLC's spelling");
    logger_stop(logger);
}

static void test_early_death()
{
    check(make_file({ "A" }), "make a file");
    {
        Logger logger;
        logger_start(logger, PATH);
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, { leaf("A", whole(0)) });
        fake_bulk_set(bulk, "A", whole(5));
        pass(logger);
        logger_stop(logger);
    }
    int64_t alive = ask("SELECT alive FROM runs");
    Sleep(100);
    {
        Logger logger;
        check(logger_start(logger, PATH), "a second run");
        bulk_destroy(logger.plcs[0].bulk); // it dies before it wrote anything
        store_close(logger.store);
    }
    check(ask("SELECT COUNT(*) FROM runs") == 1, "has never been");
    Sleep(100);
    Logger logger;
    logger_start(logger, PATH);
    flush(logger);
    logger_stop(logger);
    check(ask("SELECT t FROM tag_values WHERE status <> 1") == alive + 1,
          "the gap starts where the first run ended");
}

static void test_stall()
{
    check(make_file({ "A" }), "make a file");
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("A", whole(0)) });
    fake_bulk_set(bulk, "A", whole(5));
    pass(logger);
    int64_t before = plc_wall_ms();
    fake_bulk_set(bulk, "A", whole(5));
    fake_bulk_stall(bulk, 5300);
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM tag_values") == 3, "5, a gap, 5 again");
    int64_t gap = ask("SELECT t FROM tag_values WHERE status <> 1");
    check(gap >= before - 20 && gap <= before + 50,
          "a stall inside a pass is a gap from its start");
    logger_stop(logger);
}

static void test_clock_set_back()
{
    Alarm a = make_alarm(AlarmKind::ABOVE, 0, 80, 0, 1000);
    check(decide_alarm(a, real(90), T, 5000) == AlarmChange::NONE &&
              decide_alarm(a, real(90), T - 3600000, 6000) == AlarmChange::BEGAN,
          "a delay is not stretched by a clock set back");
    a = make_alarm(AlarmKind::ABOVE, 0, 80, 0, 1000);
    check(decide_alarm(a, real(90), T, 5000) == AlarmChange::NONE &&
              decide_alarm(a, real(90), T + 3600000, 5100) == AlarmChange::NONE,
          "nor cut short by one set forward");

    check(make_file({ "A" }), "make a file");
    Store store;
    PlcNow now;
    check(store_open(store, PATH, StoreUse::RUN) && store_begin_run(store, T), "open");
    Row row;
    row.kind = RowKind::PLC_STATE;
    row.id = 1;
    row.time_ms = T;
    row.text = "away";
    std::vector<Row> rows = { row };
    row.time_ms = T - 3600000;
    row.flag = true;
    row.text = "";
    rows.push_back(row);
    check(store_write(store, rows.data(), rows.size(), {}, {}, 0, T) &&
              store_plc_now(store, 1, now) && now.up,
          "a PLC's state is the last one written, whatever its time");
    store_close(store);
}

// Values are written to the recent table and moved later, a point's together.
static void test_moving()
{
    constexpr int TAGS = 50;
    constexpr int ROUNDS = 40;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < TAGS; i++)
    {
        names.push_back("T" + std::to_string(100 + i));
        leaves.push_back(leaf(names.back().c_str(), whole(0)));
    }
    check(make_file(names), "make a file");
    int value = 0;
    for (int run = 0; run < 3; run++)
    {
        Logger logger;
        check(logger_start(logger, PATH), "start");
        logger.move_after_ms = run == 0 ? 600000 : 20; // the first leaves all its rows behind
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, leaves);
        for (int round = 0; round < ROUNDS; round++)
        {
            value++;
            for (int i = round % 2; i < TAGS; i += 2)
            {
                fake_bulk_set(bulk, names[(size_t)i].c_str(), whole(value));
            }
            pass(logger);
            flush(logger);
        }
        logger_stop(logger);
    }
    check(ask("SELECT COUNT(*) FROM tag_values_history") > 0, "values were moved");
    check(ask("SELECT COUNT(*) FROM tag_values_recent") < TAGS * ROUNDS / 2,
          "and forgotten after");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE status = 1") == 3 * TAGS * ROUNDS / 2,
          "every one is there once");
    check(ask("SELECT COUNT(*) FROM (SELECT point_id, value, LAG(value) OVER "
              "(PARTITION BY point_id ORDER BY t) AS before FROM tag_values WHERE status = 1) "
              "WHERE before IS NOT NULL AND value <> before + 2") == 0,
          "in the right order");

    Store store;
    Config config;
    std::vector<Point> points;
    std::vector<HistoryRow> rows;
    check(store_open(store, PATH, StoreUse::READ) && store_load_config(store, config) &&
              store_load_points(store, config, points) &&
              store_history(store, points[0], 1000, rows),
          "read it back");
    check((int)rows.size() == 3 * ROUNDS / 2 + 3 && rows.back().time_ms == points[0].last_ms &&
              rows.back().status == LogStatus::LOGGER_OFF &&
              rows[rows.size() - 2].value.integer == value - 1,
          "a history out of both tables, ending in the last value");
    store_close(store);
}

static void test_giving_up()
{
    check(make_file({ "A", "B" }), "make a file");
    int64_t alarm = add_alarm("B", AlarmKind::ON_TRUE, 0);
    Logger logger;
    logger_start(logger, PATH);
    logger.max_pending = 100;
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("A", whole(0)), leaf("B", whole(0)) });
    fake_bulk_set(bulk, "A", whole(1));
    pass(logger);
    flush(logger);
    sqlite3* other = nullptr;
    sqlite3_open(PATH, &other);
    sqlite3_exec(other, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    fake_bulk_set(bulk, "B", whole(1)); // on from here
    for (int i = 2; i < 1000; i++)
    {
        fake_bulk_set(bulk, "A", whole(i));
        fake_bulk_state(bulk, i % 2 ? BulkState::DOWN : BulkState::READING, BulkMode::RUN, "x");
        logger.next_write_ms = 0;
        logger_tick(logger);
    }
    check(logger.pending.size() < 20000, "waiting rows have a bound, the others too");
    sqlite3_exec(other, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(other);
    fake_bulk_set(bulk, "A", whole(5000));
    pass(logger);
    flush(logger);
    flush(logger);
    check(ask("SELECT value FROM tag_values WHERE point_id = 1 ORDER BY t DESC LIMIT 1") == 5000,
          "it goes on after");
    check(
        ask("SELECT status = 1 FROM tag_values WHERE point_id = 1 ORDER BY t LIMIT 1 OFFSET 1") ==
            0,
        "what was lost is a gap, from where it was lost");
    std::string on = "SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL AND alarm_id = ";
    check(ask((on + std::to_string(alarm)).c_str()) == 1, "an alarm that is on is not lost");
    logger_stop(logger);
}

static void test_alarm_without_tag()
{
    check(make_file({ "A", "Pump" }), "make a file");
    add_alarm("a", AlarmKind::ON_TRUE, 0);
    add_alarm("Pump.Fault", AlarmKind::ON_TRUE, 0);
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("A", whole(0)), leaf("Pump.Fault", whole(0)) });
    fake_bulk_set(bulk, "A", whole(1));
    fake_bulk_set(bulk, "Pump.Fault", whole(1));
    pass(logger);
    fake_bulk_layout(bulk, { leaf("A", whole(0)), leaf("Pump.Other", whole(0)) });
    fake_bulk_set(bulk, "A", whole(1));
    pass(logger);
    flush(logger);
    logger_stop(logger);
    check(ask("SELECT COUNT(*) FROM alarm_events") == 2 &&
              ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL") == 1,
          "an alarm on a member that is gone is over");

    Store store;
    check(store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_remove_tag(store, 1, plc_wall_ms()),
          "remove the other's tag");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL") == 0, "so is that one");
}

static void test_old_types()
{
    check(make_file({ "A" }), "make a file");
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("A", text("")) });
    fake_bulk_set(bulk, "A", text("twelve"));
    pass(logger);
    fake_bulk_layout(bulk, { leaf("A", real(0)) });
    fake_bulk_set(bulk, "A", real(12.5));
    pass(logger);
    logger_stop(logger);

    Store store;
    Config config;
    std::vector<Point> points;
    std::vector<HistoryRow> rows;
    check(store_open(store, PATH, StoreUse::READ) && store_load_config(store, config) &&
              store_load_points(store, config, points) && store_history(store, points[0], 9, rows),
          "read it back");
    store_close(store);
    check(rows.size() == 3 && decide_value_text(rows[0].value) == "\"twelve\"" &&
              decide_value_text(rows[1].value) == "12.5",
          "an old value keeps the type it had");
}

// What is older than is kept goes, but for what held at that time.
static void test_keep()
{
    constexpr int64_t DAY = 86400000;
    check(make_file({ "Busy", "Steady", "Young" }), "make a file");
    int64_t alarm = add_alarm("Busy", AlarmKind::ON_TRUE, 0);
    int64_t now = plc_wall_ms();
    int64_t before = now - 10 * DAY;
    std::string b = std::to_string(before);
    std::string fill =
        "INSERT INTO points (id, plc_id, name, type) VALUES (1, 1, 'Busy', 1), (2, 1, 'Steady', "
        "1), (3, 1, 'Young', 1);"
        // 20,000 rows a minute apart, the last of them 5 days old; one value from long ago; one
        // new
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 20000) "
        "INSERT INTO tag_values_history SELECT 1, " +
        std::to_string(now - 5 * DAY) +
        " - 60000 * (20000 - i), 1, 1, i FROM n;"
        "INSERT INTO tag_values_history VALUES (2, 1000, 1, 1, 77);"
        "INSERT INTO tag_values_history VALUES (3, " +
        std::to_string(now - DAY) +
        ", 1, 1, 5);"
        "INSERT INTO alarm_history (alarm_id, began, ended, end_seen, plc, tag, title, "
        "description, "
        "severity, color, value_type) VALUES "
        "(1, 1000, 2000, 1, 'P', 'Busy', '', '', '', '', 1), "
        "(1, 3000, " +
        b +
        " + 60000, 1, 'P', 'Busy', '', '', '', '', 1);"
        "INSERT INTO alarms_active (alarm_id, began, plc, tag, title, description, severity, "
        "color, "
        "value_type) VALUES (1, 5000, 'P', 'Busy', '', '', '', '', 1);"
        "INSERT INTO plc_states VALUES (1, 1000, 1, 1, ''), (1, 2000, 0, 0, 'x'), (1, 3000, 1, 1, "
        "''),"
        " (1, " +
        b +
        " + 60000, 0, 0, 'y');"
        "INSERT INTO runs (started, alive) VALUES (1000, " +
        std::to_string(now) + ")";
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(alarm == 1 && sqlite3_exec(db, fill.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
          "fill it");
    sqlite3_close(db);
    int64_t old_rows =
        ask(("SELECT COUNT(*) FROM tag_values WHERE point_id = 1 AND t <= " + b).c_str());

    Store store;
    StoreOld old;
    Config config;
    std::vector<StoreLimit> limits = { { 1, before }, { 2, before }, { 3, before } };
    check(store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_count_old(store, limits, before, before, old),
          "count what would go");
    check(old.values == old_rows - 1 && old.alarms == 1 && old.states == 2, "it is counted right");
    check(store_load_config(store, config) && config.keep_days == 30 &&
              config.keep_alarm_days == 30,
          "30 days in a new file");
    check(store_set_keep(store, 0) && store_set_keep_alarms(store, 0), "for ever");
    store_close(store);
    {
        Logger logger;
        logger_start(logger, PATH);
        for (int i = 0; i < 10; i++)
        {
            flush(logger);
        }
        logger_stop(logger);
    }
    check(ask("SELECT COUNT(*) FROM tag_values WHERE status = 1") == 20002, "then nothing goes");

    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_set_keep(store, 10) &&
              store_set_keep_alarms(store, 10),
          "10 days");
    store_close(store);
    Logger logger;
    logger_start(logger, PATH);
    logger.next_purge_ms = 0;
    for (int i = 0; i < 20; i++)
    {
        flush(logger);
    }
    check(logger.purge_now_ms == 0 && logger.next_purge_ms > plc_monotonic_ms() + 3600000,
          "one round, and the next hours later");
    logger_stop(logger);
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 1 AND status = 1") ==
              20000 - old_rows + 1,
          "old values are gone, but for the newest of them");
    check(ask(("SELECT COUNT(*) FROM tag_values WHERE point_id = 1 AND t <= " + b).c_str()) == 1 &&
              ask(("SELECT value FROM tag_values WHERE point_id = 1 AND t <= " + b).c_str()) ==
                  old_rows,
          "which says what held at that time");
    check(ask("SELECT value FROM tag_values WHERE point_id = 2 AND status = 1") == 77,
          "a value that never changed since is kept, however old");
    check(ask("SELECT COUNT(*) FROM tag_values WHERE point_id = 3 AND status = 1") == 1,
          "a young one too");
    check(ask("SELECT COUNT(*) FROM alarm_events") == 2 &&
              ask("SELECT COUNT(*) FROM alarm_events WHERE began = 1000") == 0,
          "an alarm that ended before is gone, one that ended since or is on is not");
    check(ask("SELECT COUNT(*) FROM plc_states") == 2 &&
              ask("SELECT MIN(t) FROM plc_states") == 3000,
          "of a PLC's states the one that held then is kept, and what came after");
}

static void test_bit_names()
{
    std::string name;
    int bit = 0;
    check(decide_split_bit("Faults.3", name, bit) && name == "Faults" && bit == 3, "Faults.3");
    check(decide_split_bit("Faults[12].31", name, bit) && name == "Faults[12]" && bit == 31,
          "a bit of an element");
    check(decide_split_bit("Pump1.Status.5", name, bit) && name == "Pump1.Status" && bit == 5,
          "a bit of a member");
    check(!decide_split_bit("Pump1.Speed", name, bit) && name == "Pump1.Speed" && bit == -1,
          "a member is no bit");
    check(!decide_split_bit("Flags[37]", name, bit) && !decide_split_bit(".3", name, bit) &&
              !decide_split_bit("A.", name, bit) && !decide_split_bit("A.3x", name, bit),
          "nor are these");
    Alarm alarm = make_alarm(AlarmKind::ABOVE, 0, 5, 0, 0);
    alarm.name = "Faults[12]";
    alarm.bit = 3;
    check(decide_alarm_name(alarm) == "Faults[12].3", "it is put together again");
    check(!decide_alarm_fault(alarm).empty(), "a bit can't be above 5");
    alarm.kind = AlarmKind::ON_FALSE;
    check(decide_alarm_fault(alarm).empty(), "but false");
    alarm.bit = 64;
    check(!decide_alarm_fault(alarm).empty(), "and no integer has 65 bits");
}

static int64_t add_bit_alarm(const char* full_name, AlarmKind kind, int delay_ms)
{
    Store store;
    Alarm alarm = make_alarm(kind, 0, 0, 0, delay_ms);
    decide_split_bit(full_name, alarm.name, alarm.bit);
    alarm.severity_id = 2;
    int64_t id = 0;
    bool ok = store_open(store, PATH, StoreUse::CONFIGURE) && store_add_alarm(store, 1, alarm, id);
    store_close(store);
    return ok ? id : 0;
}

static BulkLeaf integer_leaf(const char* name, int bits)
{
    BulkLeaf made = leaf(name, whole(0));
    made.bits = bits;
    return made;
}

// How many times an alarm was raised, and how many of those are still on.
static bool is_alarm(int64_t id, int times, int on)
{
    std::string events =
        "SELECT COUNT(*) FROM alarm_events WHERE alarm_id = " + std::to_string(id);
    return ask(events.c_str()) == times && ask((events + " AND ended IS NULL").c_str()) == on;
}

static void test_bits()
{
    check(make_file({ "Words", "Small", "Real", "Own.5" }), "make a file");
    int64_t first = add_bit_alarm("WORDS[0].0", AlarmKind::ON_TRUE, 0);
    int64_t last = add_bit_alarm("Words[0].31", AlarmKind::ON_TRUE, 0);
    int64_t on_false = add_bit_alarm("Words[0].7", AlarmKind::ON_FALSE, 0);
    int64_t other_word = add_bit_alarm("Words[1].0", AlarmKind::ON_TRUE, 0);
    int64_t sign = add_bit_alarm("Small.15", AlarmKind::ON_TRUE, 0);
    int64_t too_high = add_bit_alarm("Small.16", AlarmKind::ON_TRUE, 0);
    int64_t of_real = add_bit_alarm("Real.3", AlarmKind::ON_TRUE, 0);
    int64_t of_array = add_bit_alarm("Words.3", AlarmKind::ON_TRUE, 0);
    int64_t own = add_bit_alarm("own.5", AlarmKind::ON_TRUE, 0);
    int64_t whole_word = add_alarm("Words[0]", AlarmKind::ABOVE, 1000);

    Logger logger;
    check(logger_start(logger, PATH), "start");
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { integer_leaf("Words[0]", 32), integer_leaf("Words[1]", 32),
                             integer_leaf("Small", 16), leaf("Real", real(0)),
                             leaf("Own.5", whole(0, BulkType::BOOL)) });
    fake_bulk_set(bulk, "Words[0]", whole(0x80));
    fake_bulk_set(bulk, "Words[1]", whole(0));
    fake_bulk_set(bulk, "Small", whole(1));
    fake_bulk_set(bulk, "Real", real(8));
    fake_bulk_set(bulk, "Own.5", whole(0, BulkType::BOOL));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM alarm_events") == 0, "nothing is on");
    std::string problem = "SELECT problem <> '' FROM alarms WHERE id = ";
    for (int64_t id : { first, last, on_false, other_word, sign, own, whole_word })
    {
        check(ask((problem + std::to_string(id)).c_str()) == 0, "this alarm can work");
    }
    for (int64_t id : { too_high, of_real, of_array })
    {
        check(ask((problem + std::to_string(id)).c_str()) == 1, "this one can't, and says so");
    }

    fake_bulk_set(bulk, "Words[0]", whole(INT32_MIN + 1)); // negative: bit 31
    fake_bulk_set(bulk, "Small", whole(INT16_MIN));
    fake_bulk_set(bulk, "Own.5", whole(1, BulkType::BOOL));
    pass(logger);
    flush(logger);
    check(is_alarm(first, 1, 1) && is_alarm(last, 1, 1) && is_alarm(on_false, 1, 1),
          "three bits of one integer changed at once");
    check(is_alarm(other_word, 0, 0) && is_alarm(sign, 1, 1) && is_alarm(own, 1, 1),
          "the same bit of another did not; a sign bit; a bit that is a tag by itself");
    check(ask("SELECT value_type = 0 AND value = 1 FROM alarm_events WHERE alarm_id = 2") == 1,
          "the value kept with an alarm is the bit, not the integer");

    fake_bulk_set(bulk, "Words[0]", whole(INT32_MIN)); // bit 0 off
    pass(logger);
    fake_bulk_set(bulk, "Words[0]", whole(5000));
    pass(logger);
    flush(logger);
    check(is_alarm(first, 1, 0) && is_alarm(last, 1, 0) && is_alarm(whole_word, 1, 1),
          "bits end one by one, and the integer itself can have an alarm besides");
    check(ask("SELECT COUNT(*) FROM points WHERE name LIKE 'Words%'") == 2,
          "the integers are logged, not their bits");

    fake_bulk_layout(bulk, { leaf("Real", real(0)) });
    fake_bulk_set(bulk, "Real", real(8));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL") == 0,
          "integers that are gone take their alarms along");
    logger_stop(logger);
}

static void test_bits_over_time()
{
    check(make_file({ "Word" }), "make a file");
    int64_t slow = add_bit_alarm("Word.1", AlarmKind::ON_TRUE, 60);
    int64_t quick = add_bit_alarm("Word.2", AlarmKind::ON_TRUE, 0);
    {
        Logger logger;
        logger_start(logger, PATH);
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, { integer_leaf("Word", 32) });
        fake_bulk_set(bulk, "Word", whole(0));
        pass(logger);
        fake_bulk_set(bulk, "Word", whole(2));
        pass(logger);
        flush(logger);
        check(is_alarm(slow, 0, 0), "the delay runs");
        Sleep(80);
        fake_bulk_set(bulk, "Word", whole(2)); // read again, and the same
        pass(logger);
        flush(logger);
        check(is_alarm(slow, 1, 1), "and ends although the integer did not change");

        fake_bulk_set(bulk, "Word", whole(6));
        pass(logger);
        fake_bulk_all_bad(bulk);
        pass(logger);
        fake_bulk_all_bad(bulk);
        pass(logger);
        fake_bulk_set(bulk, "Word", whole(4));
        pass(logger);
        flush(logger);
        check(is_alarm(quick, 1, 1), "an alarm outlasts a time of bad quality");
        check(is_alarm(slow, 1, 0) &&
                  ask("SELECT end_seen FROM alarm_events WHERE alarm_id = 1") == 0,
              "one that ended in it was not seen to");
        logger_stop(logger);
    }
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { integer_leaf("Word", 32) });
    fake_bulk_set(bulk, "Word", whole(4));
    pass(logger);
    flush(logger);
    check(is_alarm(quick, 1, 1), "and a restart, as the same alarm");
    fake_bulk_set(bulk, "Word", whole(0));
    pass(logger);
    flush(logger);
    check(is_alarm(quick, 1, 0), "until it ends");
    logger_stop(logger);
}

// As a new file has them.
static const std::vector<AlarmSeverity> SEVERITIES = { { 1, "Low", "" },
                                                       { 2, "Medium", "" },
                                                       { 3, "High", "" } };

static void test_alarm_list()
{
    std::vector<std::string> errors;
    std::vector<Alarm> alarms =
        list_alarms("name,condition,severity,title,description\r\n"
                    "Faults[12].3,TRUE,high,\"Jam, \"\"north\"\" end\",Look\r\n"
                    ",,,\r\n"
                    "Temp,above 80.5,Low,,\"two\nlines\"\r\n"
                    "Level,outside 2 to 8,,\r\n"
                    "Ready.0,false,,",
                    SEVERITIES, errors);
    check(errors.empty() && alarms.size() == 4, "a list as Excel writes it");
    check(alarms.size() == 4 && alarms[0].name == "Faults[12]" && alarms[0].bit == 3 &&
              alarms[0].severity_id == 3 && alarms[0].title == "Jam, \"north\" end" &&
              alarms[0].description == "Look",
          "quotes, commas in them, and a bit");
    check(alarms.size() == 4 && alarms[1].high == 80.5 && alarms[1].severity_id == 1 &&
              alarms[1].description == "two\nlines" && alarms[2].low == 2 && alarms[2].high == 8 &&
              alarms[2].severity_id == 0 && alarms[2].title.empty() &&
              alarms[3].kind == AlarmKind::ON_FALSE,
          "limits, and what was left empty");

    alarms = list_alarms("Title;Name;Condition\nHot;Temp;above 5\n", SEVERITIES, errors);
    check(errors.empty() && alarms.size() == 1 && alarms[0].title == "Hot" &&
              !alarms[0].description_given,
          "semicolons, in any order");
    alarms = list_alarms("name\tcondition\nA.1\ttrue\n", SEVERITIES, errors);
    check(errors.empty() && alarms.size() == 1 && alarms[0].bit == 1, "tabs");

    alarms = list_alarms("name,condition,severity\n"
                         "A,maybe,high\n"      // 2
                         "B,true,urgent\n"     // 3
                         ",true,high\n"        // 4
                         "\"C\n\",true,high\n" // 5, over two lines
                         "D.3,above 5,high\n"  // 7
                         "E,true,high\n"       // 8
                         "e,TRUE,low\n"        // 9: the same again
                         "F,\"true",           // 10
                         SEVERITIES, errors);
    const int wrong[] = { 2, 3, 4, 7, 9, 10 };
    check(errors.size() == 6, "every wrong line is found");
    for (size_t i = 0; i < errors.size() && i < 6; i++)
    {
        check(errors[i].find("line " + std::to_string(wrong[i]) + ":") == 0, "with its number");
    }
    errors.clear();
    alarms = list_alarms("\r\n\r\nsep=;\r\nname;condition\r\nA,1;above 12345678.9\r\n", SEVERITIES,
                         errors);
    check(errors.empty() && alarms.size() == 1 && alarms[0].name == "A,1" &&
              alarms[0].high == 12345678.9 &&
              decide_condition_text(alarms[0]) == "above 12345678.9",
          "empty lines first, sep=, and a limit with all its digits");
    alarms = list_alarms("name,condition\rA,above 0.1\r\rB,maybe\r", SEVERITIES, errors);
    check(alarms.size() == 1 && decide_condition_text(alarms[0]) == "above 0.1" &&
              errors.size() == 1 && errors[0].find("line 4:") == 0,
          "lines that end in CR alone, counted right");
    errors.clear();
    alarms =
        list_alarms("name,condition\nA,above 1000000.1\nA,above 1000000.2\n", SEVERITIES, errors);
    check(errors.empty() && alarms.size() == 2,
          "two limits that differ in the eighth digit are two");
    errors.clear();
    list_alarms("Faults.1,true\n", SEVERITIES, errors);
    check(!errors.empty(), "a list without a heading is refused");
    errors.clear();
    list_alarms("", SEVERITIES, errors);
    check(!errors.empty(), "so is an empty one");
}

static bool load_alarms(const char* text, int& added, int& changed)
{
    std::vector<std::string> errors;
    std::vector<Alarm> alarms = list_alarms(text, SEVERITIES, errors);
    Store store;
    Config config;
    bool ok = errors.empty() && store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_load_config(store, config) &&
              store_add_alarms(store, config, 0, alarms, plc_wall_ms(), added, changed);
    store_close(store);
    return ok;
}

static void test_loading_alarms()
{
    int added = 0;
    int changed = 0;
    check(make_file({ "Word", "Temp" }), "make a file");
    int64_t by_hand = add_bit_alarm("word.1", AlarmKind::ON_TRUE, 500);
    check(load_alarms("name,condition,title\nWord.1,true,one\nWord.2,true,two\n"
                      "Temp,above 80,hot\nTemp,above 90,very hot\n",
                      added, changed) &&
              added == 3 && changed == 1,
          "a list, with one that is there already");
    check(ask("SELECT delay_ms FROM alarms WHERE id = 1") == 500 && by_hand == 1,
          "which keeps its delay");
    check(load_alarms("name,condition,title\nWord.1,true,one\nWord.2,false,two\n"
                      "Temp,above 90,very hot\nTemp,above 85,hot\nWord.3,true,three\n",
                      added, changed) &&
              added == 1 && changed == 2,
          "the same list corrected");
    check(ask("SELECT COUNT(*) FROM alarms") == 5, "nothing is doubled");
    check(ask("SELECT high FROM alarms WHERE title = 'hot'") == 85 &&
              ask("SELECT high FROM alarms WHERE title = 'very hot'") == 90 &&
              ask("SELECT kind FROM alarms WHERE tag = 'Word' AND bit = 2") ==
                  (int)AlarmKind::ON_FALSE,
          "and each change went to the right one");
}

static void test_upgrade()
{
    for (const char* ending : { "", "-wal", "-shm" })
    {
        DeleteFileA((std::string(PATH) + ending).c_str());
    }
    std::string sql;
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(list_read("src\\tests\\version2.sql", sql) &&
              sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
          "a file as version 2 made it");
    sqlite3_close(db);

    Store store;
    Config config;
    check(store_open(store, PATH, StoreUse::READ) && store_load_config(store, config),
          "it opens, even to look");
    store_close(store);
    check(ask("SELECT value FROM meta WHERE key = 'schema_version'") == 3 &&
              config.keep_days == 90,
          "as version 3 from now on");
    check(ask("SELECT SUM(status * t) FROM tag_values") ==
              2000 + 2 * 3000 + 4000 + 6 * 5001 + 9500 + 6 * 20001,
          "good stays good; bad was the PLC while a logger ran, or else the logger");
    check(ask("SELECT MIN(status) FROM tag_values_live") == 6 &&
              ask("SELECT SUM(status) FROM tags WHERE group_id = 1") == 18 &&
              ask("SELECT status FROM tags WHERE name = 'Later'") == 0,
          "now no logger runs, and one tag was never read");
    check(config.keep_alarm_days == 90 && ask("SELECT MIN(history) FROM points") == 1,
          "what it kept it goes on keeping");
    check(
        ask("SELECT value = 9 AND changed = 9500 AND status_changed = 20001 FROM tag_values_live "
            "WHERE point_id = 1") == 1,
        "the last good value is how it is now");
    check(ask("SELECT COUNT(*) FROM alarms_active") == 2 &&
              ask("SELECT COUNT(*) FROM alarm_history") == 3,
          "two alarms that are on, and three that are over");
    check(ask("SELECT began FROM alarms_active WHERE alarm_id = 2") == 4200 &&
              ask("SELECT ended = 4200 AND end_seen = 0 FROM alarm_history WHERE alarm_id = 2") ==
                  1,
          "of two open ones of one alarm the newest stays");
    check(ask("SELECT COUNT(*) FROM status_codes") == STATUS_COUNT, "the numbers are explained");

    check(config.alarms.size() == 4 && config.alarms[0].bit == -1 &&
              config.alarms[3].title == "Word above 1234567.5" &&
              config.alarms[0].title == "Too much" && config.alarms[0].severity_id == 3 &&
              config.alarms[0].delay_ms == 250 && config.alarms[1].name == "Own" &&
              config.alarms[1].bit == 4 && config.alarms[1].title == "Own.4 true" &&
              config.alarms[2].title == "Speed",
          "messages are titles, and one without got one");
    check(ask("SELECT COUNT(*) FROM alarm_events") == 5 &&
              ask("SELECT title = 'Too much' AND plc = 'P' AND tag = 'Word' AND severity = 'High' "
                  "AND value = 8 FROM alarm_events WHERE alarm_id = 1 AND ended IS NULL") == 1 &&
              ask("SELECT title = 'Was removed' AND end_seen = 0 FROM alarm_events "
                  "WHERE alarm_id = 4") == 1,
          "events have what they need, that of a removed alarm too");
    check(store_open(store, PATH, StoreUse::CONFIGURE), "open");
    int64_t id = 0;
    Alarm alarm = config.alarms[0];
    check(store_add_alarm(store, 1, alarm, id) && id == 6, "and its number is not used again");
    store_close(store);

    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { integer_leaf("Word", 32), leaf("Own.4", whole(0, BulkType::BOOL)) });
    fake_bulk_set(bulk, "Own.4", whole(1, BulkType::BOOL));
    fake_bulk_set(bulk, "Word", whole(9));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM alarms_active WHERE alarm_id = 2") == 1,
          "one on a bit that is a tag by itself goes on working");
    check(ask("SELECT began FROM alarms_active WHERE alarm_id = 1") == 4000,
          "and one that was on is still the same one");
    logger_stop(logger);
}

static void test_events_stand_alone()
{
    check(make_file({ "Word" }), "make a file");
    int added = 0;
    int changed = 0;
    check(load_alarms("name,condition,severity,title,description\n"
                      "Word.1,true,High,Jam,Look at the belt\nWord.2,true,,,\n",
                      added, changed),
          "two alarms");
    Store store;
    AlarmSeverity severity;
    severity.name = "HIGH";
    severity.color = "#000000";
    check(store_open(store, PATH, StoreUse::CONFIGURE) && !store_put_severity(store, severity),
          "no second severity of that name");
    check(!store_remove_severity(store, 3) && store_remove_severity(store, 1),
          "one that an alarm has can't go, another can");
    store_close(store);
    check(decide_is_color("#Ff8000") && !decide_is_color("FF8000") && !decide_is_color("#FF80"),
          "what a color is");

    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { integer_leaf("Word", 32) });
    fake_bulk_all_bad(bulk);
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM alarm_events") == 0, "nothing begins without a good value");
    fake_bulk_set(bulk, "Word", whole(6));
    pass(logger);
    logger_stop(logger);
    check(
        ask("SELECT title = 'Jam' AND description = 'Look at the belt' AND severity = 'High' AND "
            "color = '#FF5A3C' AND plc = 'P' AND tag = 'Word' AND bit = 1 FROM alarm_events "
            "WHERE alarm_id = 1") == 1,
        "an event has all an alarm screen shows");
    check(ask("SELECT title = 'Word.2 true' AND severity = 'Medium' FROM alarm_events "
              "WHERE alarm_id = 2") == 1,
          "also when nobody gave a title");

    check(load_alarms("name,condition,title\nWord.1,true,Belt jammed\n", added, changed) &&
              changed == 1,
          "the alarm is called something else now");
    check(ask("SELECT description = 'Look at the belt' AND severity_id = 3 FROM alarms WHERE id = "
              "1") == 1,
          "and what the list does not say stays");
    severity.id = 3;
    severity.name = "Critical";
    std::vector<AlarmCount> on;
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_put_severity(store, severity) &&
              store_count_on(store, on) && on.size() == 2,
          "so is its severity");
    check(ask("SELECT title = 'Jam' AND severity = 'High' FROM alarm_events WHERE alarm_id = 1") ==
              1,
          "the past is as it was");
    check(store_remove_alarm(store, 1, plc_wall_ms()), "the alarm is removed");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM alarms") == 1 &&
              ask("SELECT COUNT(*) FROM alarm_events") == 2 &&
              ask("SELECT end_seen FROM alarm_events WHERE alarm_id = 1") == 0,
          "and its event is there still, over and not seen to end");

    std::string twice = "INSERT INTO alarms_active SELECT * FROM alarms_active";
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(sqlite3_exec(db, twice.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK,
          "the file itself refuses a second open one of an alarm");
    sqlite3_close(db);
}

// Every alarm of a large machine at once.
static void test_many_alarms()
{
    constexpr int WORDS = 2200;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    std::string list = "name,condition,title\n";
    for (int w = 0; w < WORDS; w++)
    {
        names.push_back("Word" + std::to_string(w));
        leaves.push_back(integer_leaf(names.back().c_str(), 32));
        for (int bit = 0; bit < 32; bit++)
        {
            std::string name = names.back() + "." + std::to_string(bit);
            list += name + ",true,Fault " + name + "\n";
        }
    }
    check(make_file(names), "make a file");
    int added = 0;
    int changed = 0;
    int64_t start = plc_monotonic_ms();
    check(load_alarms(list.c_str(), added, changed) && added == WORDS * 32, "70,400 alarms");
    int load_ms = (int)(plc_monotonic_ms() - start);
    start = plc_monotonic_ms();
    check(load_alarms(list.c_str(), added, changed) && added == 0 && changed == 0,
          "again: no change");
    int again_ms = (int)(plc_monotonic_ms() - start);

    Logger logger;
    start = plc_monotonic_ms();
    logger_start(logger, PATH);
    int start_ms = (int)(plc_monotonic_ms() - start);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, leaves);
    start = plc_monotonic_ms();
    logger_tick(logger);
    int layout_ms = (int)(plc_monotonic_ms() - start);
    int quiet_ms = 0;
    for (int round = 0; round < 3; round++) // the first has to look at every bit
    {
        for (int w = 0; w < WORDS; w++)
        {
            fake_bulk_set_leaf(bulk, w, whole(0));
        }
        start = plc_monotonic_ms();
        logger_tick(logger);
        quiet_ms = (int)(plc_monotonic_ms() - start);
    }
    for (int w = 0; w < WORDS; w++)
    {
        fake_bulk_set_leaf(bulk, w, whole(-1));
    }
    start = plc_monotonic_ms();
    logger_tick(logger);
    int all_ms = (int)(plc_monotonic_ms() - start);
    while (logger_waiting_rows(logger) > 0)
    {
        flush(logger);
    }
    logger_stop(logger);
    check(ask("SELECT COUNT(*) FROM alarm_events WHERE ended IS NULL") == WORDS * 32,
          "all on at once");
    log_output(
        "  70,400 alarms on bits: %d ms to load, %d ms again, %d ms to start, %d ms to place; "
        "a pass %d ms when quiet, %d ms when all come on",
        load_ms, again_ms, start_ms, layout_ms, quiet_ms, all_ms);
}

static int64_t tag_status(const char* name)
{
    return ask((std::string("SELECT status FROM tags WHERE name = '") + name + "'").c_str());
}

static int64_t point_status(const char* name)
{
    std::string now = std::string("SELECT v.status FROM tag_values_live v JOIN points p ON p.id = "
                                  "v.point_id WHERE p.name = '") +
                      name + "'";
    std::string last =
        std::string("SELECT status FROM tag_values WHERE point_id = (SELECT id FROM "
                    "points WHERE name = '") +
        name + "') ORDER BY t DESC LIMIT 1";
    return ask(now.c_str()) == ask(last.c_str()) ? ask(now.c_str()) : -2; // they must agree
}

static void test_statuses()
{
    check(ask("SELECT COUNT(*) FROM status_codes WHERE name <> '' AND meaning <> ''") ==
              STATUS_COUNT,
          "the file explains the numbers");
    check(ask("SELECT status FROM status_codes WHERE name = 'PLC offline'") == 2 &&
              ask("SELECT status FROM status_codes WHERE name = 'logger was off'") == 6,
          "the right way round");
    check(make_file({ "Count", "Pump", "Locked", "Odd", "Later" }), "make a file");
    check(ask("SELECT MAX(status) FROM tags") == 0, "a new tag was never read");

    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_state(bulk, BulkState::DOWN, BulkMode::UNKNOWN, "no cable");
    pass(logger);
    flush(logger);
    check(ask("SELECT MIN(status) FROM tags") == 2, "a PLC that never answered is offline");

    fake_bulk_problem(bulk, "Locked", BulkProblem::REFUSED, "no access");
    fake_bulk_problem(bulk, "Odd", BulkProblem::UNUSABLE, "a kind nobody can read");
    fake_bulk_type(bulk, "Count", "DINT");
    fake_bulk_type(bulk, "Pump", "Pump_UDT[2]");
    std::vector<BulkLeaf> leaves = { leaf("Count", whole(0)), leaf("Pump.Speed", real(0)),
                                     leaf("Pump.Run", whole(0)) };
    fake_bulk_layout(bulk, leaves);
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    fake_bulk_set(bulk, "Count", whole(1));
    fake_bulk_set(bulk, "Pump.Speed", real(2));
    fake_bulk_set(bulk, "Pump.Run", whole(1));
    pass(logger);
    flush(logger);
    check(tag_status("Count") == 1 && tag_status("Pump") == 1 && tag_status("Locked") == 4 &&
              tag_status("Odd") == 5 && tag_status("Later") == 3,
          "each tag says how it is");
    check(ask("SELECT COUNT(*) FROM tags WHERE error <> ''") == 3 &&
              ask("SELECT error = 'no access' FROM tags WHERE name = 'Locked'") == 1,
          "and those that can't be read why");
    check(ask("SELECT COUNT(*) FROM tags WHERE (name = 'Count' AND type = 'DINT') OR (name = "
              "'Pump' AND type = 'Pump_UDT[2]') OR (name = 'Later' AND type = '')") == 3,
          "and what type it is in the PLC");
    size_t waiting = logger.pending.size();
    for (int i = 0; i < 5; i++)
    {
        fake_bulk_set(bulk, "Count", whole(1));
        pass(logger);
    }
    check(logger.pending.size() == waiting, "nothing is written while nothing changes");

    // The PLC goes. What was good is told by its read, the rest at once.
    fake_bulk_state(bulk, BulkState::DOWN, BulkMode::UNKNOWN, "no cable");
    fake_bulk_all_bad(bulk);
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM tags WHERE status = 2 AND error = ''") == 5,
          "all are offline");
    check(point_status("Count") == 2 && point_status("Pump.Speed") == 2, "the points too");

    // A new program without one member, with a tag that was missing, and one of another type.
    fake_bulk_type(bulk, "Count", "REAL");
    fake_bulk_type(bulk, "Pump", "");
    leaves.pop_back();
    leaves.push_back(leaf("Later", whole(0)));
    fake_bulk_problem(bulk, "Later", BulkProblem::NONE, "");
    fake_bulk_problem(bulk, "Locked", BulkProblem::REFUSED, "no access");
    fake_bulk_layout(bulk, leaves);
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    for (const char* name : { "Count", "Later" })
    {
        fake_bulk_set(bulk, name, whole(3));
    }
    fake_bulk_set(bulk, "Pump.Speed", real(2));
    pass(logger);
    flush(logger);
    check(point_status("Pump.Run") == 3 && point_status("Pump.Speed") == 1 &&
              tag_status("Pump") == 1,
          "a member that is gone is not found, the rest of its UDT is good");
    check(ask("SELECT COUNT(*) FROM tags WHERE type IN ('REAL', 'Pump_UDT[2]')") == 2,
          "the type is the one last seen");
    check(tag_status("Later") == 1 && tag_status("Locked") == 4,
          "one turned up, one is refused still");

    logger_stop(logger);
    check(ask("SELECT MIN(status) FROM tags") == 6 &&
              ask("SELECT MIN(status) FROM tag_values_live") == 6 && point_status("Pump.Run") == 6,
          "stopped: nobody looks");
    int64_t rows = ask("SELECT COUNT(*) FROM tag_values");
    {
        Logger again;
        logger_start(again, PATH);
        flush(again);
        check(ask("SELECT COUNT(*) FROM tag_values") == rows,
              "which is said once, not at the next start");
        store_close(again.store); // it dies
        bulk_destroy(again.plcs[0].bulk);
    }

    // History says it in words.
    Store store;
    Config config;
    std::vector<Point> points;
    std::vector<HistoryRow> history;
    store_open(store, PATH, StoreUse::READ);
    check(store_load_config(store, config) && store_load_points(store, config, points) &&
              store_history(store, points[0], 10, history) && history.size() == 4,
          "1, offline, 3, off");
    store_close(store);
    check(history.size() == 4 && decide_value_text(history[0].value, history[0].status) == "1" &&
              decide_value_text(history[1].value, history[1].status) == "PLC offline" &&
              decide_value_text(history[3].value, history[3].status) == "logger was off",
          "in words");
}

// How many rows a value has in its history.
static int64_t rows_of(const char* name)
{
    return ask((std::string("SELECT COUNT(*) FROM tag_values v JOIN points p ON p.id = v.point_id "
                            "WHERE p.name = '") +
                name + "'")
                   .c_str());
}

static void test_live_and_history()
{
    check(make_file({ "Count", "Run", "Word", "Temp", "Off", "Hand.X" }), "make a file");
    add_bit_alarm("Run", AlarmKind::ON_TRUE, 0);
    int64_t on_bit = add_bit_alarm("Word.3", AlarmKind::ON_TRUE, 0);
    add_alarm("Temp", AlarmKind::ABOVE, 80);
    add_bit_alarm("Hand.X", AlarmKind::ON_TRUE, 0);
    Store store;
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_set_history(store, 1, "OFF", 0) &&
              store_set_history(store, 1, "hand", 1) && store_set_history(store, 1, "Nope", 1) &&
              store_set_deadband(store, 1, "Temp", 5),
          "two by hand");
    store_close(store);

    std::vector<BulkLeaf> leaves = {
        leaf("Count", whole(0)),  leaf("Run", whole(0, BulkType::BOOL)),
        integer_leaf("Word", 32), leaf("Temp", real(0)),
        leaf("Off", whole(0)),    leaf("Hand.X", whole(0, BulkType::BOOL))
    };
    for (int run = 0; run < 2; run++)
    {
        Logger logger;
        logger_start(logger, PATH);
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, leaves);
        pass(logger);
        flush(logger);
        if (run == 0)
        {
            check(
                ask("SELECT COUNT(*) FROM tag_values_live WHERE status = 0 AND changed IS NULL") ==
                    6,
                "a value that is known has its row, before it was ever read");
        }
        for (int i = 1; i <= 3; i++)
        {
            fake_bulk_set(bulk, "Count", whole(i));
            fake_bulk_set(bulk, "Run", whole(i % 2, BulkType::BOOL));
            fake_bulk_set(bulk, "Word", whole(i));
            fake_bulk_set(bulk, "Temp", real(20 + i));
            fake_bulk_set(bulk, "Off", whole(i));
            fake_bulk_set(bulk, "Hand.X", whole(i % 2, BulkType::BOOL));
            pass(logger);
        }
        flush(logger);
        check(ask("SELECT v.value FROM tag_values_live v JOIN points p ON p.id = v.point_id "
                  "WHERE p.name = 'Temp'") == 23,
              "a screen sees every change, whatever the deadband");
        int64_t changed = ask("SELECT changed FROM tag_values_live WHERE point_id = 1");
        fake_bulk_all_bad(bulk);
        pass(logger);
        flush(logger);
        check(ask("SELECT value = 3 AND status = 2 FROM tag_values_live WHERE point_id = 1") ==
                      1 &&
                  ask("SELECT changed FROM tag_values_live WHERE point_id = 1") == changed &&
                  ask("SELECT status_changed > changed FROM tag_values_live WHERE point_id = 1") ==
                      1,
              "the last value stays when the PLC is away, with the time it was from");
        logger_stop(logger);
        check(ask("SELECT MIN(status) FROM tag_values_live") == 6, "all are off after stopping");
        if (run == 0)
        {
            check(rows_of("Count") == 5 && rows_of("Temp") == 3,
                  "1, 2, 3, away, off; and with a deadband");
            check(rows_of("Run") == 0 && rows_of("Word") == 0,
                  "an on/off alarm on it, or on a bit of it: no history");
            check(rows_of("Off") == 0 && rows_of("Hand.X") == 5, "by hand, either way");
            check(ask("SELECT problem <> '' FROM history_names WHERE name = 'Nope'") == 1 &&
                      ask("SELECT COUNT(*) FROM history_names WHERE problem <> ''") == 1,
                  "one that matches nothing says so");
            check(ask("SELECT SUM(history) FROM points") == 3, "the file says which have one");

            // The last alarm on Word goes, and its history begins.
            check(store_open(store, PATH, StoreUse::CONFIGURE) &&
                      store_remove_alarm(store, on_bit, plc_wall_ms()) &&
                      store_set_history(store, 1, "Count", 0) &&
                      store_set_history(store, 1, "off", -1),
                  "other settings");
            store_close(store);
        }
    }
    check(rows_of("Word") == 5 && rows_of("Off") == 5, "both have one now");
    check(rows_of("Count") == 5, "one that was turned off keeps what it had, and gets no more");
    check(ask("SELECT status FROM tag_values WHERE point_id = 1 ORDER BY t DESC LIMIT 1") == 6,
          "and that ends with the logger being off");

    // Killed: what is there says good, and the run says since when nobody looks.
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, leaves);
    fake_bulk_set(bulk, "Count", whole(9));
    pass(logger);
    flush(logger);
    store_close(logger.store);
    bulk_destroy(bulk);
    check(ask("SELECT status FROM tag_values_live WHERE point_id = 1") == 1,
          "still good after a kill");
    int64_t alive = ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1");
    check(alive > plc_wall_ms() - 2000, "but the time it was last alive is there");
    Logger again;
    logger_start(again, PATH);
    flush(again);
    check(ask("SELECT status = 6 FROM tag_values_live WHERE point_id = 1") == 1 &&
              ask("SELECT status_changed FROM tag_values_live WHERE point_id = 1") == alive + 1,
          "and the next start puts it right");
    Sleep(1100);
    int64_t before = ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1");
    Sleep(1100);
    flush(again);
    check(ask("SELECT alive FROM runs ORDER BY id DESC LIMIT 1") > before,
          "alive is renewed when nothing changes");
    logger_stop(again);
}

// How things are now is saved only when told, history as always; docs/datalogger-design.md D6.
static void test_saving_live()
{
    check(make_file({ "Count" }), "make a file");
    Store store;
    ServeSettings settings;
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_load_serve(store, settings) &&
              settings.port == 0 && settings.live_seconds == -1,
          "nobody has said anything about screens");
    check(store_set_serve(store, 47110, "127.0.0.1") && store_set_live_seconds(store, 30) &&
              store_load_serve(store, settings) && settings.port == 47110 &&
              settings.address == "127.0.0.1" && settings.live_seconds == 30,
          "the settings are kept");
    store_close(store);

    Logger logger;
    logger_start(logger, PATH);
    logger.live_when_told = true;
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Count", whole(0)) });
    for (int i = 1; i <= 3; i++)
    {
        fake_bulk_set(bulk, "Count", whole(i));
        pass(logger);
        flush(logger);
    }
    const char* live = "SELECT value FROM tag_values_live WHERE point_id = 1 AND status = 1";
    check(rows_of("Count") == 3 && ask(live) == -1, "history as ever, and nothing else yet");
    logger.live_now = true;
    flush(logger);
    logger.live_now = false;
    check(ask(live) == 3, "saved when told");
    fake_bulk_set(bulk, "Count", whole(4));
    pass(logger);
    flush(logger);
    check(ask(live) == 3 && rows_of("Count") == 4, "and not before the next time");

    logger.hold_writes = true;
    fake_bulk_set(bulk, "Count", whole(5));
    logger.next_write_ms = plc_monotonic_ms(); // it is due, and not for so long that it can't wait
    pass(logger);
    check(rows_of("Count") == 4, "held back in the middle of a round");
    logger.hold_writes = false;
    flush(logger);
    check(rows_of("Count") == 5, "and written after it");

    // Killed, with what was saved far behind: 3, when 5 was the last. It is 3 again now.
    store_close(logger.store);
    bulk_destroy(bulk);
    Logger again;
    logger_start(again, PATH);
    again.live_when_told = true;
    bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Count", whole(0)) });
    fake_bulk_set(bulk, "Count", whole(3));
    pass(again);
    flush(again);
    check(rows_of("Count") == 7, "1 to 5, the gap, and 3");
    check(ask("SELECT value FROM tag_values WHERE point_id = 1 ORDER BY t DESC LIMIT 1") == 3,
          "the history is right, though the saved value was old");
    logger_stop(again);
    check(ask("SELECT value = 3 AND status = 6 FROM tag_values_live WHERE point_id = 1") == 1,
          "a clean stop saves");
}

static void test_keep_by_name()
{
    constexpr int64_t DAY = 86400000;
    check(make_file({ "Short", "Pump", "Usual" }), "make a file");
    int64_t now = plc_wall_ms();
    std::string fill =
        "INSERT INTO points (id, plc_id, tag_id, name, type) VALUES (1, 1, 1, 'Short', 1), "
        "(2, 1, 2, 'Pump.Total', 1), (3, 1, 2, 'Pump.Speed', 1), (4, 1, 3, 'Usual', 1);"
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < 99) "
        "INSERT INTO tag_values_history SELECT p.id, " +
        std::to_string(now) + " - " + std::to_string(DAY) + " * i, 1, 1, i FROM n, points p";
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(sqlite3_exec(db, fill.c_str(), nullptr, nullptr, nullptr) == SQLITE_OK,
          "100 days of each");
    sqlite3_close(db);
    Store store;
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_set_days(store, 1, "SHORT", 2) &&
              store_set_days(store, 1, "Pump", 50) && store_set_days(store, 1, "Pump.Total", 0),
          "days by name");
    store_close(store);

    Logger logger;
    logger_start(logger, PATH);
    logger.next_purge_ms = 0;
    for (int i = 0; i < 20; i++)
    {
        flush(logger);
    }
    logger_stop(logger);
    check(rows_of("Short") == 2 + 2 && rows_of("Usual") == 30 + 2, "2 days, and 30 as usual");
    check(rows_of("Pump.Speed") == 50 + 2 && rows_of("Pump.Total") == 100 + 1,
          "50 days for a UDT, for ever for one member");
}

static void test_alarm_moves()
{
    check(make_file({ "Word" }), "make a file");
    add_bit_alarm("Word.0", AlarmKind::ON_TRUE, 0);
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { integer_leaf("Word", 32) });
    for (int i = 0; i < 6; i++)
    {
        fake_bulk_set(bulk, "Word", whole(i % 2 == 0 ? 1 : 0));
        logger_tick(logger);
        flush(logger);
        int64_t active = ask("SELECT COUNT(*) FROM alarms_active");
        check(active == (i % 2 == 0 ? 1 : 0) &&
                  ask("SELECT COUNT(*) FROM alarm_history") == (i + 1) / 2,
              "an alarm is in one of the two");
        check(ask("SELECT value FROM tag_values_live") == active,
              "together with the value it is about");
        Sleep(3);
    }
    logger_stop(logger);
    check(ask("SELECT MIN(ended > began AND end_seen = 1) FROM alarm_history") == 1,
          "with its end");
    Store store;
    std::vector<AlarmRow> rows;
    check(store_open(store, PATH, StoreUse::READ) && store_past_alarms(store, 2, rows) &&
              rows.size() == 2 && rows[0].ended_ms < rows[1].ended_ms,
          "the last ones, newest last");
    store_close(store);
}

static CountUp count_of(int64_t from, int64_t to)
{
    Store store;
    CountUp up;
    store_open(store, PATH, StoreUse::READ);
    store_count_up(store, 1, from, to, up);
    store_close(store);
    return up;
}

static int64_t count_up(int64_t from, int64_t to)
{
    return count_of(from, to).integer;
}

// A history of these whole numbers, one a second.
static void set_numbers(const char* numbers)
{
    std::string sql = "DELETE FROM tag_values_history; DELETE FROM tag_values_recent;"
                      "INSERT INTO tag_values_history SELECT 1, 1000 * (key + 1), 1, 1, value "
                      "FROM json_each('[";
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(sqlite3_exec(db, (sql + numbers + "]')").c_str(), nullptr, nullptr, nullptr) ==
              SQLITE_OK,
          "set a history");
    sqlite3_close(db);
}

static void test_counting()
{
    check(make_file({ "Parts" }), "make a file");
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    check(sqlite3_exec(
              db,
              "INSERT INTO points (id, plc_id, name, type) VALUES (1, 1, 'Parts', 1);"
              "INSERT INTO tag_values_history VALUES (1, 1000, 1, 1, 100), (1, 2000, 1, 1, 110),"
              " (1, 3000, 1, 2, NULL), (1, 4000, 1, 1, 130)," // away; made 20 meanwhile
              " (1, 5000, 1, 1, 4), (1, 6000, 1, 1, 9),"      // reset, 4 since
              " (1, 7000, 1, 1, 0), (1, 8000, 1, 1, 1);"      // reset to 0
              "INSERT INTO tag_values_recent VALUES (1, 1, 9000, 1, 1, 6)",
              nullptr, nullptr, nullptr) == SQLITE_OK,
          "a counter");
    sqlite3_close(db);
    check(count_up(0, 10000) == 10 + 20 + 4 + 5 + 0 + 1 + 5, "all of it");
    check(count_up(1000, 2000) == 10 && count_up(1500, 2500) == 10,
          "what held at the start counts first");
    check(count_up(2000, 4000) == 20, "what was made while nobody looked");
    check(count_up(3500, 6000) == 20 + 4 + 5,
          "nobody looked at the start: the last one known counts");
    for (int64_t at = 500; at <= 9500; at += 500)
    {
        check(count_up(0, at) + count_up(at, 10000) == count_up(0, 10000),
              "two shifts are the whole");
    }
    check(count_of(0, 500).values == 0 && count_of(0, 1500).values == 1,
          "what is not known is told");

    check(count_up(4500, 5500) == 4 && count_up(6500, 9000) == 0 + 1 + 5, "over a reset");
    check(count_up(1100, 1900) == 0 && count_up(0, 500) == 0 && count_up(20000, 30000) == 0,
          "a span in which nothing changed");

    set_numbers("32760, 32767, -32768, -32760");
    check(count_up(0, 9000) == 7 + 1 + 8, "an INT that runs over goes on");
    set_numbers("2147483640, -2147483640, 5");
    check(count_up(0, 9000) == 16 + 2147483645LL, "so does a DINT");
    set_numbers("9223372036854775800, -9223372036854775800, -9223372036854775799");
    check(count_up(0, 9000) == 16 + 1, "and a LINT, to the last digit");
    set_numbers("120, -120");
    check(count_up(0, 9000) == 16, "and a SINT");
    set_numbers("32000, 3");
    check(count_up(0, 9000) == 3, "a drop to above 0 is a reset");
    set_numbers("1.5, 2.25, 0.5, 0.75");
    CountUp real = count_of(0, 9000);
    check(!real.whole && real.real == 0.75 + 0.5 + 0.25, "a REAL keeps its fraction");

    sqlite3_open(PATH, &db);
    sqlite3_exec(
        db,
        "DELETE FROM tag_values_history; DELETE FROM tag_values_recent;"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2592000) "
        "INSERT INTO tag_values_history SELECT 1, i * 1000, 1, 1, i % 100000 FROM n",
        nullptr, nullptr, nullptr);
    sqlite3_close(db);
    int64_t start = plc_monotonic_ms();
    int64_t month = count_up(0, 2592000000);
    int month_ms = (int)(plc_monotonic_ms() - start);
    start = plc_monotonic_ms();
    int64_t shift = count_up(1000000000, 1000000000 + 8 * 3600000);
    int shift_ms = (int)(plc_monotonic_ms() - start);
    check(month == 2592000 - 1 - 25 && shift == 28800, "a count every second for 30 days");
    log_output("  a counter that changes every second: %d ms over 30 days, %d ms over 8 hours",
               month_ms, shift_ms);
}

static void run_sql(const char* sql)
{
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        check(false, sqlite3_errmsg(db));
    }
    sqlite3_close(db);
}

static void test_two_spellings()
{
    check(make_file({ "\\Main.Count", "List[007]" }), "make a file");
    check(ask("SELECT COUNT(*) FROM tags WHERE name IN ('Program:Main.Count', 'List[7]')") == 2,
          "names are kept in one form");
    Store store;
    check(store_open(store, PATH, StoreUse::CONFIGURE) &&
              store_set_days(store, 1, "\\Main.Count", 5) &&
              store_set_days(store, 1, "program:MAIN.Count", 0) &&
              store_set_deadband(store, 1, "List[007]", 1) &&
              store_set_deadband(store, 1, "list[7]", 2),
          "set twice, in two spellings");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM history_names") == 1 &&
              ask("SELECT keep_days FROM history_names") == 0 &&
              ask("SELECT COUNT(*) FROM deadbands") == 1 &&
              ask("SELECT amount FROM deadbands") == 2,
          "one row, and the last setting counts");

    // A file from before that, which has both.
    run_sql(
        "DELETE FROM history_names; DELETE FROM deadbands;"
        "INSERT INTO history_names (plc_id, name, history, keep_days) VALUES "
        "(1, '\\Main.Count', 0, 5), (1, 'Program:Main.Count', NULL, 0), (1, 'List[007]', 1, 60), "
        "(1, 'List[7]', NULL, 10), (1, 'List[0]', NULL, 7), (1, 'M[1,02]', NULL, 8);"
        "INSERT INTO deadbands (plc_id, name, amount) VALUES (1, 'List[07]', 1), (1, 'List[7]', "
        "3);"
        "INSERT INTO alarms (plc_id, tag, kind, low, high, deadband, delay_ms, severity_id, "
        "title) "
        "VALUES (1, '\\Main.Count', 0, 0, 0, 0, 0, 2, 'x');"
        "UPDATE tags SET name = '\\Main.Count' WHERE id = 1");
    check(store_open(store, PATH, StoreUse::CONFIGURE), "open it");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM history_names") == 4, "both became one");
    check(ask("SELECT keep_days = 0 AND history = 0 FROM history_names "
              "WHERE name = 'Program:Main.Count'") == 1 &&
              ask("SELECT keep_days = 60 AND history = 1 FROM history_names WHERE name = "
                  "'List[7]'") == 1 &&
              ask("SELECT keep_days FROM history_names WHERE name = 'List[0]'") == 7 &&
              ask("SELECT keep_days FROM history_names WHERE name = 'M[1,2]'") == 8,
          "the longer time wins");
    check(ask("SELECT COUNT(*) FROM deadbands") == 1 && ask("SELECT amount FROM deadbands") == 1,
          "and the smaller deadband");
    check(ask("SELECT COUNT(*) FROM alarms WHERE tag = 'Program:Main.Count'") == 1 &&
              ask("SELECT COUNT(*) FROM tags WHERE name = 'Program:Main.Count'") == 1,
          "alarms and tags have the one form as well");
}

// The file can't be written for long, and the end of an alarm that is in it is among what is lost.
static void test_lost_endings()
{
    check(make_file({ "Filed", "Busy" }), "make a file");
    int64_t filed = add_alarm("Filed", AlarmKind::ON_TRUE, 0);
    add_alarm("Busy", AlarmKind::ON_TRUE, 0);
    Logger logger;
    logger_start(logger, PATH);
    logger.max_pending = 30000;
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, { leaf("Filed", whole(0)), leaf("Busy", whole(0)) });
    fake_bulk_set(bulk, "Filed", whole(1));
    pass(logger);
    flush(logger);
    check(is_alarm(filed, 1, 1), "it is on, and in the file");

    sqlite3* other = nullptr;
    sqlite3_open(PATH, &other);
    sqlite3_exec(other, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    fake_bulk_set(bulk, "Filed", whole(0)); // over, and then far more than is kept
    logger.next_write_ms = INT64_MAX;
    logger_tick(logger);
    for (int i = 0; i < 40000; i++)
    {
        fake_bulk_set(bulk, "Busy", whole(i % 2 == 0 ? 1 : 0));
        logger_tick(logger);
    }
    logger.next_write_ms = 0;
    logger_tick(logger);
    check(logger.pending.size() < 30000, "most is given up");
    sqlite3_exec(other, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(other);
    while (logger_waiting_rows(logger) > 0)
    {
        flush(logger);
    }
    check(ask("SELECT COUNT(*) FROM alarms_active") == 0 && is_alarm(filed, 1, 0),
          "the end of the one in the file is not");
    logger_stop(logger);
}

static int64_t size_of(const char* path)
{
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    return GetFileAttributesExA(path, GetFileExInfoStandard, &data)
               ? ((int64_t)data.nFileSizeHigh << 32) + data.nFileSizeLow
               : -1;
}

static void test_log_file()
{
    constexpr const char* LOG = "obj\\tests.log";
    constexpr const char* OLD = "obj\\tests.log.old";
    constexpr int64_t LIMIT = 5 * 1024 * 1024;
    DeleteFileA(OLD);
    FILE* file = fopen(LOG, "wb");
    std::string filling(1024 * 1024, '.');
    for (int i = 0; i < 5; i++)
    {
        fwrite(filling.data(), 1, filling.size(), file);
    }
    fclose(file);
    check(log_open_file(LOG) && size_of(LOG) == LIMIT && size_of(OLD) == -1,
          "a log that is just not full");
    log_info("a line that makes it so");
    check(size_of(OLD) > LIMIT && size_of(LOG) == -1, "is put away while the program runs");
    log_info("the first of the next");
    check(size_of(LOG) > 0 && size_of(LOG) < 200, "and a new one begun");
    log_open_file("obj\\tests-rest.log"); // what comes after does not belong here
    DeleteFileA(OLD);
}

static void test_changed_conditions()
{
    check(make_file({ "Temp", "Word" }), "make a file");
    int added = 0;
    int changed = 0;
    check(load_alarms("name,condition,title\nTemp,above 80,\nWord.1,true,Jam\nWord.2,true,\n",
                      added, changed),
          "three alarms");
    {
        Logger logger;
        logger_start(logger, PATH);
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, { leaf("Temp", real(0)), integer_leaf("Word", 32) });
        fake_bulk_set(bulk, "Temp", real(90));
        fake_bulk_set(bulk, "Word", whole(6));
        pass(logger);
        logger_stop(logger);
    }
    check(ask("SELECT COUNT(*) FROM alarms_active") == 3, "all on");
    check(
        load_alarms("name,condition,title\nTemp,above 85.25,\nWord.1,false,\nWord.2,true,Other\n",
                    added, changed) &&
            changed == 3,
        "changed");
    check(ask("SELECT title = 'Temp above 85.25' FROM alarms WHERE tag = 'Temp'") == 1 &&
              ask("SELECT title = 'Jam' FROM alarms WHERE bit = 1") == 1,
          "a title that was made from the limit follows it, one that was given does not");
    check(ask("SELECT COUNT(*) FROM alarms_active") == 1 &&
              ask("SELECT COUNT(*) FROM alarms_active WHERE bit = 2") == 1,
          "one with another condition is over, one with another title is not");
    check(ask("SELECT COUNT(*) FROM alarm_history WHERE end_seen = 0") == 2 &&
              ask("SELECT title = 'Temp above 80' FROM alarm_history WHERE tag = 'Temp'") == 1,
          "nobody saw it end, and it is kept as it was");

    check(load_alarms("name,condition\n\\Main.Level[01],above 5\n", added, changed) &&
              added == 1 &&
              load_alarms("name,condition\n\\Main.Level[01],above 6\n", added, changed) &&
              changed == 1,
          "one with a name in the other spelling");
    check(ask("SELECT title = 'Program:Main.Level[1] above 6' FROM alarms "
              "WHERE tag = 'Program:Main.Level[1]'") == 1,
          "its title follows too");
    run_sql("UPDATE alarms SET tag = '\\Main.Level[1]', title = '\\Main.Level[1] above 6' "
            "WHERE tag = 'Program:Main.Level[1]'");
    check(load_alarms("name,condition\n\\Main.Level[1],above 7\n", added, changed) &&
              ask("SELECT title = 'Program:Main.Level[1] above 7' FROM alarms "
                  "WHERE tag = 'Program:Main.Level[1]'") == 1,
          "also in a file from before names had one form");
}

static void test_removing_a_plc()
{
    check(make_file({ "A", "B" }), "make a file");
    add_alarm("A", AlarmKind::ON_TRUE, 0);
    std::string fill =
        "INSERT INTO plcs (name, address) VALUES ('Q', 'nowhere');"
        "INSERT INTO points (id, plc_id, name, type) VALUES (1, 1, 'A', 1), (2, 1, 'B', 1), "
        "(3, 2, 'C', 1);"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 60000) "
        "INSERT INTO tag_values_history SELECT p.id, n.i, 1, 1, 0 FROM points p CROSS JOIN n;"
        "INSERT INTO tag_values_recent VALUES (1, 1, 70000, 1, 1, 0), (2, 3, 70000, 1, 1, 0);"
        "INSERT INTO tag_values_live VALUES (1, 0, 1, 1, 1), (3, 0, 1, 1, 1);"
        "INSERT INTO alarms_active VALUES (1, 5, 'P', 'A', NULL, '', '', '', '', 1, 0);"
        "INSERT INTO alarm_history VALUES (1, 1, 1, 2, 1, 'p', 'A', NULL, '', '', '', '', 1, 0), "
        "(2, 9, 1, 2, 1, 'Q', 'C', NULL, '', '', '', '', 1, 0);";
    run_sql(fill.c_str());
    Store store;
    // Broken off after the first step: what was there is there still, and the next goes on.
    run_sql("INSERT INTO meta VALUES ('removing_plc', 1); DELETE FROM groups WHERE plc_id = 1");
    check(store_open(store, PATH, StoreUse::READ), "looking changes nothing");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM plcs") == 2, "both are there");
    check(store_open(store, PATH, StoreUse::CONFIGURE), "the next that may goes on with it");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM plcs") == 1 && ask("SELECT COUNT(*) FROM points") == 1 &&
              ask("SELECT COUNT(*) FROM tag_values") == 60001 &&
              ask("SELECT COUNT(*) FROM tag_values_live") == 1 &&
              ask("SELECT COUNT(*) FROM alarm_history") == 1 &&
              ask("SELECT COUNT(*) FROM meta WHERE key = 'removing_plc'") == 0,
          "and only the other PLC is left");
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_remove_plc(store, 2),
          "remove that too");
    store_close(store);
    check(ask("SELECT COUNT(*) FROM tag_values") == 0 && ask("SELECT COUNT(*) FROM plcs") == 0 &&
              ask("SELECT COUNT(*) FROM alarm_history") == 0,
          "nothing is left");
}

static void test_away_is_offline()
{
    check(make_file({ "Pump" }), "make a file");
    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_state(bulk, BulkState::READING, BulkMode::RUN, "");
    fake_bulk_layout(bulk, { leaf("Pump.Good", whole(0)), leaf("Pump.Locked", whole(0)) });
    fake_bulk_problem(bulk, "Pump", BulkProblem::REFUSED, "Pump.Locked: no access");
    fake_bulk_set(bulk, "Pump.Good", whole(1));
    pass(logger);
    flush(logger);
    check(point_status("Pump.Good") == 1 && point_status("Pump.Locked") == 4 &&
              tag_status("Pump") == 4,
          "one member is refused");
    fake_bulk_state(bulk, BulkState::DOWN, BulkMode::UNKNOWN, "no cable");
    fake_bulk_all_bad(bulk);
    pass(logger);
    flush(logger);
    check(point_status("Pump.Good") == 2 && point_status("Pump.Locked") == 2 &&
              tag_status("Pump") == 2,
          "then the PLC is away, and that is so for both");
    logger_stop(logger);
}

// A tag for every member, which is how a setup app makes them.
static void test_many_members()
{
    constexpr int PUMPS = 6000;
    constexpr const char* MEMBERS[] = { "Motor.Speed", "Motor.Running", "Motor.Hours", "Levels[0]",
                                        "Levels[1]",   "Open",          "Total",       "Status",
                                        "Mode",        "Error" };
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < PUMPS; i++)
    {
        for (const char* member : MEMBERS)
        {
            names.push_back("Pumps[" + std::to_string(i) + "]." + member);
            leaves.push_back(leaf(names.back().c_str(), whole(0)));
        }
    }
    int64_t start = plc_monotonic_ms();
    check(make_file(names), "60,000 members");
    int add_ms = (int)(plc_monotonic_ms() - start);
    int start_ms[2] = {};
    int first_ms[2] = {};
    int stop_ms[2] = {};
    for (int run = 0; run < 2; run++)
    {
        Logger logger;
        start = plc_monotonic_ms();
        check(logger_start(logger, PATH), "start");
        start_ms[run] = (int)(plc_monotonic_ms() - start);
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, leaves);
        for (size_t i = 0; i < leaves.size(); i++)
        {
            fake_bulk_set_leaf(bulk, (int)i, whole((int64_t)i));
        }
        start = plc_monotonic_ms();
        logger_tick(logger);
        while (logger_waiting_rows(logger) > 0)
        {
            logger_tick(logger);
        }
        first_ms[run] = (int)(plc_monotonic_ms() - start);
        start = plc_monotonic_ms();
        logger_stop(logger);
        stop_ms[run] = (int)(plc_monotonic_ms() - start);
    }
    check(ask("SELECT COUNT(*) FROM tag_values") == 4LL * (int)leaves.size(),
          "a value and an end, twice");
    log_output(
        "  60,000 members as tags: %d ms to add; started in %d and again in %d ms, the first "
        "values written in %d and %d ms, stopped in %d and %d ms",
        add_ms, start_ms[0], start_ms[1], first_ms[0], first_ms[1], stop_ms[0], stop_ms[1]);
}

// 30,000 values with so many million rows of years ago.
static void fill_big(const std::vector<std::string>& names, int million_rows)
{
    constexpr int TAGS = 30000;
    make_file(names);
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    std::string fill =
        "PRAGMA synchronous = OFF; BEGIN;"
        "INSERT INTO points (id, plc_id, name, type) SELECT id, 1, name, 1 FROM tags;"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < " +
        std::to_string(million_rows * 1000000LL / TAGS) +
        ") INSERT INTO tag_values_history SELECT p.id, 1600000000000 + 10000 * i, 1, 1, i "
        "FROM points p CROSS JOIN n;"
        "INSERT INTO runs (started, alive) VALUES (1, 1);"
        "COMMIT; PRAGMA wal_checkpoint(TRUNCATE)";
    sqlite3_exec(db, fill.c_str(), nullptr, nullptr, nullptr);
    sqlite3_close(db);
}

// 30,000 values of which a tenth change every second, 20 minutes of it as fast as it goes, on a
// file with years in it. The second ten minutes are measured: by then rows are moved as well as
// written.
static int measure_big(int million_rows, bool delete_old)
{
    constexpr int TAGS = 30000;
    constexpr int SECONDS = 3600; // as long as rows wait to be moved
    constexpr int WRITES_A_SECOND = 4;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < TAGS; i++)
    {
        names.push_back("Tag_" + std::to_string(100000 + i));
        leaves.push_back(leaf(names.back().c_str(), whole(0)));
    }
    fill_big(names, million_rows);

    Logger logger;
    int64_t start = plc_monotonic_ms();
    logger_start(logger, PATH);
    log_output("%d million rows, %d values: started in %d ms", million_rows, TAGS,
               (int)(plc_monotonic_ms() - start));
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, leaves);
    if (delete_old)
    {
        measure_deleting(logger, bulk);
        logger_stop(logger);
        return 0;
    }
    IO_COUNTERS before = {};
    int64_t total_ms = 0;
    int slow_writes = 0;
    for (int second = 0; second < 2 * SECONDS; second++)
    {
        if (second == SECONDS)
        {
            GetProcessIoCounters(GetCurrentProcess(), &before);
            logger.counts = LoggerCounts();
            total_ms = 0;
            slow_writes = 0;
        }
        int64_t from = plc_monotonic_ms();
        for (int part = 0; part < WRITES_A_SECOND; part++)
        {
            for (int i = second % 10 + 10 * part; i < TAGS; i += 10 * WRITES_A_SECOND)
            {
                fake_bulk_set_leaf(bulk, i, whole(second));
            }
            int64_t write_from = plc_monotonic_ms();
            flush(logger);
            slow_writes += plc_monotonic_ms() - write_from > 100 ? 1 : 0;
        }
        int took_ms = (int)(plc_monotonic_ms() - from);
        total_ms += took_ms;
        for (LoggerRecent& recent : logger.recent) // as if the whole second had gone by
        {
            recent.since_ms -= std::max(0, 1000 - took_ms);
        }
    }
    IO_COUNTERS after = {};
    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessIoCounters(GetCurrentProcess(), &after);
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    double written = (double)(after.WriteTransferCount - before.WriteTransferCount);
    log_output("%lld rows in %d s of logging: %.1f ms a write, longest %d ms, %d of %d over 100 "
               "ms, memory %.0f MB",
               (long long)logger.counts.changes, SECONDS,
               (double)total_ms / SECONDS / WRITES_A_SECOND, logger.counts.longest_write_ms,
               slow_writes, SECONDS * WRITES_A_SECOND, (double)memory.PeakWorkingSetSize / 1e6);
    log_output("written to disk: %.1f KB a second, %.0f GB a day", written / SECONDS / 1e3,
               written / SECONDS * 86400.0 / 1e9);
    logger_stop(logger);

    start = plc_monotonic_ms();
    Logger again;
    logger_start(again, PATH);
    log_output("started again in %d ms, %lld rows in the recent table",
               (int)(plc_monotonic_ms() - start),
               (long long)ask("SELECT COUNT(*) FROM tag_values_recent"));
    std::vector<HistoryRow> rows;
    for (int count : { 100, 100000 })
    {
        start = plc_monotonic_ms();
        store_history(again.store, again.points[12345], count, rows);
        log_output("the last %d of one value read in %d ms", (int)rows.size(),
                   (int)(plc_monotonic_ms() - start));
    }
    logger_stop(again);
    return 0;
}

// The file holds millions of rows that are years old, and one day is to be kept: everything must
// go while 3,000 values a second are logged. Then ten more minutes, to see that the room is used
// again.
static void measure_deleting(Logger& logger, Bulk* bulk)
{
    constexpr int WRITES_A_SECOND = 4;
    constexpr int AFTER_S = 600;
    logger.config.keep_days = 1;
    for (Point& point : logger.points)
    {
        point.days = 1;
    }
    logger.next_purge_ms = 0;
    int slow_passes = 0;
    int longest_pass_ms = 0;
    int longest_purge_ms = 0;
    int longest_write_ms = 0;
    int64_t total_ms = 0;
    int caught_up_s = 0;
    int64_t pages = 0;
    IO_COUNTERS before = {};
    IO_COUNTERS after = {};
    GetProcessIoCounters(GetCurrentProcess(), &before);
    for (int second = 0; caught_up_s == 0 || second < caught_up_s + AFTER_S; second++)
    {
        int64_t from = plc_monotonic_ms();
        for (int part = 0; part < WRITES_A_SECOND; part++)
        {
            for (int i = second % 10 + 10 * part; i < (int)logger.points.size();
                 i += 10 * WRITES_A_SECOND)
            {
                fake_bulk_set_leaf(bulk, i, whole(second));
            }
            logger.counts = LoggerCounts();
            flush(logger);
            if (caught_up_s == 0)
            {
                const LoggerCounts& counts = logger.counts;
                slow_passes += counts.longest_pass_ms > 50 ? 1 : 0;
                longest_pass_ms = std::max(longest_pass_ms, counts.longest_pass_ms);
                longest_purge_ms = std::max(longest_purge_ms, counts.longest_purge_ms);
                longest_write_ms = std::max(longest_write_ms, counts.longest_write_ms);
            }
        }
        int took_ms = (int)(plc_monotonic_ms() - from);
        for (LoggerRecent& recent : logger.recent)
        {
            recent.since_ms -= std::max(0, 1000 - took_ms);
        }
        if (caught_up_s == 0)
        {
            total_ms += took_ms;
        }
        if (caught_up_s == 0 && second > 0 && logger.purge_now_ms == 0)
        {
            caught_up_s = second;
            log_output(
                "%d of %d passes over 50 ms. Longest step of deleting %d ms, longest write %d ms",
                slow_passes, second * WRITES_A_SECOND, longest_purge_ms, longest_write_ms);
            pages = ask("PRAGMA page_count");
            GetProcessIoCounters(GetCurrentProcess(), &after);
            log_output("%lld rows deleted in %d min of logging, %.1f ms a pass, longest %d ms, "
                       "%.1f GB written to disk",
                       (long long)logger.purged, second / 60,
                       (double)total_ms / second / WRITES_A_SECOND, longest_pass_ms,
                       (double)(after.WriteTransferCount - before.WriteTransferCount) / 1e9);
        }
    }
    log_output("the file: %lld pages, %lld of them free. After 10 min more: %lld",
               (long long)pages, (long long)ask("PRAGMA freelist_count"),
               (long long)ask("PRAGMA page_count"));
}

// 30,000 values of which one in so many changes each second, on a file with 30 million rows, run
// for twice the time after which rows are moved. Of the second half: what was written.
static int measure_moves(int every_s, int minutes)
{
    constexpr int TAGS = 30000;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < TAGS; i++)
    {
        names.push_back("Tag_" + std::to_string(100000 + i));
        leaves.push_back(leaf(names.back().c_str(), whole(0)));
    }
    fill_big(names, 30);

    enum
    {
        LIVE_ONLY,
        UNMOVED,
        MOVED,
        RUNS
    };
    double gb[RUNS] = {};
    for (int run = 0; run < RUNS; run++)
    {
        int half_s = run == MOVED ? minutes * 60 : 300;
        Logger logger;
        logger_start(logger, PATH);
        logger.move_after_ms = run == MOVED ? minutes * 60000 : INT_MAX;
        Bulk* bulk = fake_bulk_find("P");
        fake_bulk_layout(bulk, leaves);
        for (Point& point : logger.points)
        {
            point.history = run != LIVE_ONLY;
        }
        IO_COUNTERS before = {};
        for (int second = 0; second < 2 * half_s; second++)
        {
            if (second == half_s)
            {
                GetProcessIoCounters(GetCurrentProcess(), &before);
            }
            int64_t from = plc_monotonic_ms();
            for (int i = second % every_s; i < TAGS; i += every_s)
            {
                fake_bulk_set_leaf(bulk, i, whole(second));
            }
            logger.next_write_ms = INT64_MAX;
            logger_tick(logger);
            if (run != LIVE_ONLY)
            {
                for (int index : logger.dirty)
                {
                    logger.points[index].dirty = false;
                }
                logger.dirty.clear();
            }
            flush(logger);
            int64_t rest = std::max<int64_t>(0, 1000 - (plc_monotonic_ms() - from));
            for (LoggerRecent& recent : logger.recent) // as if the whole second had gone by
            {
                recent.since_ms -= rest;
            }
        }
        IO_COUNTERS after = {};
        GetProcessIoCounters(GetCurrentProcess(), &after);
        gb[run] = (double)(after.WriteTransferCount - before.WriteTransferCount) / half_s *
                  86400.0 / 1e9;
        logger_stop(logger);
        if (run == UNMOVED) // or the next run would have these to move as well
        {
            run_sql("DELETE FROM tag_values_recent");
        }
    }

    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    int64_t start = plc_monotonic_ms();
    Logger again;
    logger_start(again, PATH);
    int start_ms = (int)(plc_monotonic_ms() - start);
    start = plc_monotonic_ms();
    std::vector<HistoryRow> rows;
    store_history(again.store, again.points[TAGS / 2], 100, rows);
    int history_ms = (int)(plc_monotonic_ms() - start);
    logger_stop(again);
    log_output(
        "%d rows a second, moved after %d min: GB a day: live table %.0f, recent table %.0f, "
        "move %.0f, all %.0f; memory at most %.0f MB, %.1f million recent rows, started again "
        "in %d ms, one history read in %d ms",
        TAGS / every_s, minutes, gb[LIVE_ONLY], gb[UNMOVED], gb[MOVED] - gb[UNMOVED],
        gb[LIVE_ONLY] + gb[MOVED], (double)memory.PeakWorkingSetSize / 1e6,
        (double)ask("SELECT COUNT(*) FROM tag_values_recent") / 1e6, start_ms, history_ms);
    return 0;
}

// ---------------------------------------------------------------------------
//  Sizing. Half of the values are whole numbers and half are REALs that never repeat.
// ---------------------------------------------------------------------------

struct Cost
{
    double read = 0; // bytes
    double written = 0;
    double cpu_ms = 0;
    double memory = 0; // bytes now
};

static Cost cost_now()
{
    IO_COUNTERS io = {};
    PROCESS_MEMORY_COUNTERS memory = {};
    FILETIME created;
    FILETIME ended;
    FILETIME kernel;
    FILETIME user;
    GetProcessIoCounters(GetCurrentProcess(), &io);
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user);
    Cost cost;
    cost.read = (double)io.ReadTransferCount;
    cost.written = (double)io.WriteTransferCount;
    cost.cpu_ms = (double)(((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                           ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) /
                  10000.0;
    cost.memory = (double)memory.WorkingSetSize;
    return cost;
}

// So many seconds of logging as fast as they go. How things are now is saved every live_s seconds,
// 0 for never. Returns how many of them took longer than a second.
static int log_seconds(Logger& logger, Bulk* bulk, int seconds, int every_s, int live_s,
                       int& clock_s)
{
    constexpr int WRITES_A_SECOND = 4; // as many as there are when rows are waiting to be moved
    int late = 0;
    int values = (int)logger.points.size();
    logger.live_when_told = true;
    for (int end_s = clock_s + seconds; clock_s < end_s; clock_s++)
    {
        int64_t from = plc_monotonic_ms();
        for (int i = clock_s % every_s; i < values; i += every_s)
        {
            fake_bulk_set_leaf(bulk, i,
                               i % 2 ? whole(100000 + clock_s) : real(20.0 + clock_s * 0.137));
        }
        logger.live_now = live_s > 0 && clock_s % live_s == 0;
        for (int i = 0; i < WRITES_A_SECOND || (logger.live_now && !logger.dirty.empty()); i++)
        {
            flush(logger);
        }
        logger.live_now = false;
        int64_t took_ms = plc_monotonic_ms() - from;
        late += took_ms > 1000 ? 1 : 0;
        for (LoggerRecent& recent : logger.recent) // as if the whole second had gone by
        {
            recent.since_ms -= std::max<int64_t>(0, 1000 - took_ms);
        }
    }
    return late;
}

static int measure_size(int values, int percent)
{
    constexpr int HOUR_S = 3600; // as long as rows wait to be moved
    constexpr int LIVE_S = 300;  // long enough to see what saving how things are now costs
    constexpr int KEPT_ROWS = 400;
    constexpr int MAX_OLD_ROWS = 720;
    constexpr int PURGES_A_DAY = 4;
    constexpr double DAY_S = 86400;
    int every_s = 100 / percent;
    int old_rows = std::min(6 * HOUR_S / every_s, MAX_OLD_ROWS);

    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < values; i++)
    {
        names.push_back("Tag_" + std::to_string(1000000 + i));
        leaves.push_back(leaf(names.back().c_str(), i % 2 ? whole(0) : real(0.5)));
    }
    make_file(names);
    // Some rows that are too old by now, and some that are not.
    int64_t now_ms = plc_wall_ms();
    std::string fill =
        "PRAGMA synchronous = OFF; BEGIN;"
        "INSERT INTO points (id, plc_id, name, type) SELECT id, 1, name, 1 FROM tags;"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < " +
        std::to_string(old_rows + KEPT_ROWS) +
        ") INSERT INTO tag_values_history SELECT p.id, CASE WHEN i <= " +
        std::to_string(old_rows) + " THEN " + std::to_string(now_ms - 32 * 86400000LL) + " ELSE " +
        std::to_string(now_ms - 20 * 86400000LL) +
        " END + 10000 * i, 1, 1, CASE WHEN p.id % 2 THEN 20.0 + i * 0.137 ELSE 100000 + i END "
        "FROM points p CROSS JOIN n;"
        "INSERT INTO runs (started, alive) VALUES (1, 1);"
        "COMMIT; PRAGMA wal_checkpoint(TRUNCATE)";
    run_sql(fill.c_str());

    Logger logger;
    logger_start(logger, PATH);
    Bulk* bulk = fake_bulk_find("P");
    fake_bulk_layout(bulk, leaves);
    for (Point& point : logger.points)
    {
        point.days = 0;
    }
    int clock_s = 0;
    log_seconds(logger, bulk, 60, every_s, 60, clock_s);
    Cost start = cost_now();
    log_seconds(logger, bulk, HOUR_S - 60, every_s, 60, clock_s);

    logger.counts = LoggerCounts();
    Cost before = cost_now();
    int late = log_seconds(logger, bulk, HOUR_S, every_s, 60, clock_s);
    Cost hour = cost_now();
    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
    log_output("%d values, %d%% change a second, %lld rows in the hour, %d seconds too slow, "
               "longest write %d ms",
               values, percent, (long long)logger.counts.changes, late,
               logger.counts.longest_write_ms);
    log_output("  memory: %.0f MB after a minute, %.0f at most in the second hour",
               start.memory / 1e6, (double)memory.PeakWorkingSetSize / 1e6);
    log_output("  CPU without the PLCs: %.1f%% of a core",
               100.0 * (hour.cpu_ms - before.cpu_ms) / (HOUR_S * 1000.0));
    double read = (hour.read - before.read) / HOUR_S * DAY_S / 1e9;
    double written = (hour.written - before.written) / HOUR_S * DAY_S / 1e9;
    log_output("  live values saved once a minute: GB a day read %.1f, written %.1f", read,
               written);

    logger.move_after_ms = INT_MAX;
    Cost none = cost_now();
    log_seconds(logger, bulk, LIVE_S, every_s, 0, clock_s);
    Cost without = cost_now();
    log_seconds(logger, bulk, LIVE_S, every_s, 1, clock_s);
    Cost with = cost_now();
    double live = ((with.written - without.written) - (without.written - none.written)) / LIVE_S *
                  DAY_S / 1e9;
    log_output("  and once a second: %.1f more written", live * 59 / 60);

    for (Point& point : logger.points)
    {
        point.days = 30;
    }
    Cost purge_from = cost_now();
    logger.next_purge_ms = 0;
    int passes = 0;
    do
    {
        flush(logger);
        passes++;
    } while (logger.purge_now_ms != 0);
    Cost purged = cost_now();
    log_output("  deleting what is too old, four times a day: GB a day read %.1f, written %.1f "
               "(%lld rows in %d passes)",
               (purged.read - purge_from.read) * PURGES_A_DAY / 1e9,
               (purged.written - purge_from.written) * PURGES_A_DAY / 1e9,
               (long long)logger.purged, passes);

    int64_t recent = ask("SELECT COUNT(*) FROM tag_values_recent");
    std::vector<HistoryRow> rows;
    int64_t from = plc_monotonic_ms();
    store_history(logger.store, logger.points[values / 2], 100, rows);
    log_output("  the last 100 of one value read in %d ms, with %.1f million recent rows",
               (int)(plc_monotonic_ms() - from), (double)recent / 1e6);
    logger_stop(logger);
    return 0;
}

// Thirty days, an hour at a time, as rows are moved: a point's rows of the hour go behind its
// others, in the middle of the table. How full the pages are in the end decides the size.
static int measure_month(int percent)
{
    constexpr int HOURS = 30 * 24;
    int hour_rows = 36 * percent;
    int values = 1000 / percent;
    std::vector<std::string> names;
    for (int i = 0; i < values; i++)
    {
        names.push_back("Tag_" + std::to_string(1000000 + i));
    }
    make_file(names);
    run_sql("INSERT INTO points (id, plc_id, name, type) SELECT id, 1, name, 1 FROM tags");
    int64_t empty = ask("PRAGMA page_count");
    sqlite3* db = nullptr;
    sqlite3_stmt* hour = nullptr;
    sqlite3_open(PATH, &db);
    sqlite3_exec(db, "PRAGMA synchronous = OFF", nullptr, nullptr, nullptr);
    sqlite3_prepare_v2(
        db,
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n WHERE i < ?2 - 1) "
        "INSERT INTO tag_values_history SELECT p.id, 1800000000000 + ?1 * 3600000 + i * 3600000 / "
        "?2, 1, 1, CASE WHEN p.id % 2 THEN 20.0 + (?1 * ?2 + i) * 0.137 ELSE 100000 + ?1 * ?2 + i "
        "END FROM points p CROSS JOIN n",
        -1, &hour, nullptr);
    for (int h = 0; h < HOURS; h++)
    {
        sqlite3_bind_int(hour, 1, h);
        sqlite3_bind_int(hour, 2, hour_rows);
        if (sqlite3_step(hour) != SQLITE_DONE)
        {
            log_error("%s", sqlite3_errmsg(db));
            return 1;
        }
        sqlite3_reset(hour);
    }
    sqlite3_finalize(hour);
    sqlite3_close(db);
    int64_t rows = ask("SELECT COUNT(*) FROM tag_values_history");
    int64_t bytes = (ask("PRAGMA page_count") - empty) * ask("PRAGMA page_size");
    log_output("%d values, %d%% change a second, 30 days: %lld rows, %.2f GB, %.1f bytes each",
               values, percent, (long long)rows, (double)bytes / 1e9,
               (double)bytes / (double)rows);
    return 0;
}
