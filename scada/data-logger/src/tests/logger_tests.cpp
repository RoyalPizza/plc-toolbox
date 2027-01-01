// data-logger-tests.exe: the logger without a PLC. First what it decides, with made-up values and
// times, then the whole loop and its file against fake_bulk. Exit code 1 if anything failed.
//
//     data-logger-tests big <million rows>    what logging costs on a file with so many already
//     data-logger-tests big <million rows> delete     and while all of them are deleted
// The program itself is tested against data-logger-sim by end_to_end.cpp.

#include "decide.hpp"
#include "fake_bulk.hpp"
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
static int measure_big(int million_rows, bool delete_old);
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

static void test_changed()
{
    check(decide_fold("\\Main.List[007,010].X0") == decide_fold("program:MAIN.list[7,10].x0") &&
              decide_fold("A[0]") == "a[0]" && decide_fold("A[00]") == "a[0]",
          "names that are one tag to the PLC");
    check(decide_is_under("pump1.speed", "pump1") && !decide_is_under("pump10", "pump1"),
          "a member, and a tag that only begins the same");
    check(!decide_changed(whole(5), whole(5), 0), "the same number");
    check(decide_changed(whole(5), whole(6), 0), "another number");
    check(decide_changed(whole(5), whole(6), 10), "a deadband is not for whole numbers");
    check(decide_changed(whole(1LL << 40), whole((1LL << 40) + 1), 0), "a large LINT");
    check(decide_changed(text("a"), text("b"), 0) && !decide_changed(text("a"), text("a"), 0),
          "strings");
    check(decide_changed(whole(5), bad(whole(5)), 0) && decide_changed(bad(whole(5)), whole(5), 0),
          "quality");
    check(!decide_changed(bad(whole(5)), bad(whole(6)), 0), "bad after bad is nothing new");
    check(decide_changed(whole(1), real(1), 0), "another type");
    check(decide_changed(real(1.0), real(1.0001), 0), "without a deadband every change counts");
    check(!decide_changed(real(1.0), real(1.4), 0.5), "within the deadband");
    check(decide_changed(real(1.0), real(1.5), 0.5), "exactly the deadband");
    check(decide_changed(real(1.0), bad(real(1.0)), 0.5), "quality passes the deadband");
    check(!decide_changed(real(NAN), real(NAN), 0), "NaN after NaN is no change");
    check(decide_changed(real(NAN), real(1), 9) && decide_changed(real(1), real(NAN), 9),
          "to and from NaN is");
    check(!decide_changed(real(INFINITY), real(INFINITY), 0.5), "infinity after infinity");
    check(decide_changed(real(1), real(INFINITY), 0.5), "to infinity");

    // A drift in steps smaller than the deadband still gets logged.
    double last = 0.0;
    int logged = 0;
    for (int i = 1; i <= 1000; i++)
    {
        if (decide_changed(real(last), real(i * 0.01), 0.5))
        {
            last = i * 0.01;
            logged++;
        }
    }
    check(logged >= 19 && logged <= 20, "a slow drift is logged once per deadband");
    check(decide_stamp(T, T + 5) == T + 5 && decide_stamp(T, T - 1000) == T + 1,
          "time never goes back");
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
    int64_t id = 0;
    bool ok = store_open(store, PATH, StoreUse::CONFIGURE) && store_add_alarm(store, 1, alarm, id);
    store_close(store);
    return ok ? id : 0;
}

// One number out of the file, by SQL. -1 if there is none.
static int64_t ask(const char* sql)
{
    sqlite3* db = nullptr;
    sqlite3_stmt* statement = nullptr;
    int64_t answer = -1;
    sqlite3_open(PATH, &db);
    if (sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) != SQLITE_OK)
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
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 1") == 3, "1, 2, bad");
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 2") == 2, "a name, bad");
    check(ask("SELECT value = 'Zo\xC3\xAB''s \"label\"' FROM history WHERE point_id = 2 "
              "ORDER BY t LIMIT 1") == 1,
          "a string is kept as it was");
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 3") == 4, "20.5, 90, bad, 91");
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
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 3") == 6, "a gap, then 91 again");
    int64_t gap = ask("SELECT t FROM history WHERE point_id = 3 AND good = 0 "
                      "ORDER BY t DESC LIMIT 1");
    check(gap == alive + 1, "the gap starts when the logger was last alive");
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 1") == 3,
          "what was bad already gets no second gap");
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
    std::string gap_at = "SELECT good FROM history WHERE point_id = 3 AND t = ";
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
    check(ask("SELECT COUNT(*) FROM history") == 2, "and logged once");
    check(ask("SELECT error = 'no such tag' FROM tags WHERE name = 'Gone'") == 1,
          "a tag that is not there says so");

    // The program changed: members in another order, one gone, one new, one of another type.
    fake_bulk_layout(bulk, { leaf("Pump.Extra", whole(0)), leaf("Pump.Speed", real(0)) });
    fake_bulk_set(bulk, "Pump.Extra", whole(77));
    fake_bulk_set(bulk, "Pump.Speed", real(10.5));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM points") == 3, "a new member is a new point");
    check(ask("SELECT COUNT(*) FROM history v JOIN points p ON p.id = v.point_id "
              "WHERE p.name = 'Pump.Speed'") == 2 &&
              ask("SELECT value = 10.5 FROM history v JOIN points p ON p.id = v.point_id "
                  "WHERE p.name = 'Pump.Speed' ORDER BY t DESC LIMIT 1") == 1,
          "a member keeps its history when it moves");
    check(ask("SELECT type FROM points WHERE name = 'Pump.Speed'") == (int)BulkType::REAL,
          "its new type is kept");
    check(ask("SELECT good FROM history v JOIN points p ON p.id = v.point_id "
              "WHERE p.name = 'Pump.Run' ORDER BY t DESC LIMIT 1") == 0,
          "one that is gone goes bad");
    fake_bulk_layout(bulk, { leaf("Pump.Run", whole(0)) });
    fake_bulk_set(bulk, "Pump.Run", whole(1));
    pass(logger);
    flush(logger);
    check(ask("SELECT COUNT(*) FROM points") == 3 &&
              ask("SELECT COUNT(*) FROM history v JOIN points p ON p.id = v.point_id "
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
    check(!logger.write_failed && ask("SELECT COUNT(*) FROM history") == 10 &&
              ask("SELECT COUNT(DISTINCT value) FROM history") == 10,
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
    check(ask("SELECT COUNT(*) FROM history") == 0 && ask("SELECT COUNT(*) FROM tags") == 0,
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
                 "INSERT INTO points SELECT id, 1, name, 1 FROM tags;"
                 "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 10) "
                 "INSERT INTO point_values SELECT id, 1000 * i, 1, 1, i FROM points, n;"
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
    check(ask("SELECT COUNT(*) FROM history v JOIN points p ON p.id = v.point_id "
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
    check(ask("SELECT t FROM history WHERE good = 0") == alive + 1,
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
    check(ask("SELECT COUNT(*) FROM history") == 3, "5, a gap, 5 again");
    int64_t gap = ask("SELECT t FROM history WHERE good = 0");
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
    check(store_write(store, rows.data(), rows.size(), {}, 0, T) && store_plc_now(store, 1, now) &&
              now.up,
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
    check(ask("SELECT COUNT(*) FROM point_values") > 0, "values were moved");
    check(ask("SELECT COUNT(*) FROM recent_values") < TAGS * ROUNDS / 2, "and forgotten after");
    check(ask("SELECT COUNT(*) FROM history WHERE good = 1") == 3 * TAGS * ROUNDS / 2,
          "every one is there once");
    check(ask("SELECT COUNT(*) FROM (SELECT point_id, value, LAG(value) OVER "
              "(PARTITION BY point_id ORDER BY t) AS before FROM history WHERE good = 1) "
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
    check((int)rows.size() == 3 * ROUNDS / 2 + 2 && rows.back().time_ms == points[0].last_ms &&
              rows.back().value.integer == points[0].last.integer,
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
    check(ask("SELECT value FROM history WHERE point_id = 1 ORDER BY t DESC LIMIT 1") == 5000,
          "it goes on after");
    check(ask("SELECT good FROM history WHERE point_id = 1 ORDER BY t LIMIT 1 OFFSET 1") == 0,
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
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_remove_tag(store, 1) &&
              store_end_unwatched_alarms(store, plc_wall_ms()),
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
    check(rows.size() == 2 && decide_value_text(rows[0].value) == "\"twelve\"" &&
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
        "INSERT INTO points VALUES (1, 1, 'Busy', 1), (2, 1, 'Steady', 1), (3, 1, 'Young', 1);"
        // 20,000 rows a minute apart, the last of them 5 days old; one value from long ago; one
        // new
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 20000) "
        "INSERT INTO point_values SELECT 1, " +
        std::to_string(now - 5 * DAY) +
        " - 60000 * (20000 - i), 1, 1, i FROM n;"
        "INSERT INTO point_values VALUES (2, 1000, 1, 1, 77);"
        "INSERT INTO point_values VALUES (3, " +
        std::to_string(now - DAY) +
        ", 1, 1, 5);"
        "INSERT INTO alarm_events VALUES (1, 1000, 1, 1, 2000, 1), (1, 3000, 1, 1, " +
        b +
        " + 60000, 1),"
        " (1, 5000, 1, 1, NULL, NULL);"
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
        ask(("SELECT COUNT(*) FROM history WHERE point_id = 1 AND t <= " + b).c_str());

    Store store;
    StoreOld old;
    Config config;
    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_count_old(store, before, old),
          "count what would go");
    check(old.values == old_rows - 1 && old.all_values == 20002 && old.alarms == 1 &&
              old.states == 2,
          "it is counted right");
    check(store_load_config(store, config) && config.keep_days == 0, "for ever by default");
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
    check(ask("SELECT COUNT(*) FROM history WHERE good = 1") == 20002, "then nothing goes");

    check(store_open(store, PATH, StoreUse::CONFIGURE) && store_set_keep(store, 10), "10 days");
    store_close(store);
    Logger logger;
    logger_start(logger, PATH);
    logger.next_purge_ms = 0;
    for (int i = 0; i < 20; i++)
    {
        flush(logger);
    }
    check(logger.purge_before_ms == 0 && logger.next_purge_ms > plc_monotonic_ms() + 3600000,
          "one round, and the next hours later");
    logger_stop(logger);
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 1 AND good = 1") ==
              20000 - old_rows + 1,
          "old values are gone, but for the newest of them");
    check(ask(("SELECT COUNT(*) FROM history WHERE point_id = 1 AND t <= " + b).c_str()) == 1 &&
              ask(("SELECT value FROM history WHERE point_id = 1 AND t <= " + b).c_str()) ==
                  old_rows,
          "which says what held at that time");
    check(ask("SELECT value FROM history WHERE point_id = 2 AND good = 1") == 77,
          "a value that never changed since is kept, however old");
    check(ask("SELECT COUNT(*) FROM history WHERE point_id = 3 AND good = 1") == 1,
          "a young one too");
    check(ask("SELECT COUNT(*) FROM alarm_events") == 2 &&
              ask("SELECT COUNT(*) FROM alarm_events WHERE began = 1000") == 0,
          "an alarm that ended before is gone, one that ended since or is on is not");
    check(ask("SELECT COUNT(*) FROM plc_states") == 2 &&
              ask("SELECT MIN(t) FROM plc_states") == 3000,
          "of a PLC's states the one that held then is kept, and what came after");
}

// 30,000 values of which a tenth change every second, 20 minutes of it as fast as it goes, on a
// file with years in it. The second ten minutes are measured: by then rows are moved as well as
// written.
static int measure_big(int million_rows, bool delete_old)
{
    constexpr int TAGS = 30000;
    constexpr int SECONDS = 600;
    constexpr int WRITES_A_SECOND = 4;
    std::vector<std::string> names;
    std::vector<BulkLeaf> leaves;
    for (int i = 0; i < TAGS; i++)
    {
        names.push_back("Tag_" + std::to_string(100000 + i));
        leaves.push_back(leaf(names.back().c_str(), whole(0)));
    }
    make_file(names);
    sqlite3* db = nullptr;
    sqlite3_open(PATH, &db);
    std::string fill =
        "PRAGMA synchronous = OFF; BEGIN;"
        "INSERT INTO points SELECT id, 1, name, 1 FROM tags;"
        "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < " +
        std::to_string(million_rows * 1000000LL / TAGS) +
        ") INSERT INTO point_values SELECT p.id, 1600000000000 + 10000 * i, 1, 1, i "
        "FROM points p CROSS JOIN n;"
        "INSERT INTO runs (started, alive) VALUES (1, 1);"
        "COMMIT; PRAGMA wal_checkpoint(TRUNCATE)";
    sqlite3_exec(db, fill.c_str(), nullptr, nullptr, nullptr);
    sqlite3_close(db);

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
    for (int second = 0; second < 2 * SECONDS; second++)
    {
        if (second == SECONDS)
        {
            GetProcessIoCounters(GetCurrentProcess(), &before);
            logger.counts = LoggerCounts();
            total_ms = 0;
        }
        int64_t from = plc_monotonic_ms();
        for (int part = 0; part < WRITES_A_SECOND; part++)
        {
            for (int i = second % 10 + 10 * part; i < TAGS; i += 10 * WRITES_A_SECOND)
            {
                fake_bulk_set_leaf(bulk, i, whole(second));
            }
            flush(logger);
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
    log_output("%lld rows in %d s of logging: %.1f ms a write, longest %d ms, memory %.0f MB",
               (long long)logger.counts.changes, SECONDS,
               (double)total_ms / SECONDS / WRITES_A_SECOND, logger.counts.longest_write_ms,
               (double)memory.PeakWorkingSetSize / 1e6);
    log_output("written to disk: %.1f KB a second, %.0f GB a day", written / SECONDS / 1e3,
               written / SECONDS * 86400.0 / 1e9);
    logger_stop(logger);

    start = plc_monotonic_ms();
    Logger again;
    logger_start(again, PATH);
    log_output("started again in %d ms, %lld rows in the recent table",
               (int)(plc_monotonic_ms() - start),
               (long long)ask("SELECT COUNT(*) FROM recent_values"));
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
        if (caught_up_s == 0 && second > 0 && logger.purge_before_ms == 0)
        {
            caught_up_s = second;
            log_output("%d of %d passes over 50 ms. Longest step of deleting %d ms, longest write %d ms",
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
