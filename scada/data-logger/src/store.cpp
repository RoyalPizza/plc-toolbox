#include "store.hpp"

#include "utf8.hpp"

#include "sqlite3.h"

#include <windows.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#define SCHEMA_VERSION 3

constexpr int ROW_KINDS = 11;
constexpr int READ_BUSY_MS = 2000; // the logger never waits; a person looking may
constexpr int LOCK_TRIES = 10;     // half a second, for another command that is just finishing
constexpr int LOCK_RETRY_MS = 50;

static const char* SCHEMA =
    "CREATE TABLE meta (key TEXT PRIMARY KEY, value) WITHOUT ROWID;"
    "INSERT INTO meta VALUES ('kind', 'datalogger'), ('schema_version', 3), "
    "  ('keep_days', 30), ('keep_alarm_days', 30);"

    "CREATE TABLE plcs ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE COLLATE NOCASE,"
    "  address TEXT NOT NULL,"
    "  busy_percent INTEGER NOT NULL DEFAULT 0);"

    "CREATE TABLE groups ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  period_ms INTEGER NOT NULL,"
    "  UNIQUE (plc_id, name));"

    "CREATE TABLE tags ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  group_id INTEGER NOT NULL REFERENCES groups(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  type TEXT NOT NULL DEFAULT '',"     // as last seen in the PLC; never by hand
    "  status INTEGER NOT NULL DEFAULT 0," // as in status_codes
    "  error TEXT NOT NULL DEFAULT '',"
    "  UNIQUE (group_id, name));"

    "CREATE TABLE deadbands ("
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  amount REAL NOT NULL,"
    "  problem TEXT NOT NULL DEFAULT '',"
    "  PRIMARY KEY (plc_id, name)) WITHOUT ROWID;"

    "CREATE TABLE points ("
    "  id INTEGER PRIMARY KEY,"
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  tag_id INTEGER REFERENCES tags(id) ON DELETE SET NULL," // null when no tag asks for it
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  type INTEGER NOT NULL,"
    "  history INTEGER NOT NULL DEFAULT 1," // whether one is kept
    "  UNIQUE (plc_id, name));"
    "CREATE INDEX points_tag ON points(tag_id);"

    // Where values stay, together by point, so that a point's history is read in one piece.
    "CREATE TABLE tag_values_history ("
    "  point_id INTEGER NOT NULL REFERENCES points(id) ON DELETE CASCADE,"
    "  t INTEGER NOT NULL,"
    "  type INTEGER NOT NULL,"
    "  status INTEGER NOT NULL,"
    "  value,"
    "  PRIMARY KEY (point_id, t)) WITHOUT ROWID;"

    // Where they are written first, one after the other. See D6 in the design.
    "CREATE TABLE tag_values_recent ("
    "  id INTEGER PRIMARY KEY,"
    "  point_id INTEGER NOT NULL,"
    "  t INTEGER NOT NULL,"
    "  type INTEGER NOT NULL,"
    "  status INTEGER NOT NULL,"
    "  value);"

    "CREATE TABLE plc_states ("
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  t INTEGER NOT NULL,"
    "  up INTEGER NOT NULL,"
    "  mode INTEGER NOT NULL,"
    "  error TEXT NOT NULL);"
    "CREATE INDEX plc_states_plc ON plc_states(plc_id);"

    "CREATE TABLE runs ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  started INTEGER NOT NULL,"
    "  alive INTEGER NOT NULL);";

static const char* LIVE_SCHEMA =
    // What was set by hand for a name and everything under it: null where nothing was.
    "CREATE TABLE history_names ("
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  history INTEGER,"   // 1 kept, 0 not
    "  keep_days INTEGER," // 0 for ever
    "  problem TEXT NOT NULL DEFAULT '',"
    "  PRIMARY KEY (plc_id, name)) WITHOUT ROWID;"

    // How everything is now. The value is the last good one, whatever the status says.
    "CREATE TABLE tag_values_live ("
    "  point_id INTEGER PRIMARY KEY REFERENCES points(id) ON DELETE CASCADE,"
    "  value,"
    "  status INTEGER NOT NULL,"
    "  changed INTEGER," // the value; null when there never was one
    "  status_changed INTEGER);";

static const char* ALARM_SCHEMA =
    "CREATE TABLE alarm_severities ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE COLLATE NOCASE,"
    "  color TEXT NOT NULL);" // #RRGGBB
    "INSERT INTO alarm_severities VALUES "
    "  (1, 'Low', '#5B8DEF'), (2, 'Medium', '#FFB627'), (3, 'High', '#FF5A3C');"

    "CREATE TABLE alarms ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  tag TEXT NOT NULL COLLATE NOCASE,"
    "  bit INTEGER," // null for an alarm on the value itself
    "  kind INTEGER NOT NULL,"
    "  low REAL NOT NULL, high REAL NOT NULL,"
    "  deadband REAL NOT NULL,"
    "  delay_ms INTEGER NOT NULL,"
    "  severity_id INTEGER NOT NULL REFERENCES alarm_severities(id),"
    "  title TEXT NOT NULL,"
    "  description TEXT NOT NULL DEFAULT '',"
    "  problem TEXT NOT NULL DEFAULT '');"

    // An alarm that is on is in the first, and when it clears it moves to the second, where it
    // never changes. Flat: each has its own copy of what the alarm was when it began, so that the
    // past does not change with an alarm, nor go with it.
    "CREATE TABLE alarms_active ("
    "  alarm_id INTEGER PRIMARY KEY,"
    "  began INTEGER NOT NULL,"
    "  plc TEXT NOT NULL,"
    "  tag TEXT NOT NULL,"
    "  bit INTEGER,"
    "  title TEXT NOT NULL,"
    "  description TEXT NOT NULL,"
    "  severity TEXT NOT NULL,"
    "  color TEXT NOT NULL,"
    "  value,"
    "  value_type INTEGER NOT NULL);"
    "CREATE TABLE alarm_history ("
    "  id INTEGER PRIMARY KEY,"
    "  alarm_id INTEGER NOT NULL,"
    "  began INTEGER NOT NULL,"
    "  ended INTEGER NOT NULL,"
    "  end_seen INTEGER NOT NULL," // 0: it had ended already when somebody looked
    "  plc TEXT NOT NULL,"
    "  tag TEXT NOT NULL,"
    "  bit INTEGER,"
    "  title TEXT NOT NULL,"
    "  description TEXT NOT NULL,"
    "  severity TEXT NOT NULL,"
    "  color TEXT NOT NULL,"
    "  value,"
    "  value_type INTEGER NOT NULL);"
    "CREATE INDEX alarm_history_ended ON alarm_history(ended);"
    "CREATE INDEX alarm_history_alarm ON alarm_history(alarm_id, ended);";

static const char* CLEAR_ALARM =
    "INSERT INTO alarm_history (alarm_id, began, ended, end_seen, plc, tag, bit, title, "
    "description, severity, color, value, value_type) "
    "SELECT alarm_id, began, MAX(?2, began + 1), ?3, plc, tag, bit, title, description, severity, "
    "color, value, value_type FROM alarms_active WHERE alarm_id = ?1";

// Both tables of values, for anybody who reads the file. A moved row can be in the two for a
// while.
static const char* HISTORY_VIEW =
    "CREATE VIEW tag_values AS "
    "  SELECT point_id, t, type, status, value FROM tag_values_history"
    "  UNION ALL SELECT point_id, t, type, status, value FROM tag_values_recent r"
    "  WHERE NOT EXISTS (SELECT 1 FROM tag_values_history v WHERE v.point_id = r.point_id AND v.t "
    "= "
    "r.t)";

// By RowKind.
static const char* ROW_SQL[ROW_KINDS] = {
    "INSERT INTO points (id, plc_id, name, type, tag_id, history) VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
    "UPDATE points SET name = ?3, type = ?4, tag_id = ?5, history = ?6 WHERE id = ?1",
    "INSERT INTO tag_values_recent (id, point_id, t, type, status, value) VALUES (?1, ?2, ?3, ?4, "
    "?5, "
    "?6)",
    "INSERT OR IGNORE INTO alarms_active (alarm_id, began, plc, tag, bit, title, description, "
    "severity, color, value, value_type) "
    "SELECT a.id, ?2, p.name, a.tag, a.bit, a.title, a.description, s.name, s.color, ?3, ?4 "
    "FROM alarms a JOIN plcs p ON p.id = a.plc_id JOIN alarm_severities s ON s.id = a.severity_id "
    "WHERE a.id = ?1",
    "DELETE FROM alarms_active WHERE alarm_id = ?1", // after CLEAR_ALARM
    "INSERT INTO plc_states (plc_id, t, up, mode, error) VALUES (?1, ?2, ?3, ?4, ?5)",
    "UPDATE tags SET status = ?2, error = ?3 WHERE id = ?1",
    "UPDATE tags SET type = ?2 WHERE id = ?1",
    "UPDATE alarms SET problem = ?2 WHERE id = ?1",
    "UPDATE deadbands SET problem = ?2 WHERE plc_id = ?1 AND name = ?3",
    "UPDATE history_names SET problem = ?2 WHERE plc_id = ?1 AND name = ?3",
};

// Values that no tag asks for any more, but for those with a history.
static const char* FORGET_POINTS =
    "DELETE FROM points WHERE tag_id IS NULL AND NOT EXISTS "
    "(SELECT 1 FROM tag_values_history v WHERE v.point_id = points.id) "
    "AND id NOT IN (SELECT point_id FROM tag_values_recent)";

static const char* INSERT_ALARM =
    "INSERT INTO alarms (plc_id, tag, bit, kind, low, high, deadband, delay_ms, severity_id, "
    "title, description) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)";

static std::string last_error = "no error";

static bool fail(const char* format, ...);
static bool fail_db(Store& store);
static bool execute(Store& store, const char* sql);
static sqlite3_stmt* prepare(Store& store, const char* sql);
static bool finish(Store& store, sqlite3_stmt* statement);
static bool run_with_id(Store& store, const char* sql, int64_t id);
static void bind_text(sqlite3_stmt* statement, int index, const std::string& text);
static void bind_value(sqlite3_stmt* statement, int index, const BulkValue& value);
static std::string column_text(sqlite3_stmt* statement, int column);
static int column_or(sqlite3_stmt* statement, int column, int if_null);
static bool set_history_part(Store& store, const char* sql, int64_t plc_id,
                             const std::string& name, int value);
static void column_value(sqlite3_stmt* statement, int column, BulkValue& value);
static void read_alarm(sqlite3_stmt* statement, int column, Alarm& alarm);
static bool bind_row(sqlite3_stmt* statement, const Row& row, int64_t recent_id);
static bool step_once(sqlite3_stmt* statement);
static bool write_live(sqlite3_stmt* statement, const Point& point);
static void read_event(sqlite3_stmt* statement, AlarmRow& row);
static int64_t next_run_id(Store& store);
static bool ask_number(sqlite3_stmt* statement, int64_t& number);
static bool commit(Store& store, bool ok);
static bool set_meta(Store& store, const char* key, int value);
static bool end_alarm(Store& store, int64_t alarm_id, int64_t now_ms);
static void take_last(sqlite3_stmt* statement, int column, Point& point);
static void* take_lock(const char* path);
static bool check_kind(Store& store, const char* path, StoreUse use);
static bool write_status_codes(Store& store);
static bool upgrade_from_2(Store& store);
static bool make_titles(Store& store);
static bool go_on_removing(Store& store);
static bool remove_in_steps(Store& store, const char* sql, int64_t plc_id);
static bool tidy_names(Store& store);
static bool merge_names(Store& store, const char* select, const char* change);
static bool end_unwatched_alarms(Store& store, int64_t now_ms);
static bool write_alarm(Store& store, sqlite3_stmt* statement, int64_t id, const Alarm& alarm);
static int take_match(const Config& config, std::vector<int>& same_name, const Alarm& alarm,
                      int looseness);

const char* store_error()
{
    return last_error.c_str();
}

bool store_create(const char* path)
{
    if (GetFileAttributesW(utf8_to_wide(path).c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        return fail("'%s' exists already", path);
    }

    Store store;
    bool ok = sqlite3_open(path, &store.db) == SQLITE_OK || fail_db(store);
    ok = ok && execute(store, "PRAGMA journal_mode = WAL") && execute(store, "BEGIN") &&
         execute(store, SCHEMA) && execute(store, LIVE_SCHEMA) && execute(store, ALARM_SCHEMA) &&
         execute(store, HISTORY_VIEW) && write_status_codes(store) && execute(store, "COMMIT");
    store_close(store);
    return ok;
}

bool store_open(Store& store, const char* path, StoreUse use)
{
    if (GetFileAttributesW(utf8_to_wide(path).c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        return fail("there is no file '%s'", path);
    }
    if (use != StoreUse::READ)
    {
        store.lock = take_lock(path);
        for (int i = 0; i < LOCK_TRIES && store.lock == INVALID_HANDLE_VALUE; i++)
        {
            Sleep(LOCK_RETRY_MS);
            store.lock = take_lock(path);
        }
        if (store.lock == INVALID_HANDLE_VALUE)
        {
            store.lock = nullptr;
            return fail("'%s' is in use: a logger is running on it, or its setup is being changed",
                        path);
        }
    }

    // Read-write even to look: SQLite needs it for a file in WAL mode that nobody else has open.
    if (sqlite3_open_v2(path, &store.db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK)
    {
        fail_db(store);
        store_close(store);
        return false;
    }
    sqlite3_busy_timeout(store.db, READ_BUSY_MS);
    if (!check_kind(store, path, use) || !execute(store, "PRAGMA foreign_keys = ON") ||
        !execute(store, "PRAGMA synchronous = NORMAL"))
    {
        store_close(store);
        return false;
    }
    if (use != StoreUse::READ && (!go_on_removing(store) || !tidy_names(store)))
    {
        store_close(store);
        return false;
    }
    return true;
}

void store_close(Store& store)
{
    for (sqlite3_stmt* statement : store.statements)
    {
        sqlite3_finalize(statement);
    }
    store.statements.clear();
    for (sqlite3_stmt** statement :
         { &store.alive, &store.move, &store.live, &store.clear_alarm, &store.forget,
           &store.purge_newest, &store.purge_cut, &store.purge })
    {
        sqlite3_finalize(*statement);
        *statement = nullptr;
    }
    sqlite3_close(store.db);
    store.db = nullptr;
    if (store.lock != nullptr)
    {
        CloseHandle((HANDLE)store.lock);
        store.lock = nullptr;
    }
}

bool store_load_config(Store& store, Config& config)
{
    config = Config();
    std::unordered_map<int64_t, int> plc_index;
    std::unordered_map<int64_t, int> group_index;

    sqlite3_stmt* statement = prepare(store, "SELECT id, name, address FROM plcs ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigPlc plc;
        plc.id = sqlite3_column_int64(statement, 0);
        plc.name = column_text(statement, 1);
        plc.address = column_text(statement, 2);
        plc_index[plc.id] = (int)config.plcs.size();
        config.plcs.push_back(plc);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT id, plc_id, name, period_ms FROM groups ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigGroup group;
        group.id = sqlite3_column_int64(statement, 0);
        group.plc = plc_index[sqlite3_column_int64(statement, 1)];
        group.name = column_text(statement, 2);
        group.period_ms = sqlite3_column_int(statement, 3);
        group_index[group.id] = (int)config.groups.size();
        config.groups.push_back(group);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement =
        prepare(store, "SELECT id, group_id, name, status, error, type FROM tags ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigTag tag;
        tag.id = sqlite3_column_int64(statement, 0);
        tag.group = group_index[sqlite3_column_int64(statement, 1)];
        tag.name = column_text(statement, 2);
        tag.status = (LogStatus)sqlite3_column_int(statement, 3);
        tag.error = column_text(statement, 4);
        tag.type = column_text(statement, 5);
        config.tags.push_back(tag);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT (SELECT value FROM meta WHERE key = 'keep_days'), "
                               "(SELECT value FROM meta WHERE key = 'keep_alarm_days')");
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        config.keep_days = sqlite3_column_int(statement, 0);
        config.keep_alarm_days = sqlite3_column_int(statement, 1);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT plc_id, name, amount, problem FROM deadbands");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigDeadband deadband;
        deadband.plc = plc_index[sqlite3_column_int64(statement, 0)];
        deadband.name = column_text(statement, 1);
        deadband.amount = sqlite3_column_double(statement, 2);
        deadband.problem = column_text(statement, 3);
        config.deadbands.push_back(deadband);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement =
        prepare(store, "SELECT plc_id, name, history, keep_days, problem FROM history_names");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigHistory history;
        history.plc = plc_index[sqlite3_column_int64(statement, 0)];
        history.name = column_text(statement, 1);
        history.history = column_or(statement, 2, -1);
        history.days = column_or(statement, 3, -1);
        history.problem = column_text(statement, 4);
        config.histories.push_back(history);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT id, name, color FROM alarm_severities ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        AlarmSeverity severity;
        severity.id = sqlite3_column_int64(statement, 0);
        severity.name = column_text(statement, 1);
        severity.color = column_text(statement, 2);
        config.severities.push_back(severity);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT plc_id, id, tag, bit, kind, low, high, deadband, delay_ms, "
                               "severity_id, title, description, problem FROM alarms ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Alarm alarm;
        alarm.plc = plc_index[sqlite3_column_int64(statement, 0)];
        read_alarm(statement, 1, alarm);
        alarm.problem = column_text(statement, 12);
        config.alarms.push_back(alarm);
    }
    return finish(store, statement);
}

bool store_load_points(Store& store, const Config& config, std::vector<Point>& points)
{
    points.clear();
    std::unordered_map<int64_t, int> plc_index;
    for (size_t i = 0; i < config.plcs.size(); i++)
    {
        plc_index[config.plcs[i].id] = (int)i;
    }

    sqlite3_stmt* statement = prepare(
        store, "SELECT p.id, p.plc_id, p.name, p.type, p.tag_id, p.history, v.value, "
               "v.status, v.changed, v.status_changed "
               "FROM points p LEFT JOIN tag_values_live v ON v.point_id = p.id ORDER BY p.id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Point point;
        point.id = sqlite3_column_int64(statement, 0);
        point.plc = plc_index[sqlite3_column_int64(statement, 1)];
        point.name = column_text(statement, 2);
        point.type = (BulkType)sqlite3_column_int(statement, 3);
        point.tag_id = sqlite3_column_int64(statement, 4);
        point.history = sqlite3_column_int(statement, 5) != 0;
        point.live.type = point.type;
        column_value(statement, 6, point.live);
        point.live_status = (LogStatus)sqlite3_column_int(statement, 7);
        point.changed_ms = sqlite3_column_int64(statement, 8);
        point.live.good = point.changed_ms != 0;
        point.status_changed_ms = sqlite3_column_int64(statement, 9);
        point.last.type = point.type;
        points.push_back(point);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT t, type, status, value FROM tag_values_history "
                               "WHERE point_id = ?1 ORDER BY t DESC LIMIT 1");
    std::unordered_map<int64_t, size_t> by_id;
    for (size_t i = 0; statement != nullptr && i < points.size(); i++)
    {
        by_id[points[i].id] = i;
        sqlite3_bind_int64(statement, 1, points[i].id);
        if (sqlite3_step(statement) == SQLITE_ROW)
        {
            take_last(statement, 0, points[i]);
        }
        if (sqlite3_reset(statement) != SQLITE_OK)
        {
            break;
        }
    }
    if (!finish(store, statement))
    {
        return false;
    }

    // Times of a point only go up, so what was moved already is not later than its last one.
    statement = prepare(
        store, "SELECT t, type, status, value, id, point_id FROM tag_values_recent ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        store.next_recent_id = sqlite3_column_int64(statement, 4) + 1;
        auto point = by_id.find(sqlite3_column_int64(statement, 5));
        if (point != by_id.end() &&
            (!points[point->second].have_last ||
             sqlite3_column_int64(statement, 0) > points[point->second].last_ms))
        {
            take_last(statement, 0, points[point->second]);
            points[point->second].recent_ids.push_back(sqlite3_column_int64(statement, 4));
        }
    }
    return finish(store, statement);
}

bool store_load_open_alarms(Store& store, std::vector<OpenAlarm>& alarms)
{
    alarms.clear();
    sqlite3_stmt* statement = prepare(store, "SELECT alarm_id, began FROM alarms_active");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        alarms.push_back(
            { sqlite3_column_int64(statement, 0), sqlite3_column_int64(statement, 1) });
    }
    return finish(store, statement);
}

bool store_last_alive(Store& store, int64_t& alive_ms)
{
    alive_ms = 0;
    sqlite3_stmt* statement = prepare(store, "SELECT alive FROM runs ORDER BY id DESC LIMIT 1");
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        alive_ms = sqlite3_column_int64(statement, 0);
    }
    return finish(store, statement);
}

bool store_begin_run(Store& store, int64_t now_ms)
{
    store.run_id = 0;
    store.started_ms = now_ms;
    for (const char* sql : ROW_SQL)
    {
        sqlite3_stmt* statement = prepare(store, sql);
        if (statement == nullptr)
        {
            return fail_db(store);
        }
        store.statements.push_back(statement);
    }
    store.alive = prepare(store, "INSERT INTO runs (id, started, alive) VALUES (?1, ?2, ?3) "
                                 "ON CONFLICT (id) DO UPDATE SET alive = ?3");
    store.move = prepare(store, "INSERT OR IGNORE INTO tag_values_history "
                                "SELECT point_id, t, type, status, value FROM tag_values_recent "
                                "WHERE id = ?1");
    store.live = prepare(store, "INSERT INTO tag_values_live VALUES (?1, ?2, ?3, ?4, ?5) "
                                "ON CONFLICT (point_id) DO UPDATE SET value = ?2, status = ?3, "
                                "changed = ?4, status_changed = ?5");
    store.clear_alarm = prepare(store, CLEAR_ALARM);
    store.forget = prepare(store, "DELETE FROM tag_values_recent WHERE id < ?1");
    store.purge_newest =
        prepare(store, "SELECT MAX(t) FROM tag_values_history WHERE point_id = ?1 AND t <= ?2");
    store.purge_cut =
        prepare(store, "SELECT t FROM tag_values_history WHERE point_id = ?1 AND t < ?2 "
                       "ORDER BY t LIMIT 1 OFFSET ?3");
    store.purge = prepare(store, "DELETE FROM tag_values_history WHERE point_id = ?1 AND t < ?2");
    if (store.live == nullptr || store.clear_alarm == nullptr)
    {
        return fail_db(store);
    }
    if (store.alive == nullptr || store.move == nullptr || store.forget == nullptr ||
        store.purge_newest == nullptr || store.purge_cut == nullptr || store.purge == nullptr)
    {
        return fail_db(store);
    }
    sqlite3_busy_timeout(store.db, 0); // from here on nothing may hold up the loop
    return execute(store, "PRAGMA cache_size = -32000");
}

bool store_write(Store& store, const Row* rows, size_t count,
                 const std::vector<const Point*>& live, const std::vector<StoreMove>& moves,
                 int64_t keep_from, int64_t alive_ms)
{
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }

    bool ok = true;
    int64_t recent_id = store.next_recent_id;
    for (size_t i = 0; ok && i < count; i++)
    {
        sqlite3_stmt* statement = store.statements[(size_t)rows[i].kind];
        if (rows[i].kind == RowKind::ALARM_ENDED)
        {
            sqlite3_bind_int64(store.clear_alarm, 1, rows[i].id);
            sqlite3_bind_int64(store.clear_alarm, 2, rows[i].end_ms);
            sqlite3_bind_int(store.clear_alarm, 3, rows[i].flag ? 1 : 0);
            ok = step_once(store.clear_alarm);
        }
        ok = ok && bind_row(statement, rows[i], recent_id) && step_once(statement);
        recent_id += rows[i].kind == RowKind::VALUE ? 1 : 0;
    }
    for (size_t i = 0; ok && i < live.size(); i++)
    {
        ok = write_live(store.live, *live[i]);
    }
    for (size_t i = 0; ok && i < moves.size(); i++)
    {
        for (size_t k = 0; ok && k < moves[i].recent_ids.size(); k++)
        {
            sqlite3_bind_int64(store.move, 1, moves[i].recent_ids[k]);
            ok = step_once(store.move);
        }
    }
    if (ok && keep_from > 0)
    {
        sqlite3_bind_int64(store.forget, 1, keep_from);
        ok = step_once(store.forget);
    }

    int64_t run_id = store.run_id;
    if (ok && run_id == 0)
    {
        run_id = next_run_id(store);
        ok = run_id > 0;
    }
    if (ok)
    {
        sqlite3_bind_int64(store.alive, 1, run_id);
        sqlite3_bind_int64(store.alive, 2, store.started_ms);
        sqlite3_bind_int64(store.alive, 3, alive_ms);
        ok = step_once(store.alive);
    }
    if (!commit(store, ok))
    {
        return false;
    }
    store.run_id = run_id;
    store.next_recent_id = recent_id;
    return true;
}

bool store_write_busy(Store& store, int64_t plc_id, int busy_percent)
{
    sqlite3_stmt* statement = prepare(store, "UPDATE plcs SET busy_percent = ?2 WHERE id = ?1");
    sqlite3_bind_int64(statement, 1, plc_id);
    sqlite3_bind_int(statement, 2, busy_percent);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_purge_values(Store& store, const std::vector<StoreLimit>& limits, int max_rows,
                        size_t& done, int64_t& deleted)
{
    done = 0;
    deleted = 0;
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    bool ok = true;
    while (ok && done < limits.size() && deleted < max_rows)
    {
        int64_t newest = 0;
        int64_t cut = 0;
        sqlite3_bind_int64(store.purge_newest, 1, limits[done].point_id);
        sqlite3_bind_int64(store.purge_newest, 2, limits[done].before_ms);
        ok = ask_number(store.purge_newest, newest);
        if (ok && newest != 0)
        {
            // All before the newest, or as many as there is room for.
            sqlite3_bind_int64(store.purge_cut, 1, limits[done].point_id);
            sqlite3_bind_int64(store.purge_cut, 2, newest);
            sqlite3_bind_int64(store.purge_cut, 3, max_rows - deleted);
            ok = ask_number(store.purge_cut, cut);
            sqlite3_bind_int64(store.purge, 1, limits[done].point_id);
            sqlite3_bind_int64(store.purge, 2, cut != 0 ? cut : newest);
            ok = ok && step_once(store.purge);
            deleted += ok ? sqlite3_changes(store.db) : 0;
        }
        done += cut == 0 ? 1 : 0;
    }
    return commit(store, ok);
}

bool store_purge_events(Store& store, const Config& config, int64_t alarms_before_ms,
                        int64_t states_before_ms, int max_rows, int64_t& deleted)
{
    deleted = 0;
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    sqlite3_stmt* statement =
        prepare(store, "DELETE FROM alarm_history WHERE id IN "
                       "(SELECT id FROM alarm_history WHERE ended < ?1 ORDER BY ended LIMIT ?2)");
    sqlite3_bind_int64(statement, 1, alarms_before_ms);
    sqlite3_bind_int(statement, 2, max_rows);
    sqlite3_step(statement);
    bool ok = finish(store, statement);
    deleted += ok ? sqlite3_changes(store.db) : 0;

    for (size_t i = 0; ok && i < config.plcs.size(); i++)
    {
        statement = prepare(store, "DELETE FROM plc_states WHERE rowid IN "
                                   "(SELECT rowid FROM plc_states WHERE plc_id = ?3 AND t < ?1 "
                                   " AND rowid < (SELECT rowid FROM plc_states WHERE plc_id = ?3 "
                                   "  AND t <= ?1 ORDER BY rowid DESC LIMIT 1) LIMIT ?2)");
        sqlite3_bind_int64(statement, 1, states_before_ms);
        sqlite3_bind_int(statement, 2, max_rows);
        sqlite3_bind_int64(statement, 3, config.plcs[i].id);
        sqlite3_step(statement);
        ok = finish(store, statement);
        deleted += ok ? sqlite3_changes(store.db) : 0;
    }
    return commit(store, ok);
}

bool store_count_old(Store& store, const std::vector<StoreLimit>& limits, int64_t alarms_before_ms,
                     int64_t states_before_ms, StoreOld& old)
{
    old = StoreOld();
    std::unordered_map<int64_t, int64_t> counts; // rows before the limit, by point
    std::unordered_map<int64_t, int64_t> before;
    sqlite3_stmt* statement =
        prepare(store, "SELECT COUNT(*) FROM tag_values_history WHERE point_id = ?1 AND t <= ?2");
    bool ok = statement != nullptr;
    for (size_t i = 0; ok && i < limits.size(); i++)
    {
        sqlite3_bind_int64(statement, 1, limits[i].point_id);
        sqlite3_bind_int64(statement, 2, limits[i].before_ms);
        ok = ask_number(statement, counts[limits[i].point_id]);
        before[limits[i].point_id] = limits[i].before_ms;
    }
    if (!finish(store, statement))
    {
        return false;
    }
    statement = prepare(store, "SELECT point_id, t FROM tag_values_recent");
    while (!limits.empty() && sqlite3_step(statement) == SQLITE_ROW)
    {
        auto limit = before.find(sqlite3_column_int64(statement, 0));
        if (limit != before.end() && sqlite3_column_int64(statement, 1) <= limit->second)
        {
            counts[limit->first]++;
        }
    }
    if (!finish(store, statement))
    {
        return false;
    }
    for (const auto& [point_id, count] : counts)
    {
        old.values += count > 0 ? count - 1 : 0; // the newest of them stays
    }

    statement = prepare(
        store,
        "SELECT (SELECT COUNT(*) FROM alarm_history WHERE ended < ?1), "
        "(SELECT COUNT(*) FROM plc_states s WHERE s.t < ?2 AND s.rowid < "
        " (SELECT MAX(n.rowid) FROM plc_states n WHERE n.plc_id = s.plc_id AND n.t <= ?2))");
    sqlite3_bind_int64(statement, 1, alarms_before_ms);
    sqlite3_bind_int64(statement, 2, states_before_ms);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        old.alarms = sqlite3_column_int64(statement, 0);
        old.states = sqlite3_column_int64(statement, 1);
    }
    return finish(store, statement);
}

std::vector<int> store_days_of(const Config& config, const std::vector<Point>& points)
{
    std::vector<std::unordered_map<std::string, int>> days(config.plcs.size());
    for (const ConfigHistory& history : config.histories)
    {
        if (history.days >= 0)
        {
            days[history.plc][decide_fold(history.name)] = history.days;
        }
    }
    std::vector<int> result;
    for (const Point& point : points)
    {
        int own = decide_longest_part(days[point.plc], decide_fold(point.name));
        result.push_back(own >= 0 ? own : config.keep_days);
    }
    return result;
}

bool store_set_keep(Store& store, int days)
{
    return set_meta(store, "keep_days", days);
}

bool store_set_keep_alarms(Store& store, int days)
{
    return set_meta(store, "keep_alarm_days", days);
}

bool store_load_serve(Store& store, ServeSettings& settings)
{
    settings = ServeSettings();
    sqlite3_stmt* statement = prepare(store, "SELECT key, value FROM meta WHERE key IN "
                                             "('serve_port', 'serve_address', 'live_seconds')");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        std::string key = column_text(statement, 0);
        if (key == "serve_address")
        {
            settings.address = column_text(statement, 1);
        }
        else
        {
            (key == "serve_port" ? settings.port : settings.live_seconds) =
                sqlite3_column_int(statement, 1);
        }
    }
    return finish(store, statement);
}

bool store_set_serve(Store& store, int port, const std::string& address)
{
    sqlite3_stmt* statement =
        prepare(store, "INSERT OR REPLACE INTO meta (key, value) VALUES ('serve_address', ?1)");
    sqlite3_bind_text(statement, 1, address.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_step(statement);
    return finish(store, statement) && set_meta(store, "serve_port", port);
}

bool store_set_live_seconds(Store& store, int seconds)
{
    return set_meta(store, "live_seconds", seconds);
}

bool store_mark_round(Store& store, int64_t round, int64_t list)
{
    sqlite3_stmt* statement = prepare(store, "INSERT OR REPLACE INTO meta (key, value) VALUES "
                                             "('live_round', ?1), ('live_list', ?2)");
    sqlite3_bind_int64(statement, 1, round);
    sqlite3_bind_int64(statement, 2, list);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_read_round(Store& store, int64_t& round, int64_t& list)
{
    round = 0;
    list = 0;
    sqlite3_stmt* statement =
        prepare(store, "SELECT (SELECT value FROM meta WHERE key = 'live_round'), "
                       "(SELECT value FROM meta WHERE key = 'live_list')");
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        round = sqlite3_column_int64(statement, 0);
        list = sqlite3_column_int64(statement, 1);
    }
    return finish(store, statement);
}

static bool set_meta(Store& store, const char* key, int value)
{
    sqlite3_stmt* statement =
        prepare(store, "INSERT OR REPLACE INTO meta (key, value) VALUES (?1, ?2)");
    bind_text(statement, 1, key);
    sqlite3_bind_int(statement, 2, value);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_add_plc(Store& store, const std::string& name, const std::string& address)
{
    sqlite3_stmt* statement = prepare(store, "INSERT INTO plcs (name, address) VALUES (?1, ?2)");
    bind_text(statement, 1, name);
    bind_text(statement, 2, address);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_add_group(Store& store, const Config& config, int plc, const std::string& name,
                     int period_ms)
{
    sqlite3_stmt* statement =
        prepare(store, "INSERT INTO groups (plc_id, name, period_ms) VALUES (?1, ?2, ?3)");
    sqlite3_bind_int64(statement, 1, config.plcs[plc].id);
    bind_text(statement, 2, name);
    sqlite3_bind_int(statement, 3, period_ms);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_add_tags(Store& store, const Config& config, int group,
                    const std::vector<std::string>& names, int& skipped)
{
    skipped = 0;
    int plc = config.groups[group].plc;
    std::unordered_set<std::string> taken;
    for (const ConfigTag& tag : config.tags)
    {
        if (config.groups[tag.group].plc == plc)
        {
            taken.insert(decide_fold(tag.name));
        }
    }

    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    sqlite3_stmt* statement = prepare(store, "INSERT INTO tags (group_id, name) VALUES (?1, ?2)");
    bool ok = statement != nullptr;
    for (size_t i = 0; ok && i < names.size(); i++)
    {
        if (!taken.insert(decide_fold(names[i])).second)
        {
            skipped++;
            continue;
        }
        sqlite3_bind_int64(statement, 1, config.groups[group].id);
        bind_text(statement, 2, decide_plain(names[i]));
        ok = sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_reset(statement);
    }
    ok = finish(store, statement) && ok;
    if (!ok || !execute(store, "COMMIT"))
    {
        sqlite3_exec(store.db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

bool store_set_history(Store& store, int64_t plc_id, const std::string& name, int history)
{
    return set_history_part(
        store,
        "INSERT INTO history_names (plc_id, name, history) VALUES (?1, ?2, ?3) "
        "ON CONFLICT (plc_id, name) DO UPDATE SET history = ?3",
        plc_id, name, history);
}

bool store_set_days(Store& store, int64_t plc_id, const std::string& name, int days)
{
    return set_history_part(
        store,
        "INSERT INTO history_names (plc_id, name, keep_days) VALUES (?1, ?2, ?3) "
        "ON CONFLICT (plc_id, name) DO UPDATE SET keep_days = ?3",
        plc_id, name, days);
}

static bool set_history_part(Store& store, const char* sql, int64_t plc_id,
                             const std::string& name, int value)
{
    sqlite3_stmt* statement = prepare(store, sql);
    sqlite3_bind_int64(statement, 1, plc_id);
    bind_text(statement, 2, decide_plain(name));
    sqlite3_bind_null(statement, 3);
    if (value >= 0)
    {
        sqlite3_bind_int(statement, 3, value);
    }
    sqlite3_step(statement);
    return finish(store, statement) &&
           execute(store, "DELETE FROM history_names WHERE history IS NULL AND keep_days IS NULL");
}

bool store_set_deadband(Store& store, int64_t plc_id, const std::string& name, double amount)
{
    sqlite3_stmt* statement = prepare(
        store, amount > 0.0 ? "INSERT OR REPLACE INTO deadbands (plc_id, name, amount) "
                              "VALUES (?1, ?2, ?3)"
                            : "DELETE FROM deadbands WHERE plc_id = ?1 AND name = ?2 AND ?3 <= 0");
    sqlite3_bind_int64(statement, 1, plc_id);
    bind_text(statement, 2, decide_plain(name));
    sqlite3_bind_double(statement, 3, amount);
    sqlite3_step(statement);
    return finish(store, statement);
}

// Medium, unless somebody did away with it.
int64_t store_default_severity(const Config& config)
{
    for (const AlarmSeverity& severity : config.severities)
    {
        if (decide_fold(severity.name) == "medium")
        {
            return severity.id;
        }
    }
    return config.severities.empty() ? 0 : config.severities.front().id;
}

bool store_add_alarm(Store& store, int64_t plc_id, const Alarm& alarm, int64_t& id)
{
    sqlite3_stmt* statement = prepare(store, INSERT_ALARM);
    bool ok = statement != nullptr && write_alarm(store, statement, plc_id, alarm);
    id = sqlite3_last_insert_rowid(store.db);
    return finish(store, statement) && ok;
}

// The alarm in the file that this one is the newer form of, or -1. Each is found once.
static int take_match(const Config& config, std::vector<int>& same_name, const Alarm& alarm,
                      int looseness)
{
    for (int& index : same_name)
    {
        if (index < 0)
        {
            continue;
        }
        const Alarm& old = config.alarms[index];
        bool same_kind = old.kind == alarm.kind;
        bool same_limits = same_kind && old.low == alarm.low && old.high == alarm.high;
        if (looseness == 2 || (looseness == 1 && same_kind) || same_limits)
        {
            int found = index;
            index = -1;
            return found;
        }
    }
    return -1;
}

bool store_add_alarms(Store& store, const Config& config, int plc,
                      const std::vector<Alarm>& alarms, int64_t now_ms, int& added, int& changed)
{
    added = 0;
    changed = 0;
    std::unordered_map<std::string, std::vector<int>> by_name;
    for (size_t i = 0; i < config.alarms.size(); i++)
    {
        if (config.alarms[i].plc == plc)
        {
            by_name[decide_fold(decide_alarm_name(config.alarms[i]))].push_back((int)i);
        }
    }
    std::vector<int> match(alarms.size(), -1);
    for (int looseness = 0; looseness < 3; looseness++)
    {
        for (size_t i = 0; i < alarms.size(); i++)
        {
            auto same_name = by_name.find(decide_fold(decide_alarm_name(alarms[i])));
            if (match[i] < 0 && same_name != by_name.end())
            {
                match[i] = take_match(config, same_name->second, alarms[i], looseness);
            }
        }
    }

    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    sqlite3_stmt* insert = prepare(store, INSERT_ALARM);
    sqlite3_stmt* update =
        prepare(store, "UPDATE alarms SET tag = ?2, bit = ?3, kind = ?4, low = ?5, high = ?6, "
                       "deadband = ?7, delay_ms = ?8, severity_id = ?9, title = ?10, "
                       "description = ?11 WHERE id = ?1");
    bool ok = insert != nullptr && update != nullptr;
    for (size_t i = 0; ok && i < alarms.size(); i++)
    {
        if (match[i] < 0)
        {
            Alarm alarm = alarms[i];
            alarm.severity_id =
                alarm.severity_id != 0 ? alarm.severity_id : store_default_severity(config);
            ok = write_alarm(store, insert, config.plcs[plc].id, alarm);
            added++;
            continue;
        }
        const Alarm& old = config.alarms[match[i]];
        Alarm alarm = alarms[i];
        alarm.delay_ms = old.delay_ms;
        alarm.deadband = old.deadband;
        alarm.severity_id = alarm.severity_id != 0 ? alarm.severity_id : old.severity_id;
        // A title that was made from the condition is made anew.
        bool made = old.title == decide_title(old);
        alarm.title = !alarm.title.empty() ? alarm.title : made ? decide_title(alarm) : old.title;
        alarm.description = alarm.description_given ? alarm.description : old.description;
        if (!decide_alarm_fault(alarm).empty())
        {
            alarm.deadband = 0.0; // too wide for the new limits
        }
        bool same_condition =
            alarm.kind == old.kind && alarm.low == old.low && alarm.high == old.high;
        bool same = decide_plain(alarm.name) == old.name && same_condition &&
                    alarm.severity_id == old.severity_id && alarm.title == old.title &&
                    alarm.description == old.description;
        if (!same)
        {
            // One that is on was raised for another reason, so that one is over.
            ok = write_alarm(store, update, old.id, alarm) &&
                 (same_condition || end_alarm(store, old.id, now_ms));
            changed++;
        }
    }
    sqlite3_finalize(insert);
    sqlite3_finalize(update);
    if (!ok)
    {
        sqlite3_exec(store.db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return commit(store, true);
}

bool store_remove_plc(Store& store, int64_t plc_id)
{
    // From the first step on it asks for nothing and raises nothing, whatever happens after.
    bool ok = execute(store, "BEGIN IMMEDIATE");
    ok = ok && set_meta(store, "removing_plc", (int)plc_id) &&
         run_with_id(store, "DELETE FROM groups WHERE plc_id = ?1", plc_id) &&
         run_with_id(store, "DELETE FROM alarms WHERE plc_id = ?1", plc_id) &&
         run_with_id(store,
                     "DELETE FROM alarms_active WHERE plc = "
                     "(SELECT name FROM plcs WHERE id = ?1) COLLATE NOCASE",
                     plc_id);
    return commit(store, ok) && go_on_removing(store);
}

static bool go_on_removing(Store& store)
{
    int64_t plc_id = 0;
    sqlite3_stmt* statement = prepare(store, "SELECT value FROM meta WHERE key = 'removing_plc'");
    if (statement == nullptr || !ask_number(statement, plc_id) || !finish(store, statement))
    {
        return fail_db(store);
    }
    if (plc_id == 0)
    {
        return true;
    }

    const char* STEPS[] = {
        "DELETE FROM tag_values_recent WHERE id IN (SELECT r.id FROM tag_values_recent r "
        "JOIN points p ON p.id = r.point_id WHERE p.plc_id = ?1 LIMIT 50000)",
        "DELETE FROM tag_values_history WHERE (point_id, t) IN (SELECT v.point_id, v.t FROM "
        "points p "
        "CROSS JOIN tag_values_history v ON v.point_id = p.id WHERE p.plc_id = ?1 LIMIT 50000)",
        "DELETE FROM alarm_history WHERE id IN (SELECT id FROM alarm_history WHERE plc = "
        "(SELECT name FROM plcs WHERE id = ?1) COLLATE NOCASE LIMIT 50000)",
        "DELETE FROM points WHERE id IN (SELECT id FROM points WHERE plc_id = ?1 LIMIT 5000)",
    };
    for (const char* sql : STEPS)
    {
        if (!remove_in_steps(store, sql, plc_id))
        {
            return false;
        }
    }
    bool ok = execute(store, "BEGIN IMMEDIATE");
    ok = ok && run_with_id(store, "DELETE FROM plcs WHERE id = ?1", plc_id) &&
         execute(store, "DELETE FROM meta WHERE key = 'removing_plc'");
    return commit(store, ok);
}

// Each step is a transaction of its own, until one finds nothing more.
static bool remove_in_steps(Store& store, const char* sql, int64_t plc_id)
{
    do
    {
        if (!run_with_id(store, sql, plc_id))
        {
            return false;
        }
    } while (sqlite3_changes(store.db) > 0);
    return true;
}

bool store_remove_group(Store& store, int64_t group_id, int64_t now_ms)
{
    bool ok = execute(store, "BEGIN IMMEDIATE");
    ok = ok && run_with_id(store, "DELETE FROM groups WHERE id = ?1", group_id) &&
         execute(store, FORGET_POINTS) && end_unwatched_alarms(store, now_ms);
    return commit(store, ok);
}

bool store_remove_tag(Store& store, int64_t tag_id, int64_t now_ms)
{
    bool ok = execute(store, "BEGIN IMMEDIATE");
    ok = ok && run_with_id(store, "DELETE FROM tags WHERE id = ?1", tag_id) &&
         execute(store, FORGET_POINTS) && end_unwatched_alarms(store, now_ms);
    return commit(store, ok);
}

// What it recorded stays.
bool store_remove_alarm(Store& store, int64_t alarm_id, int64_t now_ms)
{
    bool ok = execute(store, "BEGIN IMMEDIATE");
    ok = ok && end_alarm(store, alarm_id, now_ms) &&
         run_with_id(store, "DELETE FROM alarms WHERE id = ?1", alarm_id);
    return commit(store, ok);
}

bool store_put_severity(Store& store, const AlarmSeverity& severity)
{
    sqlite3_stmt* statement =
        prepare(store, severity.id == 0
                           ? "INSERT INTO alarm_severities (name, color) VALUES (?2, ?3)"
                           : "UPDATE alarm_severities SET name = ?2, color = ?3 WHERE id = ?1");
    if (severity.id != 0)
    {
        sqlite3_bind_int64(statement, 1, severity.id);
    }
    bind_text(statement, 2, severity.name);
    bind_text(statement, 3, severity.color);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_remove_severity(Store& store, int64_t id)
{
    return run_with_id(store, "DELETE FROM alarm_severities WHERE id = ?1", id);
}

// Those that are on for something that no tag asks for any more.
static bool end_unwatched_alarms(Store& store, int64_t now_ms)
{
    Config config;
    std::vector<OpenAlarm> open_alarms;
    if (!store_load_config(store, config) || !store_load_open_alarms(store, open_alarms))
    {
        return false;
    }
    std::unordered_map<int64_t, int> by_id;
    for (size_t i = 0; i < config.alarms.size(); i++)
    {
        by_id[config.alarms[i].id] = (int)i;
    }
    std::vector<std::unordered_set<std::string>> tags(config.plcs.size());
    for (const ConfigTag& tag : config.tags)
    {
        tags[config.groups[tag.group].plc].insert(decide_fold(tag.name));
    }

    bool ok = true;
    for (const OpenAlarm& open : open_alarms)
    {
        auto found = by_id.find(open.alarm_id);
        if (found == by_id.end())
        {
            continue;
        }
        // Its own name, or that of anything it is part of.
        const Alarm& alarm = config.alarms[found->second];
        std::string part = decide_fold(decide_alarm_name(alarm));
        while (!part.empty() && tags[alarm.plc].count(part) == 0)
        {
            size_t cut = part.find_last_of(".[");
            part.resize(cut == std::string::npos ? 0 : cut);
        }
        ok = ok && (!part.empty() || end_alarm(store, alarm.id, now_ms));
    }
    return ok;
}

bool store_history(Store& store, const Point& point, int count, std::vector<HistoryRow>& rows)
{
    rows.clear();
    sqlite3_stmt* statement =
        prepare(store, "SELECT t, type, status, value FROM tag_values WHERE point_id = ?1 "
                       "ORDER BY t DESC LIMIT ?2");
    sqlite3_bind_int64(statement, 1, point.id);
    sqlite3_bind_int(statement, 2, count);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        HistoryRow row;
        row.time_ms = sqlite3_column_int64(statement, 0);
        row.value.type = (BulkType)sqlite3_column_int(statement, 1);
        row.status = (LogStatus)sqlite3_column_int(statement, 2);
        row.value.good = row.status == LogStatus::GOOD;
        column_value(statement, 3, row.value);
        rows.push_back(row);
    }
    std::reverse(rows.begin(), rows.end());
    return finish(store, statement);
}

// began, alarm_id, plc, tag, bit, title, description, severity, value_type, value
static void read_event(sqlite3_stmt* statement, AlarmRow& row)
{
    row.alarm.began_ms = sqlite3_column_int64(statement, 0);
    row.alarm.id = sqlite3_column_int64(statement, 1);
    row.plc = column_text(statement, 2);
    row.alarm.name = column_text(statement, 3);
    bool on_bit = sqlite3_column_type(statement, 4) != SQLITE_NULL;
    row.alarm.bit = on_bit ? sqlite3_column_int(statement, 4) : -1;
    row.alarm.title = column_text(statement, 5);
    row.alarm.description = column_text(statement, 6);
    row.severity = column_text(statement, 7);
    row.value.type = (BulkType)sqlite3_column_int(statement, 8);
    row.value.good = true;
    column_value(statement, 9, row.value);
}

bool store_count_up(Store& store, int64_t point_id, int64_t from_ms, int64_t to_ms, CountUp& up)
{
    // The same as in docs/datalogger-design.md D6, for reports.
    sqlite3_stmt* statement = prepare(
        store,
        "WITH span AS ("
        "  SELECT t, value FROM (SELECT t, value FROM tag_values"
        "    WHERE point_id = ?1 AND status = 1 AND value IS NOT NULL AND t <= ?2 ORDER BY t DESC "
        "LIMIT 1)"
        "  UNION ALL"
        "  SELECT t, value FROM tag_values"
        "    WHERE point_id = ?1 AND status = 1 AND value IS NOT NULL AND t > ?2 AND t <= ?3),"
        "steps AS (SELECT value, LAG(value) OVER (ORDER BY t) AS before FROM span)"
        "SELECT COUNT(*), SUM(CASE"
        "  WHEN before IS NULL THEN 0"
        "  WHEN value >= before THEN value - before"
        "  WHEN value >= 0 OR typeof(value) = 'real' THEN value"
        "  WHEN before < 0 THEN 0"
        "  WHEN before < 128 AND value >= -128 THEN value - before + 256"
        "  WHEN before < 32768 AND value >= -32768 THEN value - before + 65536"
        "  WHEN before < 2147483648 AND value >= -2147483648 THEN value - before + 4294967296"
        "  ELSE (value + 9223372036854775807) + (9223372036854775807 - before) + 2 END) "
        "FROM steps");
    sqlite3_bind_int64(statement, 1, point_id);
    sqlite3_bind_int64(statement, 2, from_ms);
    sqlite3_bind_int64(statement, 3, to_ms);
    up = CountUp();
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        up.values = sqlite3_column_int(statement, 0);
        up.whole = sqlite3_column_type(statement, 1) != SQLITE_FLOAT;
        up.integer = sqlite3_column_int64(statement, 1);
        up.real = sqlite3_column_double(statement, 1);
    }
    return finish(store, statement);
}

bool store_active_alarms(Store& store, int count, std::vector<AlarmRow>& rows)
{
    rows.clear();
    sqlite3_stmt* statement =
        prepare(store, "SELECT began, alarm_id, plc, tag, bit, title, description, severity, "
                       "value_type, value FROM alarms_active ORDER BY began DESC, alarm_id DESC "
                       "LIMIT ?1");
    sqlite3_bind_int(statement, 1, count);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        AlarmRow row;
        read_event(statement, row);
        row.alarm.on = true;
        rows.push_back(row);
    }
    std::reverse(rows.begin(), rows.end());
    return finish(store, statement);
}

bool store_past_alarms(Store& store, int count, std::vector<AlarmRow>& rows)
{
    rows.clear();
    sqlite3_stmt* statement =
        prepare(store, "SELECT began, alarm_id, plc, tag, bit, title, description, severity, "
                       "value_type, value, ended, end_seen FROM alarm_history "
                       "ORDER BY ended DESC, id DESC LIMIT ?1");
    sqlite3_bind_int(statement, 1, count);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        AlarmRow row;
        read_event(statement, row);
        row.ended_ms = sqlite3_column_int64(statement, 10);
        row.end_seen = sqlite3_column_int(statement, 11) != 0;
        rows.push_back(row);
    }
    std::reverse(rows.begin(), rows.end());
    return finish(store, statement);
}

bool store_count_on(Store& store, std::vector<AlarmCount>& counts)
{
    counts.clear();
    sqlite3_stmt* statement = prepare(store, "SELECT a.severity, COUNT(*) FROM alarms_active a "
                                             "LEFT JOIN alarm_severities s ON s.name = a.severity "
                                             "GROUP BY a.severity ORDER BY s.id DESC");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        counts.push_back({ column_text(statement, 0), sqlite3_column_int64(statement, 1) });
    }
    return finish(store, statement);
}

bool store_plc_now(Store& store, int64_t plc_id, PlcNow& now)
{
    now = PlcNow();
    sqlite3_stmt* statement =
        prepare(store, "SELECT s.t, s.up, s.mode, s.error, p.busy_percent FROM plc_states s "
                       "JOIN plcs p ON p.id = s.plc_id WHERE s.plc_id = ?1 "
                       "ORDER BY s.rowid DESC LIMIT 1");
    sqlite3_bind_int64(statement, 1, plc_id);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        now.known = true;
        now.since_ms = sqlite3_column_int64(statement, 0);
        now.up = sqlite3_column_int(statement, 1) != 0;
        now.mode = (BulkMode)sqlite3_column_int(statement, 2);
        now.error = column_text(statement, 3);
        now.busy_percent = sqlite3_column_int(statement, 4);
    }
    return finish(store, statement);
}

bool store_is_running(const char* path)
{
    // Opened for nothing, so that asking gets in nobody's way.
    HANDLE lock = CreateFileW((utf8_to_wide(path) + L".lock").c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (lock == INVALID_HANDLE_VALUE)
    {
        return GetLastError() == ERROR_SHARING_VIOLATION;
    }
    CloseHandle(lock);
    return false;
}

static bool fail(const char* format, ...)
{
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    last_error = text;
    return false;
}

static bool fail_db(Store& store)
{
    return fail("database: %s", store.db ? sqlite3_errmsg(store.db) : "out of memory");
}

static bool execute(Store& store, const char* sql)
{
    return sqlite3_exec(store.db, sql, nullptr, nullptr, nullptr) == SQLITE_OK || fail_db(store);
}

// Null on failure. Binding, stepping and finishing a null statement do nothing but fail.
static sqlite3_stmt* prepare(Store& store, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(store.db, sql, -1, &statement, nullptr);
    return statement;
}

// False if the statement could not be prepared, or any step of it failed.
static bool finish(Store& store, sqlite3_stmt* statement)
{
    if (statement == nullptr)
    {
        return fail_db(store);
    }
    return sqlite3_finalize(statement) == SQLITE_OK || fail_db(store);
}

static bool run_with_id(Store& store, const char* sql, int64_t id)
{
    sqlite3_stmt* statement = prepare(store, sql);
    sqlite3_bind_int64(statement, 1, id);
    sqlite3_step(statement);
    return finish(store, statement);
}

static void bind_text(sqlite3_stmt* statement, int index, const std::string& text)
{
    sqlite3_bind_text(statement, index, text.c_str(), (int)text.size(), SQLITE_TRANSIENT);
}

// A bad value has none. Neither has a real that is not a number: SQLite keeps NaN as NULL.
static void bind_value(sqlite3_stmt* statement, int index, const BulkValue& value)
{
    if (!value.good)
    {
        sqlite3_bind_null(statement, index);
        return;
    }
    switch (value.type)
    {
        case BulkType::BOOL:
        case BulkType::INTEGER:
            sqlite3_bind_int64(statement, index, value.integer);
            break;
        case BulkType::REAL:
            sqlite3_bind_double(statement, index, value.real);
            break;
        case BulkType::STRING:
            bind_text(statement, index, value.text);
            break;
    }
}

static int column_or(sqlite3_stmt* statement, int column, int if_null)
{
    bool there = sqlite3_column_type(statement, column) != SQLITE_NULL;
    return there ? sqlite3_column_int(statement, column) : if_null;
}

static std::string column_text(sqlite3_stmt* statement, int column)
{
    const unsigned char* text = sqlite3_column_text(statement, column);
    return text ? std::string((const char*)text, (size_t)sqlite3_column_bytes(statement, column))
                : std::string();
}

// The type must be set.
static void column_value(sqlite3_stmt* statement, int column, BulkValue& value)
{
    switch (value.type)
    {
        case BulkType::BOOL:
        case BulkType::INTEGER:
            value.integer = sqlite3_column_int64(statement, column);
            break;
        case BulkType::REAL:
            value.real = sqlite3_column_type(statement, column) == SQLITE_NULL
                             ? (double)NAN
                             : sqlite3_column_double(statement, column);
            break;
        case BulkType::STRING:
            value.text = column_text(statement, column);
            break;
    }
}

// id, tag, bit, kind, low, high, deadband, delay_ms, severity_id, title, description from this
// column on.
static void read_alarm(sqlite3_stmt* statement, int column, Alarm& alarm)
{
    alarm.id = sqlite3_column_int64(statement, column);
    alarm.name = column_text(statement, column + 1);
    bool on_bit = sqlite3_column_type(statement, column + 2) != SQLITE_NULL;
    alarm.bit = on_bit ? sqlite3_column_int(statement, column + 2) : -1;
    alarm.kind = (AlarmKind)sqlite3_column_int(statement, column + 3);
    alarm.low = sqlite3_column_double(statement, column + 4);
    alarm.high = sqlite3_column_double(statement, column + 5);
    alarm.deadband = sqlite3_column_double(statement, column + 6);
    alarm.delay_ms = sqlite3_column_int(statement, column + 7);
    alarm.severity_id = sqlite3_column_int64(statement, column + 8);
    alarm.title = column_text(statement, column + 9);
    alarm.description = column_text(statement, column + 10);
}

// To a statement with ?1 the id or the PLC's, ?2 name, ?3 bit, ?4 kind, ?5 low, ?6 high,
// ?7 deadband, ?8 delay, ?9 severity, ?10 title, ?11 description.
static bool write_alarm(Store& store, sqlite3_stmt* statement, int64_t id, const Alarm& alarm)
{
    sqlite3_bind_int64(statement, 1, id);
    bind_text(statement, 2, decide_plain(alarm.name));
    sqlite3_bind_null(statement, 3);
    if (alarm.bit >= 0)
    {
        sqlite3_bind_int(statement, 3, alarm.bit);
    }
    sqlite3_bind_int(statement, 4, (int)alarm.kind);
    sqlite3_bind_double(statement, 5, alarm.low);
    sqlite3_bind_double(statement, 6, alarm.high);
    sqlite3_bind_double(statement, 7, alarm.deadband);
    sqlite3_bind_int(statement, 8, alarm.delay_ms);
    sqlite3_bind_int64(statement, 9, alarm.severity_id);
    bind_text(statement, 10, alarm.title.empty() ? decide_title(alarm) : alarm.title);
    bind_text(statement, 11, alarm.description);
    return step_once(statement) || fail_db(store);
}

static bool bind_row(sqlite3_stmt* statement, const Row& row, int64_t recent_id)
{
    sqlite3_bind_int64(statement, 1, row.id);
    switch (row.kind)
    {
        case RowKind::POINT:
        case RowKind::POINT_CHANGED:
            if (row.kind == RowKind::POINT)
            {
                sqlite3_bind_int64(statement, 2, row.plc_id);
            }
            bind_text(statement, 3, row.name);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            sqlite3_bind_null(statement, 5);
            if (row.end_ms != 0)
            {
                sqlite3_bind_int64(statement, 5, row.end_ms);
            }
            sqlite3_bind_int(statement, 6, row.flag ? 1 : 0);
            return true;
        case RowKind::VALUE:
            sqlite3_bind_int64(statement, 1, recent_id);
            sqlite3_bind_int64(statement, 2, row.id);
            sqlite3_bind_int64(statement, 3, row.time_ms);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            sqlite3_bind_int(statement, 5, (int)row.status);
            bind_value(statement, 6, row.value);
            return true;
        case RowKind::ALARM_BEGAN:
            sqlite3_bind_int64(statement, 2, row.time_ms);
            bind_value(statement, 3, row.value);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            return true;
        case RowKind::ALARM_ENDED:
            return true;
        case RowKind::PLC_STATE:
            sqlite3_bind_int64(statement, 2, row.time_ms);
            sqlite3_bind_int(statement, 3, row.flag ? 1 : 0);
            sqlite3_bind_int(statement, 4, row.number);
            bind_text(statement, 5, row.text);
            return true;
        case RowKind::TAG_STATUS:
            sqlite3_bind_int(statement, 2, (int)row.status);
            bind_text(statement, 3, row.text);
            return true;
        case RowKind::TAG_TYPE:
        case RowKind::ALARM_PROBLEM:
            bind_text(statement, 2, row.text);
            return true;
        case RowKind::DEADBAND_PROBLEM:
        case RowKind::HISTORY_PROBLEM:
            sqlite3_bind_int64(statement, 1, row.plc_id);
            bind_text(statement, 2, row.text);
            bind_text(statement, 3, row.name);
            return true;
    }
    return false;
}

static bool write_live(sqlite3_stmt* statement, const Point& point)
{
    sqlite3_bind_int64(statement, 1, point.id);
    bind_value(statement, 2, point.live);
    sqlite3_bind_int(statement, 3, (int)point.live_status);
    sqlite3_bind_null(statement, 4);
    if (point.changed_ms != 0)
    {
        sqlite3_bind_int64(statement, 4, point.changed_ms);
    }
    sqlite3_bind_null(statement, 5);
    if (point.status_changed_ms != 0)
    {
        sqlite3_bind_int64(statement, 5, point.status_changed_ms);
    }
    return step_once(statement);
}

static bool step_once(sqlite3_stmt* statement)
{
    bool done = sqlite3_step(statement) == SQLITE_DONE;
    return sqlite3_reset(statement) == SQLITE_OK && done;
}

// The one number a statement gives, 0 if it gives none.
static bool ask_number(sqlite3_stmt* statement, int64_t& number)
{
    number = sqlite3_step(statement) == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : 0;
    return sqlite3_reset(statement) == SQLITE_OK;
}

// Ends a transaction: everything in it, or nothing if something went wrong.
static bool commit(Store& store, bool ok)
{
    if (!ok)
    {
        fail_db(store);
    }
    if (ok && execute(store, "COMMIT"))
    {
        return true;
    }
    sqlite3_exec(store.db, "ROLLBACK", nullptr, nullptr, nullptr);
    return false;
}

static int64_t next_run_id(Store& store)
{
    sqlite3_stmt* statement = prepare(store, "SELECT COALESCE(MAX(id), 0) + 1 FROM runs");
    int64_t id = sqlite3_step(statement) == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : 0;
    return finish(store, statement) ? id : 0;
}

// Nobody saw it end.
static bool end_alarm(Store& store, int64_t alarm_id, int64_t now_ms)
{
    sqlite3_stmt* statement = prepare(store, CLEAR_ALARM);
    sqlite3_bind_int64(statement, 1, alarm_id);
    sqlite3_bind_int64(statement, 2, now_ms);
    sqlite3_bind_int(statement, 3, 0);
    sqlite3_step(statement);
    return finish(store, statement) &&
           run_with_id(store, "DELETE FROM alarms_active WHERE alarm_id = ?1", alarm_id);
}

// t, type, status, value from this column on.
static void take_last(sqlite3_stmt* statement, int column, Point& point)
{
    point.last_ms = sqlite3_column_int64(statement, column);
    point.last = BulkValue();
    point.last.type = (BulkType)sqlite3_column_int(statement, column + 1);
    point.last_status = (LogStatus)sqlite3_column_int(statement, column + 2);
    point.last.good = point.last_status == LogStatus::GOOD;
    column_value(statement, column + 3, point.last);
    point.have_last = true;
}

// A file beside the database that Windows deletes when its owner ends, however it ends.
static void* take_lock(const char* path)
{
    std::wstring lock_path = utf8_to_wide(path) + L".lock";
    return CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
}

static bool check_kind(Store& store, const char* path, StoreUse use)
{
    sqlite3_stmt* statement =
        prepare(store, "SELECT (SELECT value FROM meta WHERE key = 'kind'), "
                       "(SELECT value FROM meta WHERE key = 'schema_version')");
    bool ours = false;
    int version = 0;
    if (statement != nullptr && sqlite3_step(statement) == SQLITE_ROW)
    {
        ours = column_text(statement, 0) == "datalogger";
        version = sqlite3_column_int(statement, 1);
    }
    sqlite3_finalize(statement);
    if (!ours)
    {
        return fail("'%s' is not a data logger file", path);
    }
    if (version == 2)
    {
        void* lock = use == StoreUse::READ ? take_lock(path) : store.lock;
        if (lock == INVALID_HANDLE_VALUE)
        {
            return fail("'%s' is used by a logger of an earlier version: stop that first", path);
        }
        bool upgraded = upgrade_from_2(store);
        if (use == StoreUse::READ)
        {
            CloseHandle((HANDLE)lock);
        }
        return upgraded;
    }
    if (version != SCHEMA_VERSION)
    {
        return fail("'%s' was made by another version of this program (%d, this one wants %d)",
                    path, version, SCHEMA_VERSION);
    }
    return true;
}

// So that the file explains itself.
static bool write_status_codes(Store& store)
{
    if (!execute(store,
                 "CREATE TABLE status_codes ("
                 "  status INTEGER PRIMARY KEY, name TEXT NOT NULL, meaning TEXT NOT NULL)"))
    {
        return false;
    }
    sqlite3_stmt* statement = prepare(store, "INSERT INTO status_codes VALUES (?1, ?2, ?3)");
    bool ok = statement != nullptr;
    for (int i = 0; ok && i < STATUS_COUNT; i++)
    {
        sqlite3_bind_int(statement, 1, i);
        bind_text(statement, 2, decide_status_name((LogStatus)i));
        bind_text(statement, 3, decide_status_meaning((LogStatus)i));
        ok = step_once(statement);
    }
    return finish(store, statement) && ok;
}

// Version 3 says why there is no value: what was only bad then is given to the logger being off
// when no run covers that time, and to the PLC otherwise.
//
// Its alarms have a title, a severity from a table, and events that stand by themselves. It also
// has alarms on bits. An earlier one could only have them on a tag for the bit by itself, and such
// an alarm goes on working.
// For the alarms without one.
static bool make_titles(Store& store)
{
    std::vector<Alarm> alarms;
    sqlite3_stmt* statement = prepare(
        store, "SELECT id, tag, bit, kind, low, high, deadband, delay_ms, severity_id, title, "
               "description FROM alarms WHERE title = ''");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Alarm alarm;
        read_alarm(statement, 0, alarm);
        alarms.push_back(alarm);
    }
    bool ok = finish(store, statement);
    statement = prepare(store, "UPDATE alarms SET title = ?2 WHERE id = ?1");
    for (size_t i = 0; ok && i < alarms.size(); i++)
    {
        sqlite3_bind_int64(statement, 1, alarms[i].id);
        bind_text(statement, 2, decide_title(alarms[i]));
        ok = step_once(statement);
    }
    return finish(store, statement) && ok;
}

static bool tidy_names(Store& store)
{
    bool ok = execute(store, "BEGIN IMMEDIATE");
    // Where a name is there in both forms: the longer time, a history rather than none, and the
    // smaller deadband, so that nothing is lost by it.
    ok = ok &&
         merge_names(store,
                     "SELECT plc_id, name FROM history_names WHERE name LIKE '\\%' OR "
                     "name LIKE '%[0%' OR name LIKE '%,0%'",
                     "INSERT INTO history_names (plc_id, name, history, keep_days) "
                     "SELECT plc_id, ?3, history, keep_days FROM history_names "
                     "WHERE plc_id = ?1 AND name = ?2 "
                     "ON CONFLICT (plc_id, name) DO UPDATE SET "
                     "history = CASE WHEN history IS NULL THEN excluded.history "
                     "  WHEN excluded.history IS NULL THEN history "
                     "  ELSE MAX(history, excluded.history) END, "
                     "keep_days = CASE WHEN keep_days IS NULL THEN excluded.keep_days "
                     "  WHEN excluded.keep_days IS NULL THEN keep_days "
                     "  WHEN 0 IN (keep_days, excluded.keep_days) THEN 0 "
                     "  ELSE MAX(keep_days, excluded.keep_days) END; "
                     "DELETE FROM history_names WHERE plc_id = ?1 AND name = ?2") &&
         merge_names(
             store,
             "SELECT plc_id, name FROM deadbands WHERE name LIKE '\\%' OR "
             "name LIKE '%[0%' OR name LIKE '%,0%'",
             "INSERT INTO deadbands (plc_id, name, amount) "
             "SELECT plc_id, ?3, amount FROM deadbands WHERE plc_id = ?1 AND name = ?2 "
             "ON CONFLICT (plc_id, name) DO UPDATE SET amount = MIN(amount, excluded.amount); "
             "DELETE FROM deadbands WHERE plc_id = ?1 AND name = ?2") &&
         merge_names(
             store,
             "SELECT plc_id, tag FROM alarms WHERE tag LIKE '\\%' OR tag LIKE '%[0%' OR "
             "tag LIKE '%,0%' GROUP BY plc_id, tag",
             "UPDATE alarms SET tag = ?3, title = CASE WHEN substr(title, 1, length(?2)) = ?2 "
             "THEN ?3 || substr(title, length(?2) + 1) ELSE title END "
             "WHERE plc_id = ?1 AND tag = ?2") &&
         merge_names(store,
                     "SELECT id, name FROM tags WHERE name LIKE '\\%' OR name LIKE '%[0%' OR "
                     "name LIKE '%,0%'",
                     "UPDATE tags SET name = ?3 WHERE id = ?1 AND name = ?2");
    return commit(store, ok);
}

// For every name that select finds and that is not in its plain form: change, one or two
// statements, with ?1 the number selected, ?2 the name as it is and ?3 as it should be.
static bool merge_names(Store& store, const char* select, const char* change)
{
    struct Name
    {
        int64_t id = 0;
        std::string name;
    };
    std::vector<Name> names;
    sqlite3_stmt* statement = prepare(store, select);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        names.push_back({ sqlite3_column_int64(statement, 0), column_text(statement, 1) });
    }
    bool ok = finish(store, statement);
    for (size_t i = 0; ok && i < names.size(); i++)
    {
        std::string plain = decide_plain(names[i].name);
        const char* rest = plain == names[i].name ? "" : change; // "List[0]" is as it should be
        while (ok && *rest != 0)
        {
            sqlite3_stmt* step = nullptr;
            sqlite3_prepare_v2(store.db, rest, -1, &step, &rest);
            sqlite3_bind_int64(step, 1, names[i].id);
            bind_text(step, 2, names[i].name);
            sqlite3_bind_text(step, 3, plain.c_str(), -1, SQLITE_TRANSIENT); // not in all of them
            sqlite3_step(step);
            ok = finish(store, step);
            rest += strspn(rest, " ");
        }
    }
    return ok;
}

static bool upgrade_from_2(Store& store)
{
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    const char* STATUS_SQL[] = {
        "DROP VIEW history",
        "ALTER TABLE point_values RENAME TO tag_values_history",
        "ALTER TABLE recent_values RENAME TO tag_values_recent",
        "ALTER TABLE tag_values_history RENAME COLUMN good TO status",
        "ALTER TABLE tag_values_recent RENAME COLUMN good TO status",
        HISTORY_VIEW,
        "UPDATE tag_values_history SET status = CASE WHEN EXISTS (SELECT 1 FROM runs r "
        "WHERE t BETWEEN r.started AND r.alive) THEN 2 ELSE 6 END WHERE status = 0",
        "UPDATE tag_values_recent SET status = CASE WHEN EXISTS (SELECT 1 FROM runs r "
        "WHERE t BETWEEN r.started AND r.alive) THEN 2 ELSE 6 END WHERE status = 0",
        // No logger runs now, so that is what holds for all that was ever read.
        "ALTER TABLE points ADD COLUMN tag_id INTEGER REFERENCES tags(id) ON DELETE SET NULL",
        "ALTER TABLE points ADD COLUMN history INTEGER NOT NULL DEFAULT 1",
        "CREATE INDEX points_tag ON points(tag_id)",
        // Members of a UDT get theirs when the logger starts.
        "UPDATE points SET tag_id = (SELECT t.id FROM tags t JOIN groups g ON g.id = t.group_id "
        "WHERE g.plc_id = points.plc_id AND t.name = points.name)",
        LIVE_SCHEMA,
        "INSERT INTO tag_values_live SELECT p.id, g.value, 6, g.t, l.t FROM points p "
        "LEFT JOIN (SELECT point_id, value, MAX(t) AS t FROM tag_values WHERE status = 1 "
        "           GROUP BY point_id) g ON g.point_id = p.id "
        "LEFT JOIN (SELECT point_id, MAX(t) AS t FROM tag_values GROUP BY point_id) l "
        "ON l.point_id = p.id",
        // What it kept it goes on keeping.
        "INSERT OR IGNORE INTO meta VALUES ('keep_days', 0)",
        "INSERT INTO meta SELECT 'keep_alarm_days', value FROM meta WHERE key = 'keep_days'",
        "ALTER TABLE tags ADD COLUMN type TEXT NOT NULL DEFAULT ''",
        "ALTER TABLE tags ADD COLUMN status INTEGER NOT NULL DEFAULT 0",
        "UPDATE tags SET error = '', status = 6 WHERE group_id IN "
        "(SELECT id FROM groups WHERE plc_id IN (SELECT plc_id FROM points))",
        "ALTER TABLE alarms ADD COLUMN bit INTEGER",
    };
    bool ok = write_status_codes(store);
    for (const char* sql : STATUS_SQL)
    {
        ok = ok && execute(store, sql);
    }
    std::vector<Alarm> alarms;
    sqlite3_stmt* statement = prepare(store, "SELECT id, name FROM alarms");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Alarm alarm;
        alarm.id = sqlite3_column_int64(statement, 0);
        if (decide_split_bit(column_text(statement, 1), alarm.name, alarm.bit))
        {
            alarms.push_back(alarm);
        }
    }
    ok = finish(store, statement) && ok;

    statement = prepare(store, "UPDATE alarms SET name = ?2, bit = ?3 WHERE id = ?1");
    for (size_t i = 0; ok && i < alarms.size(); i++)
    {
        sqlite3_bind_int64(statement, 1, alarms[i].id);
        bind_text(statement, 2, alarms[i].name);
        sqlite3_bind_int(statement, 3, alarms[i].bit);
        ok = step_once(statement);
    }
    ok = finish(store, statement) && ok;

    const char* ALARM_SQL[] = {
        "DROP INDEX alarm_events_began",
        "DROP INDEX alarm_events_on",
        "ALTER TABLE alarms RENAME TO old_alarms",
        "ALTER TABLE alarm_events RENAME TO old_events",
        // One alarm can't be on twice. The newest stays, and another was over by the next.
        "UPDATE old_events SET end_seen = 0, ended = (SELECT MIN(n.began) FROM old_events n "
        "WHERE n.alarm_id = old_events.alarm_id AND n.began > old_events.began) "
        "WHERE ended IS NULL AND EXISTS (SELECT 1 FROM old_events n WHERE n.ended IS NULL AND "
        "n.alarm_id = old_events.alarm_id AND n.began > old_events.began)",
        ALARM_SCHEMA,
        "INSERT INTO alarms SELECT id, plc_id, name, bit, kind, low, high, deadband, delay_ms, "
        "severity + 1, message, '', problem "
        "FROM old_alarms",
    };
    const char* EVENT_SQL[] = {
        "INSERT INTO alarms_active (alarm_id, began, plc, tag, bit, title, description, severity, "
        "color, value, value_type) SELECT e.alarm_id, e.began, p.name, a.tag, a.bit, a.title, '', "
        "s.name, s.color, e.value, "
        "e.value_type FROM old_events e JOIN alarms a ON a.id = e.alarm_id "
        "JOIN plcs p ON p.id = a.plc_id JOIN alarm_severities s ON s.id = a.severity_id "
        "WHERE e.ended IS NULL",
        "INSERT INTO alarm_history (alarm_id, began, ended, end_seen, plc, tag, bit, title, "
        "description, severity, color, value, value_type) SELECT e.alarm_id, e.began, e.ended, "
        "e.end_seen, p.name, a.tag, a.bit, a.title, '', s.name, s.color, e.value, "
        "e.value_type FROM old_events e JOIN alarms a ON a.id = e.alarm_id "
        "JOIN plcs p ON p.id = a.plc_id JOIN alarm_severities s ON s.id = a.severity_id "
        "WHERE e.ended IS NOT NULL ORDER BY e.ended",
        // Those that were removed had to stay for their events. The number is not given again.
        "DELETE FROM alarms WHERE id IN (SELECT id FROM old_alarms WHERE removed <> 0)",
        "DROP TABLE old_events",
        "DROP TABLE old_alarms",
    };
    for (const char* sql : ALARM_SQL)
    {
        ok = ok && execute(store, sql);
    }
    ok = ok && make_titles(store);
    for (const char* sql : EVENT_SQL)
    {
        ok = ok && execute(store, sql);
    }
    ok = ok && execute(store, "UPDATE meta SET value = 3 WHERE key = 'schema_version'");
    return commit(store, ok);
}
