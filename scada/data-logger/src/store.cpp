#include "store.hpp"

#include "utf8.hpp"

#include "sqlite3.h"

#include <windows.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#define SCHEMA_VERSION 2

constexpr int ROW_KINDS = 9;
constexpr int READ_BUSY_MS = 2000; // the logger never waits; a person looking may
constexpr int LOCK_TRIES = 10;     // half a second, for another command that is just finishing
constexpr int LOCK_RETRY_MS = 50;

static const char* SCHEMA =
    "CREATE TABLE meta (key TEXT PRIMARY KEY, value) WITHOUT ROWID;"
    "INSERT INTO meta VALUES ('kind', 'datalogger'), ('schema_version', 2);"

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
    "  error TEXT NOT NULL DEFAULT '',"
    "  UNIQUE (group_id, name));"

    "CREATE TABLE deadbands ("
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  amount REAL NOT NULL,"
    "  problem TEXT NOT NULL DEFAULT '',"
    "  PRIMARY KEY (plc_id, name)) WITHOUT ROWID;"

    "CREATE TABLE alarms ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  kind INTEGER NOT NULL,"
    "  low REAL NOT NULL, high REAL NOT NULL,"
    "  deadband REAL NOT NULL,"
    "  delay_ms INTEGER NOT NULL,"
    "  severity INTEGER NOT NULL,"
    "  message TEXT NOT NULL,"
    "  problem TEXT NOT NULL DEFAULT '',"
    "  removed INTEGER NOT NULL DEFAULT 0);"

    "CREATE TABLE points ("
    "  id INTEGER PRIMARY KEY,"
    "  plc_id INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name TEXT NOT NULL COLLATE NOCASE,"
    "  type INTEGER NOT NULL,"
    "  UNIQUE (plc_id, name));"

    // Where values stay, together by point, so that a point's history is read in one piece.
    "CREATE TABLE point_values ("
    "  point_id INTEGER NOT NULL REFERENCES points(id) ON DELETE CASCADE,"
    "  t INTEGER NOT NULL,"
    "  type INTEGER NOT NULL,"
    "  good INTEGER NOT NULL,"
    "  value,"
    "  PRIMARY KEY (point_id, t)) WITHOUT ROWID;"

    // Where they are written first, one after the other. See D6 in the design.
    "CREATE TABLE recent_values ("
    "  id INTEGER PRIMARY KEY,"
    "  point_id INTEGER NOT NULL,"
    "  t INTEGER NOT NULL,"
    "  type INTEGER NOT NULL,"
    "  good INTEGER NOT NULL,"
    "  value);"

    // Both, for anybody who reads the file. A moved row can be in the two for a while.
    "CREATE VIEW history AS "
    "  SELECT point_id, t, type, good, value FROM point_values"
    "  UNION ALL SELECT point_id, t, type, good, value FROM recent_values r"
    "  WHERE NOT EXISTS (SELECT 1 FROM point_values v WHERE v.point_id = r.point_id AND v.t = "
    "r.t);"

    "CREATE TABLE alarm_events ("
    "  alarm_id INTEGER NOT NULL REFERENCES alarms(id) ON DELETE CASCADE,"
    "  began INTEGER NOT NULL,"
    "  value,"
    "  value_type INTEGER NOT NULL,"
    "  ended INTEGER,"
    "  end_seen INTEGER,"
    "  PRIMARY KEY (alarm_id, began)) WITHOUT ROWID;"
    "CREATE INDEX alarm_events_began ON alarm_events(began);"
    "CREATE INDEX alarm_events_on ON alarm_events(alarm_id) WHERE ended IS NULL;"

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

// By RowKind.
static const char* ROW_SQL[ROW_KINDS] = {
    "INSERT INTO points (id, plc_id, name, type) VALUES (?1, ?2, ?3, ?4)",
    "UPDATE points SET name = ?3, type = ?4 WHERE id = ?1",
    "INSERT INTO recent_values (id, point_id, t, type, good, value) VALUES (?1, ?2, ?3, ?4, ?5, "
    "?6)",
    "INSERT INTO alarm_events (alarm_id, began, value, value_type) VALUES (?1, ?2, ?3, ?4)",
    "UPDATE alarm_events SET ended = ?3, end_seen = ?4 WHERE alarm_id = ?1 AND began = ?2",
    "INSERT INTO plc_states (plc_id, t, up, mode, error) VALUES (?1, ?2, ?3, ?4, ?5)",
    "UPDATE tags SET error = ?2 WHERE id = ?1",
    "UPDATE alarms SET problem = ?2 WHERE id = ?1",
    "UPDATE deadbands SET problem = ?2 WHERE plc_id = ?1 AND name = ?3",
};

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
static void column_value(sqlite3_stmt* statement, int column, BulkValue& value);
static void read_alarm(sqlite3_stmt* statement, int column, Alarm& alarm);
static bool bind_row(sqlite3_stmt* statement, const Row& row, int64_t recent_id);
static bool step_once(sqlite3_stmt* statement);
static int64_t next_run_id(Store& store);
static bool ask_number(sqlite3_stmt* statement, int64_t& number);
static bool commit(Store& store, bool ok);
static bool end_alarm(Store& store, int64_t alarm_id, int64_t now_ms);
static void take_last(sqlite3_stmt* statement, int column, Point& point);
static void* take_lock(const char* path);
static bool check_kind(Store& store, const char* path);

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
         execute(store, SCHEMA) && execute(store, "COMMIT");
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
    if (!check_kind(store, path) || !execute(store, "PRAGMA foreign_keys = ON") ||
        !execute(store, "PRAGMA synchronous = NORMAL"))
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
    for (sqlite3_stmt** statement : { &store.alive, &store.move, &store.forget,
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

    statement = prepare(store, "SELECT id, group_id, name, error FROM tags ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        ConfigTag tag;
        tag.id = sqlite3_column_int64(statement, 0);
        tag.group = group_index[sqlite3_column_int64(statement, 1)];
        tag.name = column_text(statement, 2);
        tag.error = column_text(statement, 3);
        config.tags.push_back(tag);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT value FROM meta WHERE key = 'keep_days'");
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        config.keep_days = sqlite3_column_int(statement, 0);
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
        prepare(store, "SELECT plc_id, id, name, kind, low, high, deadband, delay_ms, "
                       "severity, message, problem FROM alarms WHERE removed = 0 ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Alarm alarm;
        alarm.plc = plc_index[sqlite3_column_int64(statement, 0)];
        read_alarm(statement, 1, alarm);
        alarm.problem = column_text(statement, 10);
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

    sqlite3_stmt* statement =
        prepare(store, "SELECT id, plc_id, name, type FROM points ORDER BY id");
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        Point point;
        point.id = sqlite3_column_int64(statement, 0);
        point.plc = plc_index[sqlite3_column_int64(statement, 1)];
        point.name = column_text(statement, 2);
        point.last.type = (BulkType)sqlite3_column_int(statement, 3);
        points.push_back(point);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(store, "SELECT t, type, good, value FROM point_values "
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
    statement =
        prepare(store, "SELECT t, type, good, value, id, point_id FROM recent_values ORDER BY id");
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
    sqlite3_stmt* statement =
        prepare(store, "SELECT alarm_id, began FROM alarm_events WHERE ended IS NULL");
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
    store.move = prepare(store, "INSERT OR IGNORE INTO point_values "
                                "SELECT point_id, t, type, good, value FROM recent_values "
                                "WHERE id = ?1");
    store.forget = prepare(store, "DELETE FROM recent_values WHERE id < ?1");
    store.purge_newest =
        prepare(store, "SELECT MAX(t) FROM point_values WHERE point_id = ?1 AND t <= ?2");
    store.purge_cut = prepare(store, "SELECT t FROM point_values WHERE point_id = ?1 AND t < ?2 "
                                     "ORDER BY t LIMIT 1 OFFSET ?3");
    store.purge = prepare(store, "DELETE FROM point_values WHERE point_id = ?1 AND t < ?2");
    if (store.alive == nullptr || store.move == nullptr || store.forget == nullptr ||
        store.purge_newest == nullptr || store.purge_cut == nullptr || store.purge == nullptr)
    {
        return fail_db(store);
    }
    sqlite3_busy_timeout(store.db, 0); // from here on nothing may hold up the loop
    return execute(store, "PRAGMA cache_size = -32000");
}

bool store_write(Store& store, const Row* rows, size_t count, const std::vector<StoreMove>& moves,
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
        ok = bind_row(statement, rows[i], recent_id) && step_once(statement);
        recent_id += rows[i].kind == RowKind::VALUE ? 1 : 0;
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

bool store_purge_values(Store& store, const std::vector<int64_t>& point_ids, int64_t before_ms,
                        int max_rows, size_t& done, int64_t& deleted)
{
    done = 0;
    deleted = 0;
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    bool ok = true;
    while (ok && done < point_ids.size() && deleted < max_rows)
    {
        int64_t newest = 0;
        int64_t cut = 0;
        sqlite3_bind_int64(store.purge_newest, 1, point_ids[done]);
        sqlite3_bind_int64(store.purge_newest, 2, before_ms);
        ok = ask_number(store.purge_newest, newest);
        if (ok && newest != 0)
        {
            // All before the newest, or as many as there is room for.
            sqlite3_bind_int64(store.purge_cut, 1, point_ids[done]);
            sqlite3_bind_int64(store.purge_cut, 2, newest);
            sqlite3_bind_int64(store.purge_cut, 3, max_rows - deleted);
            ok = ask_number(store.purge_cut, cut);
            sqlite3_bind_int64(store.purge, 1, point_ids[done]);
            sqlite3_bind_int64(store.purge, 2, cut != 0 ? cut : newest);
            ok = ok && step_once(store.purge);
            deleted += ok ? sqlite3_changes(store.db) : 0;
        }
        done += cut == 0 ? 1 : 0;
    }
    return commit(store, ok);
}

bool store_purge_events(Store& store, const Config& config, int64_t before_ms, int max_rows,
                        int64_t& deleted)
{
    deleted = 0;
    if (!execute(store, "BEGIN IMMEDIATE"))
    {
        return false;
    }
    sqlite3_stmt* statement =
        prepare(store, "DELETE FROM alarm_events WHERE (alarm_id, began) IN "
                       "(SELECT alarm_id, began FROM alarm_events "
                       " WHERE began < ?1 AND ended < ?1 ORDER BY began LIMIT ?2)");
    sqlite3_bind_int64(statement, 1, before_ms);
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
        sqlite3_bind_int64(statement, 1, before_ms);
        sqlite3_bind_int(statement, 2, max_rows);
        sqlite3_bind_int64(statement, 3, config.plcs[i].id);
        sqlite3_step(statement);
        ok = finish(store, statement);
        deleted += ok ? sqlite3_changes(store.db) : 0;
    }
    return commit(store, ok);
}

bool store_count_old(Store& store, int64_t before_ms, StoreOld& old)
{
    old = StoreOld();
    sqlite3_stmt* statement = prepare(
        store, "SELECT COUNT(*), COALESCE(SUM(old - (old > 0)), 0), COALESCE(SUM(n), 0) FROM "
               "(SELECT COUNT(*) AS n, SUM(t <= ?1) AS old FROM history GROUP BY point_id)");
    sqlite3_bind_int64(statement, 1, before_ms);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        old.values = sqlite3_column_int64(statement, 1);
        old.all_values = sqlite3_column_int64(statement, 2);
    }
    if (!finish(store, statement))
    {
        return false;
    }

    statement = prepare(
        store,
        "SELECT (SELECT COUNT(*) FROM alarm_events WHERE began < ?1 AND ended < ?1), "
        "(SELECT COUNT(*) FROM plc_states s WHERE s.t < ?1 AND s.rowid < "
        " (SELECT MAX(n.rowid) FROM plc_states n WHERE n.plc_id = s.plc_id AND n.t <= ?1))");
    sqlite3_bind_int64(statement, 1, before_ms);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        old.alarms = sqlite3_column_int64(statement, 0);
        old.states = sqlite3_column_int64(statement, 1);
    }
    return finish(store, statement);
}

bool store_set_keep(Store& store, int days)
{
    sqlite3_stmt* statement =
        prepare(store, "INSERT OR REPLACE INTO meta (key, value) VALUES ('keep_days', ?1)");
    sqlite3_bind_int(statement, 1, days);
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
        bind_text(statement, 2, names[i]);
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

bool store_set_deadband(Store& store, int64_t plc_id, const std::string& name, double amount)
{
    sqlite3_stmt* statement = prepare(
        store, amount > 0.0 ? "INSERT OR REPLACE INTO deadbands (plc_id, name, amount) "
                              "VALUES (?1, ?2, ?3)"
                            : "DELETE FROM deadbands WHERE plc_id = ?1 AND name = ?2 AND ?3 <= 0");
    sqlite3_bind_int64(statement, 1, plc_id);
    bind_text(statement, 2, name);
    sqlite3_bind_double(statement, 3, amount);
    sqlite3_step(statement);
    return finish(store, statement);
}

bool store_add_alarm(Store& store, int64_t plc_id, const Alarm& alarm, int64_t& id)
{
    sqlite3_stmt* statement =
        prepare(store, "INSERT INTO alarms (plc_id, name, kind, low, high, deadband, delay_ms, "
                       "severity, message) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
    sqlite3_bind_int64(statement, 1, plc_id);
    bind_text(statement, 2, alarm.name);
    sqlite3_bind_int(statement, 3, (int)alarm.kind);
    sqlite3_bind_double(statement, 4, alarm.low);
    sqlite3_bind_double(statement, 5, alarm.high);
    sqlite3_bind_double(statement, 6, alarm.deadband);
    sqlite3_bind_int(statement, 7, alarm.delay_ms);
    sqlite3_bind_int(statement, 8, (int)alarm.severity);
    bind_text(statement, 9, alarm.message);
    sqlite3_step(statement);
    id = sqlite3_last_insert_rowid(store.db);
    return finish(store, statement);
}

bool store_remove_plc(Store& store, int64_t plc_id)
{
    if (!run_with_id(store,
                     "DELETE FROM recent_values WHERE point_id IN "
                     "(SELECT id FROM points WHERE plc_id = ?1)",
                     plc_id))
    {
        return false;
    }
    return run_with_id(store, "DELETE FROM plcs WHERE id = ?1", plc_id);
}

bool store_remove_group(Store& store, int64_t group_id)
{
    return run_with_id(store, "DELETE FROM groups WHERE id = ?1", group_id);
}

bool store_remove_tag(Store& store, int64_t tag_id)
{
    return run_with_id(store, "DELETE FROM tags WHERE id = ?1", tag_id);
}

// Its past alarms stay, so the alarm is kept and marked.
bool store_remove_alarm(Store& store, int64_t alarm_id, int64_t now_ms)
{
    return end_alarm(store, alarm_id, now_ms) &&
           run_with_id(store, "UPDATE alarms SET removed = 1 WHERE id = ?1", alarm_id);
}

bool store_end_unwatched_alarms(Store& store, int64_t now_ms)
{
    Config config;
    std::vector<OpenAlarm> open_alarms;
    if (!store_load_config(store, config) || !store_load_open_alarms(store, open_alarms))
    {
        return false;
    }
    for (const Alarm& alarm : config.alarms)
    {
        bool watched = false;
        for (const ConfigTag& tag : config.tags)
        {
            watched = watched || (config.groups[tag.group].plc == alarm.plc &&
                                  decide_is_under(decide_fold(alarm.name), decide_fold(tag.name)));
        }
        for (const OpenAlarm& open : open_alarms)
        {
            if (!watched && open.alarm_id == alarm.id && !end_alarm(store, alarm.id, now_ms))
            {
                return false;
            }
        }
    }
    return true;
}

bool store_history(Store& store, const Point& point, int count, std::vector<HistoryRow>& rows)
{
    rows.clear();
    sqlite3_stmt* statement =
        prepare(store, "SELECT t, type, good, value FROM history WHERE point_id = ?1 "
                       "ORDER BY t DESC LIMIT ?2");
    sqlite3_bind_int64(statement, 1, point.id);
    sqlite3_bind_int(statement, 2, count);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        HistoryRow row;
        row.time_ms = sqlite3_column_int64(statement, 0);
        row.value.type = (BulkType)sqlite3_column_int(statement, 1);
        row.value.good = sqlite3_column_int(statement, 2) != 0;
        column_value(statement, 3, row.value);
        rows.push_back(row);
    }
    std::reverse(rows.begin(), rows.end());
    return finish(store, statement);
}

bool store_alarm_rows(Store& store, int count, bool only_on, std::vector<AlarmRow>& rows)
{
    rows.clear();
    sqlite3_stmt* statement = prepare(
        store, "SELECT e.began, e.ended, e.end_seen, e.value_type, e.value, p.name, a.id, a.name, "
               "a.kind, a.low, a.high, a.deadband, a.delay_ms, a.severity, a.message "
               "FROM (SELECT * FROM alarm_events WHERE ?2 = 0 OR ended IS NULL "
               "      ORDER BY began DESC LIMIT ?1) e "
               "JOIN alarms a ON a.id = e.alarm_id JOIN plcs p ON p.id = a.plc_id "
               "ORDER BY e.began, a.id");
    sqlite3_bind_int(statement, 1, count);
    sqlite3_bind_int(statement, 2, only_on ? 1 : 0);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        AlarmRow row;
        read_alarm(statement, 6, row.alarm);
        row.alarm.began_ms = sqlite3_column_int64(statement, 0);
        row.alarm.on = sqlite3_column_type(statement, 1) == SQLITE_NULL;
        row.ended_ms = sqlite3_column_int64(statement, 1);
        row.end_seen = sqlite3_column_int(statement, 2) != 0;
        row.value.type = (BulkType)sqlite3_column_int(statement, 3);
        row.value.good = true;
        column_value(statement, 4, row.value);
        row.plc = column_text(statement, 5);
        rows.push_back(row);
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

// id, name, kind, low, high, deadband, delay_ms, severity, message from this column on.
static void read_alarm(sqlite3_stmt* statement, int column, Alarm& alarm)
{
    alarm.id = sqlite3_column_int64(statement, column);
    alarm.name = column_text(statement, column + 1);
    alarm.kind = (AlarmKind)sqlite3_column_int(statement, column + 2);
    alarm.low = sqlite3_column_double(statement, column + 3);
    alarm.high = sqlite3_column_double(statement, column + 4);
    alarm.deadband = sqlite3_column_double(statement, column + 5);
    alarm.delay_ms = sqlite3_column_int(statement, column + 6);
    alarm.severity = (Severity)sqlite3_column_int(statement, column + 7);
    alarm.message = column_text(statement, column + 8);
}

static bool bind_row(sqlite3_stmt* statement, const Row& row, int64_t recent_id)
{
    sqlite3_bind_int64(statement, 1, row.id);
    switch (row.kind)
    {
        case RowKind::POINT:
            sqlite3_bind_int64(statement, 2, row.plc_id);
            bind_text(statement, 3, row.name);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            return true;
        case RowKind::POINT_CHANGED:
            bind_text(statement, 3, row.name);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            return true;
        case RowKind::VALUE:
            sqlite3_bind_int64(statement, 1, recent_id);
            sqlite3_bind_int64(statement, 2, row.id);
            sqlite3_bind_int64(statement, 3, row.time_ms);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            sqlite3_bind_int(statement, 5, row.value.good ? 1 : 0);
            bind_value(statement, 6, row.value);
            return true;
        case RowKind::ALARM_BEGAN:
            sqlite3_bind_int64(statement, 2, row.time_ms);
            bind_value(statement, 3, row.value);
            sqlite3_bind_int(statement, 4, (int)row.value.type);
            return true;
        case RowKind::ALARM_ENDED:
            sqlite3_bind_int64(statement, 2, row.time_ms);
            sqlite3_bind_int64(statement, 3, row.end_ms);
            sqlite3_bind_int(statement, 4, row.flag ? 1 : 0);
            return true;
        case RowKind::PLC_STATE:
            sqlite3_bind_int64(statement, 2, row.time_ms);
            sqlite3_bind_int(statement, 3, row.flag ? 1 : 0);
            sqlite3_bind_int(statement, 4, row.number);
            bind_text(statement, 5, row.text);
            return true;
        case RowKind::TAG_ERROR:
        case RowKind::ALARM_PROBLEM:
            bind_text(statement, 2, row.text);
            return true;
        case RowKind::DEADBAND_PROBLEM:
            sqlite3_bind_int64(statement, 1, row.plc_id);
            bind_text(statement, 2, row.text);
            bind_text(statement, 3, row.name);
            return true;
    }
    return false;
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
    sqlite3_stmt* statement =
        prepare(store, "UPDATE alarm_events SET ended = MAX(?2, began + 1), end_seen = 0 "
                       "WHERE alarm_id = ?1 AND ended IS NULL");
    sqlite3_bind_int64(statement, 1, alarm_id);
    sqlite3_bind_int64(statement, 2, now_ms);
    sqlite3_step(statement);
    return finish(store, statement);
}

// t, type, good, value from this column on.
static void take_last(sqlite3_stmt* statement, int column, Point& point)
{
    point.last_ms = sqlite3_column_int64(statement, column);
    point.last = BulkValue();
    point.last.type = (BulkType)sqlite3_column_int(statement, column + 1);
    point.last.good = sqlite3_column_int(statement, column + 2) != 0;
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

static bool check_kind(Store& store, const char* path)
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
    if (version != SCHEMA_VERSION)
    {
        return fail("'%s' was made by another version of this program (%d, this one wants %d)",
                    path, version, SCHEMA_VERSION);
    }
    return true;
}
