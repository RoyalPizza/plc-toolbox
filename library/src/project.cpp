// SQLite: create, open, schema, configuration CRUD, value insert, history.
// Sections 5.6 and 5.9.

#include "project.hpp"
#include "engine.hpp"
#include "utf8.hpp"

#include "sqlite3.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const char* SCHEMA_SQL =
    "CREATE TABLE plcs ("
    "  id       INTEGER PRIMARY KEY,"
    "  name     TEXT NOT NULL UNIQUE,"
    "  protocol INTEGER NOT NULL,"
    "  address  TEXT NOT NULL);"

    "CREATE TABLE groups ("
    "  id        INTEGER PRIMARY KEY,"
    "  plc_id    INTEGER NOT NULL REFERENCES plcs(id) ON DELETE CASCADE,"
    "  name      TEXT NOT NULL,"
    "  period_ms INTEGER NOT NULL,"
    "  UNIQUE(plc_id, name));"

    "CREATE TABLE tags ("
    "  id       INTEGER PRIMARY KEY,"
    "  group_id INTEGER NOT NULL REFERENCES groups(id) ON DELETE CASCADE,"
    "  name     TEXT NOT NULL,"
    "  type     INTEGER NOT NULL,"
    "  UNIQUE(group_id, name));"

    // t is unix milliseconds, UTC, off the wall clock.
    "CREATE TABLE tag_values ("
    "  tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,"
    "  t      INTEGER NOT NULL,"
    "  good   INTEGER NOT NULL,"
    "  i      INTEGER,"
    "  f      REAL);"
    "CREATE INDEX tag_values_tag_t ON tag_values(tag_id, t);"

    // Charts are configured by the GUI in milestone 3. The tables are created
    // now so that a project file made today opens there without a migration.
    "CREATE TABLE charts ("
    "  id          INTEGER PRIMARY KEY,"
    "  name        TEXT NOT NULL UNIQUE,"
    "  window_ms   INTEGER NOT NULL,"
    "  interval_ms INTEGER NOT NULL,"
    "  y_auto      INTEGER NOT NULL,"
    "  y_min REAL, y_max REAL);"

    "CREATE TABLE chart_tags ("
    "  chart_id INTEGER NOT NULL REFERENCES charts(id) ON DELETE CASCADE,"
    "  tag_id   INTEGER NOT NULL REFERENCES tags(id)   ON DELETE CASCADE,"
    "  color    INTEGER NOT NULL,"
    "  PRIMARY KEY (chart_id, tag_id));"

    "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);"
    "INSERT INTO meta (key, value) VALUES ('schema_version', '1');";

// ---------------------------------------------------------------------------
//  Small sqlite helpers.
// ---------------------------------------------------------------------------

static int db_exec(Project* project, const char* sql)
{
    char* msg = 0;
    if (sqlite3_exec(project->db, sql, 0, 0, &msg) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", msg ? msg : "unknown error");
        sqlite3_free(msg);
        return -1;
    }
    sqlite3_free(msg);
    return 0;
}

static void copy_text(char* dst, int size, const unsigned char* src)
{
    if (!src)
    {
        dst[0] = 0;
        return;
    }
    strncpy(dst, (const char*)src, (size_t)size - 1);
    dst[size - 1] = 0;
}

// Why a row with a name could not be written. Nearly always, the name is taken.
static void set_name_error(Project* project, const char* what, const char* name)
{
    if (sqlite3_extended_errcode(project->db) == SQLITE_CONSTRAINT_UNIQUE)
    {
        plc_set_error("%s '%s': that name is already used", what, name);
        return;
    }
    plc_set_error("%s '%s': %s", what, name, sqlite3_errmsg(project->db));
}

static bool name_is_ok(const char* what, const char* name)
{
    if (!name || !name[0])
    {
        plc_set_error("a %s needs a name", what);
        return false;
    }
    if (strlen(name) >= MAX_NAME)
    {
        plc_set_error("a %s name can be at most %d characters", what, MAX_NAME - 1);
        return false;
    }
    return true;
}

static int plc_index_of_id(Project* project, int id)
{
    for (int i = 0; i < project->plc_count; i++)
    {
        if (project->plcs[i].id == id)
        {
            return i;
        }
    }
    return -1;
}

static int group_index_of_id(Project* project, int id)
{
    for (int i = 0; i < project->group_count; i++)
    {
        if (project->groups[i].id == id)
        {
            return i;
        }
    }
    return -1;
}

static int tag_index_of_id(Project* project, int id)
{
    for (int i = 0; i < project->tag_count; i++)
    {
        if (project->tags[i].id == id)
        {
            return i;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
//  Loading. Groups come out ordered by device and tags ordered by group, which
//  is what makes a group's tags a contiguous slice of Project.tags.
//
//  A file holding more than the fixed arrays can take fails here, naming what
//  overflowed. It is never silently truncated: a project that half-loaded would
//  log a subset of its tags and look like it was working.
// ---------------------------------------------------------------------------

static int load_plcs(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT id, name, protocol, address FROM plcs ORDER BY id";

    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    project->plc_count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        if (project->plc_count >= MAX_PLCS)
        {
            plc_set_error("project holds more than %d plcs", MAX_PLCS);
            sqlite3_finalize(statement);
            return -1;
        }

        Plc* plc = &project->plcs[project->plc_count++];
        memset(plc, 0, sizeof(*plc));
        plc->id = sqlite3_column_int(statement, 0);
        copy_text(plc->name, MAX_NAME, sqlite3_column_text(statement, 1));
        plc->protocol = sqlite3_column_int(statement, 2);
        copy_text(plc->address, MAX_ADDRESS, sqlite3_column_text(statement, 3));
        plc->sock = -1;
        plc->health = HEALTH_UNKNOWN;
    }

    sqlite3_finalize(statement);
    return 0;
}

static int load_groups(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT id, plc_id, name, period_ms FROM groups"
                      " ORDER BY plc_id, id";

    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    project->group_count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        if (project->group_count >= MAX_GROUPS)
        {
            plc_set_error("project holds more than %d groups", MAX_GROUPS);
            sqlite3_finalize(statement);
            return -1;
        }

        Group* g = &project->groups[project->group_count];
        memset(g, 0, sizeof(*g));
        g->id = sqlite3_column_int(statement, 0);
        g->plc_index = plc_index_of_id(project, sqlite3_column_int(statement, 1));
        copy_text(g->name, MAX_NAME, sqlite3_column_text(statement, 2));
        g->period_ms = sqlite3_column_int(statement, 3);

        if (g->plc_index < 0)
        {
            plc_set_error("group '%s' points at a plc that is not there", g->name);
            sqlite3_finalize(statement);
            return -1;
        }
        project->group_count++;
    }

    sqlite3_finalize(statement);
    return 0;
}

static int load_tags(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT id, group_id, name, type FROM tags"
                      " ORDER BY group_id, id";

    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    project->tag_count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        if (project->tag_count >= MAX_TAGS)
        {
            plc_set_error("project holds more than %d tags", MAX_TAGS);
            sqlite3_finalize(statement);
            return -1;
        }

        Tag* t = &project->tags[project->tag_count];
        memset(t, 0, sizeof(*t));
        t->id = sqlite3_column_int(statement, 0);
        t->group_index = group_index_of_id(project, sqlite3_column_int(statement, 1));
        copy_text(t->name, MAX_NAME, sqlite3_column_text(statement, 2));
        t->type = (unsigned char)sqlite3_column_int(statement, 3);
        t->health = HEALTH_UNKNOWN;

        if (t->group_index < 0)
        {
            plc_set_error("tag '%s' points at a group that is not there", t->name);
            sqlite3_finalize(statement);
            return -1;
        }
        project->tag_count++;
    }

    sqlite3_finalize(statement);

    // Tags arrived ordered by group, so each group's tags are already adjacent.
    // All that is left is to record where each slice starts and how long it is.
    for (int i = 0; i < project->tag_count; i++)
    {
        Group* g = &project->groups[project->tags[i].group_index];
        if (g->tag_count == 0)
        {
            g->first_tag = i;
        }
        g->tag_count++;
    }

    return 0;
}

static int load_charts(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT id, name, window_ms, interval_ms, y_auto, y_min, y_max"
                      " FROM charts ORDER BY id";

    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    project->chart_count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        if (project->chart_count >= MAX_CHARTS)
        {
            plc_set_error("project holds more than %d charts", MAX_CHARTS);
            sqlite3_finalize(statement);
            return -1;
        }

        Chart* c = &project->charts[project->chart_count++];
        memset(c, 0, sizeof(*c));
        c->id = sqlite3_column_int(statement, 0);
        copy_text(c->name, MAX_NAME, sqlite3_column_text(statement, 1));
        c->window_ms = sqlite3_column_int(statement, 2);
        c->interval_ms = sqlite3_column_int(statement, 3);
        c->y_auto = sqlite3_column_int(statement, 4);
        c->y_min = sqlite3_column_double(statement, 5);
        c->y_max = sqlite3_column_double(statement, 6);
    }

    sqlite3_finalize(statement);
    return 0;
}

// Ordered by chart and, within a chart, by the order the tags were added, so a
// chart's series are a contiguous slice and their colors stay put.
static int load_chart_tags(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT chart_id, tag_id, color FROM chart_tags"
                      " ORDER BY chart_id, rowid";

    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    project->chart_tag_count = 0;
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        if (project->chart_tag_count >= MAX_CHART_TAGS)
        {
            plc_set_error("project holds more than %d chart series", MAX_CHART_TAGS);
            sqlite3_finalize(statement);
            return -1;
        }

        ChartTag* ct = &project->chart_tags[project->chart_tag_count];
        memset(ct, 0, sizeof(*ct));
        ct->tag_index = tag_index_of_id(project, sqlite3_column_int(statement, 1));
        ct->color = (unsigned int)sqlite3_column_int64(statement, 2);

        int chart_id = sqlite3_column_int(statement, 0);
        ct->chart_index = -1;
        for (int i = 0; i < project->chart_count; i++)
        {
            if (project->charts[i].id == chart_id)
            {
                ct->chart_index = i;
            }
        }

        if (ct->chart_index < 0 || ct->tag_index < 0)
        {
            plc_set_error("a chart series points at something that is not there");
            sqlite3_finalize(statement);
            return -1;
        }
        project->chart_tag_count++;
    }

    sqlite3_finalize(statement);

    // Same trick as a group's tags: they arrived ordered, so all that is left is
    // to record where each chart's slice starts and how long it is.
    for (int i = 0; i < project->chart_tag_count; i++)
    {
        Chart* c = &project->charts[project->chart_tags[i].chart_index];
        if (c->series_count == 0)
        {
            c->first_series = i;
        }
        c->series_count++;
    }

    return 0;
}

// Rows in the file, and when the newest was written. The count reads the whole
// index, so it runs on open and after a delete, never per frame.
#define EXACT_ROWS 1000000 // counted no further than this

// Neither number may cost a read of the whole history: a month of recording is a hundred
// million rows. So past EXACT_ROWS the count is the highest row id, which still includes
// whatever was deleted.
static int load_totals(Project* project)
{
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT (SELECT COUNT(*) FROM (SELECT 1 FROM tag_values LIMIT ?1)),"
                      " (SELECT MAX(rowid) FROM tag_values),"
                      " (SELECT MAX((SELECT MAX(t) FROM tag_values WHERE tag_id = tags.id))"
                      "  FROM tags)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, nullptr) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, EXACT_ROWS);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        int count = sqlite3_column_int(statement, 0);
        project->value_rows = count < EXACT_ROWS ? count : sqlite3_column_int(statement, 1);
        project->recorded_to_ms = sqlite3_column_int64(statement, 2);
    }
    sqlite3_finalize(statement);
    return 0;
}

static int project_load(Project* project)
{
    if (load_plcs(project) < 0)
    {
        return -1;
    }
    if (load_groups(project) < 0)
    {
        return -1;
    }
    if (load_tags(project) < 0)
    {
        return -1;
    }
    if (load_charts(project) < 0)
    {
        return -1;
    }
    if (load_chart_tags(project) < 0)
    {
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  Lifecycle.
// ---------------------------------------------------------------------------

// How long to wait for another program (the command line tool, say) to let go of the file.
constexpr int BUSY_TIMEOUT_MS = 1000;

static int open_db(Project* project, const char* path)
{
    memset(project, 0, sizeof(*project));

    if (sqlite3_open(path, &project->db) != SQLITE_OK)
    {
        plc_set_error("cannot open '%s': %s", path,
                      project->db ? sqlite3_errmsg(project->db) : "out of memory");
        sqlite3_close(project->db);
        project->db = 0;
        return -1;
    }

    strncpy(project->path, path, MAX_PATH_CHARS - 1);
    project->path[MAX_PATH_CHARS - 1] = 0;

    sqlite3_busy_timeout(project->db, BUSY_TIMEOUT_MS);
    return 0;
}

// Only for a file known to be ours: the journal mode is written into the file.
static int configure_db(Project* project)
{
    // WAL is what lets another program read while the engine writes.
    return db_exec(project, "PRAGMA journal_mode = WAL;"
                            "PRAGMA foreign_keys = ON;"
                            "PRAGMA synchronous  = NORMAL;");
}

static bool delete_file(const char* path)
{
    std::wstring wide_path = utf8_to_wide(path);
    return DeleteFileW(wide_path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

// Overwrites an existing file. The GUI never hits that case -- it creates
// projects through the native save dialog, which prompts on its own -- but the
// CLI does it without asking, so a mistyped path destroys a project.
int project_create(Project* project, const char* path)
{
    char side[MAX_PATH_CHARS + 8];

    if (!delete_file(path))
    {
        plc_set_error("cannot replace '%s': it is open in another program, or read-only", path);
        return -1;
    }
    snprintf(side, sizeof(side), "%s-wal", path);
    delete_file(side);
    snprintf(side, sizeof(side), "%s-shm", path);
    delete_file(side);

    if (open_db(project, path) < 0)
    {
        return -1;
    }

    if (configure_db(project) < 0 || db_exec(project, SCHEMA_SQL) < 0)
    {
        project_close(project);
        return -1;
    }
    return 0;
}

int project_open(Project* project, const char* path)
{
    // sqlite3_open would happily create an empty file here, which is not what
    // "open" means to anybody.
    if (GetFileAttributesW(utf8_to_wide(path).c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        plc_set_error("no project file at '%s'", path);
        return -1;
    }

    if (open_db(project, path) < 0)
    {
        return -1;
    }

    // No migration machinery in milestone 1: anything but version 1 is refused.
    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT value FROM meta WHERE key = 'schema_version'";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("'%s' is not a Suii project file", path);
        project_close(project);
        return -1;
    }

    int version = -1;
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        version = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);

    if (version != SCHEMA_VERSION)
    {
        plc_set_error("'%s' is schema version %d, this build reads version %d", path, version,
                      SCHEMA_VERSION);
        project_close(project);
        return -1;
    }

    if (configure_db(project) < 0 || project_load(project) < 0 || load_totals(project) < 0)
    {
        project_close(project);
        return -1;
    }
    return 0;
}

void project_close(Project* project)
{
    // Closing out from under a running engine would strand its connections and
    // whatever the protocol allocated behind them, so stop it first.
    engine_stop(project);

    if (project->db)
    {
        sqlite3_close(project->db);
        project->db = 0;
    }
    memset(project, 0, sizeof(*project));
}

// ---------------------------------------------------------------------------
//  Configuration. Stopped only, and each change is committed together with the
//  reload that follows it.
// ---------------------------------------------------------------------------

static int config_ready(Project* project)
{
    if (!project->db)
    {
        plc_set_error("no project is open");
        return -1;
    }
    if (project->running)
    {
        plc_set_error("configuration is frozen while the engine is running");
        return -1;
    }
    return 0;
}

// Reload inside the open transaction and commit. If the new configuration will
// not fit the fixed arrays, roll the change back and reload what was there
// before, so a refused edit leaves the project exactly as it was.
static int config_apply(Project* project)
{
    if (project_load(project) < 0)
    {
        sqlite3_exec(project->db, "ROLLBACK", 0, 0, 0);
        project_load(project);
        return -1;
    }
    return db_exec(project, "COMMIT");
}

// Abandon the open transaction, keeping the error already in the buffer.
static int config_fail(Project* project)
{
    sqlite3_exec(project->db, "ROLLBACK", 0, 0, 0);
    project_load(project);
    return -1;
}

int project_add_plc(Project* project, const char* name, int protocol, const char* address)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (!name_is_ok("plc", name))
    {
        return -1;
    }
    if (protocol < 0 || protocol >= PROTO_COUNT)
    {
        plc_set_error("protocol %d is not one this build knows", protocol);
        return -1;
    }
    if (!address)
    {
        address = "";
    }

    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO plcs (name, protocol, address) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 2, protocol);
    sqlite3_bind_text(statement, 3, address, -1, SQLITE_STATIC);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot add plc", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    int id = (int)sqlite3_last_insert_rowid(project->db);
    if (config_apply(project) < 0)
    {
        return -1;
    }
    return plc_index_of_id(project, id);
}

int project_add_group(Project* project, int plc_index, const char* name, int period_ms)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (plc_index < 0 || plc_index >= project->plc_count)
    {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }
    if (!name_is_ok("group", name))
    {
        return -1;
    }

    // Sub-10 ms is not achievable over TCP to a real PLC. Clamping here rather
    // than at engine start keeps the stored period the honest one. The clamp is
    // left in the error buffer for a caller that wants to report it; the add
    // itself still succeeds.
    if (period_ms < MIN_PERIOD_MS)
    {
        plc_set_error("group '%s': poll rate %d ms raised to the %d ms minimum", name, period_ms,
                      MIN_PERIOD_MS);
        period_ms = MIN_PERIOD_MS;
    }

    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO groups (plc_id, name, period_ms) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_int(statement, 1, project->plcs[plc_index].id);
    sqlite3_bind_text(statement, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 3, period_ms);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot add group", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    int id = (int)sqlite3_last_insert_rowid(project->db);
    if (config_apply(project) < 0)
    {
        return -1;
    }
    return group_index_of_id(project, id);
}

int project_add_tag(Project* project, int group_index, const char* name, int type)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (group_index < 0 || group_index >= project->group_count)
    {
        plc_set_error("there is no group at index %d", group_index);
        return -1;
    }
    if (!name_is_ok("tag", name))
    {
        return -1;
    }
    if (type < 0 || type >= TAG_TYPE_COUNT)
    {
        plc_set_error("tag '%s': type %d is not one this build knows", name, type);
        return -1;
    }

    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO tags (group_id, name, type) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_int(statement, 1, project->groups[group_index].id);
    sqlite3_bind_text(statement, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 3, type);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot add tag", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    int id = (int)sqlite3_last_insert_rowid(project->db);
    if (config_apply(project) < 0)
    {
        return -1;
    }

    for (int i = 0; i < project->tag_count; i++)
    {
        if (project->tags[i].id == id)
        {
            return i;
        }
    }
    return -1;
}

// Changes one row in place, so its id, and with it the history and the charts, stay.
// name is ?1, number ?2, text ?3 if there is one, id ?4.
static int config_update(Project* project, const char* sql, const char* name, int number,
                         const char* text, int id)
{
    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, nullptr) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 2, number);
    if (text != nullptr)
    {
        sqlite3_bind_text(statement, 3, text, -1, SQLITE_STATIC);
    }
    sqlite3_bind_int(statement, 4, id);
    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot save", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);
    return config_apply(project);
}

int project_update_plc(Project* project, int plc_index, const char* name, int protocol,
                       const char* address)
{
    if (config_ready(project) < 0 || !name_is_ok("plc", name))
    {
        return -1;
    }
    if (plc_index < 0 || plc_index >= project->plc_count)
    {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }
    if (protocol < 0 || protocol >= PROTO_COUNT)
    {
        plc_set_error("protocol %d is not one this build knows", protocol);
        return -1;
    }
    return config_update(project,
                         "UPDATE plcs SET name = ?1, protocol = ?2, address = ?3 WHERE id = ?4",
                         name, protocol, address ? address : "", project->plcs[plc_index].id);
}

int project_update_group(Project* project, int group_index, const char* name, int period_ms)
{
    if (config_ready(project) < 0 || !name_is_ok("group", name))
    {
        return -1;
    }
    if (group_index < 0 || group_index >= project->group_count)
    {
        plc_set_error("there is no group at index %d", group_index);
        return -1;
    }
    period_ms = period_ms < MIN_PERIOD_MS ? MIN_PERIOD_MS : period_ms; // as when adding one
    return config_update(project, "UPDATE groups SET name = ?1, period_ms = ?2 WHERE id = ?4",
                         name, period_ms, nullptr, project->groups[group_index].id);
}

int project_update_tag(Project* project, int tag_index, const char* name, int type)
{
    if (config_ready(project) < 0 || !name_is_ok("tag", name))
    {
        return -1;
    }
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (type < 0 || type >= TAG_TYPE_COUNT)
    {
        plc_set_error("tag '%s': type %d is not one this build knows", name, type);
        return -1;
    }
    return config_update(project, "UPDATE tags SET name = ?1, type = ?2 WHERE id = ?4", name, type,
                         nullptr, project->tags[tag_index].id);
}

// The cascade takes everything below with it. Deleting a tag deletes its
// history along with it, and nothing asks first.
static int config_delete(Project* project, const char* sql, int id)
{
    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_int(statement, 1, id);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    if (config_apply(project) < 0)
    {
        return -1;
    }
    return load_totals(project);
}

int project_delete_plc(Project* project, int plc_index)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (plc_index < 0 || plc_index >= project->plc_count)
    {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }
    return config_delete(project, "DELETE FROM plcs WHERE id = ?", project->plcs[plc_index].id);
}

int project_delete_group(Project* project, int group_index)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (group_index < 0 || group_index >= project->group_count)
    {
        plc_set_error("there is no group at index %d", group_index);
        return -1;
    }
    return config_delete(project, "DELETE FROM groups WHERE id = ?",
                         project->groups[group_index].id);
}

int project_delete_tag(Project* project, int tag_index)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    return config_delete(project, "DELETE FROM tags WHERE id = ?", project->tags[tag_index].id);
}

int project_reload(Project* project)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    return project_load(project);
}

// ---------------------------------------------------------------------------
//  Charts. Section 7.5. A chart is edited in place, unlike a device: its window
//  and limits are knobs you turn while looking at the result, and turning one
//  cascades nothing. Stopped only for now, like every other configuration
//  change -- whether a chart may be edited while recording is still open.
// ---------------------------------------------------------------------------

int project_find_chart(Project* project, const char* name)
{
    for (int i = 0; i < project->chart_count; i++)
    {
        if (strcmp(project->charts[i].name, name) == 0)
        {
            return i;
        }
    }
    plc_set_error("no chart named '%s'", name);
    return -1;
}

// A sample interval below the poll floor is not real for the same reason a poll
// rate below it is not (section 5.7), and a window narrower than one sample
// would draw a single point. Both are clamped here so the stored numbers are
// the ones that will be used; the explanation is left in the error buffer and
// the call still succeeds.
static void clamp_chart(const char* name, int* window_ms, int* interval_ms)
{
    if (*interval_ms < MIN_PERIOD_MS)
    {
        plc_set_error("chart '%s': sample interval %d ms raised to the %d ms minimum", name,
                      *interval_ms, MIN_PERIOD_MS);
        *interval_ms = MIN_PERIOD_MS;
    }
    if (*window_ms < *interval_ms)
    {
        plc_set_error("chart '%s': window %d ms widened to one %d ms sample", name, *window_ms,
                      *interval_ms);
        *window_ms = *interval_ms;
    }
}

int project_add_chart(Project* project, const char* name, int window_ms, int interval_ms)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (!name_is_ok("chart", name))
    {
        return -1;
    }
    clamp_chart(name, &window_ms, &interval_ms);

    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO charts (name, window_ms, interval_ms, y_auto, y_min, y_max)"
                      " VALUES (?, ?, ?, 1, 0, 0)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 2, window_ms);
    sqlite3_bind_int(statement, 3, interval_ms);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot add chart", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    int id = (int)sqlite3_last_insert_rowid(project->db);
    if (config_apply(project) < 0)
    {
        return -1;
    }

    for (int i = 0; i < project->chart_count; i++)
    {
        if (project->charts[i].id == id)
        {
            return i;
        }
    }
    return -1;
}

int project_update_chart(Project* project, int chart_index, const char* name, int window_ms,
                         int interval_ms, int y_auto, double y_min, double y_max)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (chart_index < 0 || chart_index >= project->chart_count)
    {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    if (!name_is_ok("chart", name))
    {
        return -1;
    }
    clamp_chart(name, &window_ms, &interval_ms);

    if (!y_auto && y_max <= y_min)
    {
        plc_set_error("chart '%s': manual y axis needs max above min", name);
        return -1;
    }

    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "UPDATE charts SET name = ?, window_ms = ?, interval_ms = ?,"
                      " y_auto = ?, y_min = ?, y_max = ? WHERE id = ?";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(statement, 2, window_ms);
    sqlite3_bind_int(statement, 3, interval_ms);
    sqlite3_bind_int(statement, 4, y_auto ? 1 : 0);
    sqlite3_bind_double(statement, 5, y_min);
    sqlite3_bind_double(statement, 6, y_max);
    sqlite3_bind_int(statement, 7, project->charts[chart_index].id);

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        set_name_error(project, "cannot update chart", name);
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    return config_apply(project);
}

int project_delete_chart(Project* project, int chart_index)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (chart_index < 0 || chart_index >= project->chart_count)
    {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    // The cascade takes the chart's series with it. No value row is touched:
    // deleting a chart throws away a view of the history, not the history.
    return config_delete(project, "DELETE FROM charts WHERE id = ?",
                         project->charts[chart_index].id);
}

// chart_id and tag_id, in that order, are bound to ? 1 and 2.
static int chart_tag_exec(Project* project, const char* sql, int chart_id, int tag_id,
                          unsigned int color, int bind_color)
{
    if (db_exec(project, "BEGIN") < 0)
    {
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return config_fail(project);
    }
    sqlite3_bind_int(statement, 1, chart_id);
    sqlite3_bind_int(statement, 2, tag_id);
    if (bind_color)
    {
        sqlite3_bind_int64(statement, 3, (int64_t)color);
    }

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        sqlite3_finalize(statement);
        return config_fail(project);
    }
    sqlite3_finalize(statement);

    return config_apply(project);
}

static int chart_and_tag(Project* project, int chart_index, int tag_index)
{
    if (config_ready(project) < 0)
    {
        return -1;
    }
    if (chart_index < 0 || chart_index >= project->chart_count)
    {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    return 0;
}

int project_add_chart_tag(Project* project, int chart_index, int tag_index, unsigned int color)
{
    if (chart_and_tag(project, chart_index, tag_index) < 0)
    {
        return -1;
    }

    return chart_tag_exec(project,
                          "INSERT INTO chart_tags (chart_id, tag_id, color)"
                          " VALUES (?, ?, ?)",
                          project->charts[chart_index].id, project->tags[tag_index].id, color, 1);
}

int project_set_chart_color(Project* project, int chart_index, int tag_index, unsigned int color)
{
    if (chart_and_tag(project, chart_index, tag_index) < 0)
    {
        return -1;
    }

    return chart_tag_exec(project,
                          "UPDATE chart_tags SET color = ?3"
                          " WHERE chart_id = ?1 AND tag_id = ?2",
                          project->charts[chart_index].id, project->tags[tag_index].id, color, 1);
}

int project_delete_chart_tag(Project* project, int chart_index, int tag_index)
{
    if (chart_and_tag(project, chart_index, tag_index) < 0)
    {
        return -1;
    }

    return chart_tag_exec(project, "DELETE FROM chart_tags WHERE chart_id = ? AND tag_id = ?",
                          project->charts[chart_index].id, project->tags[tag_index].id, 0, 0);
}

// ---------------------------------------------------------------------------
//  Values. The engine is the only writer.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  Lookups. A linear scan over tens of items, which is what the whole project
//  is sized for -- an index would cost more to keep straight than it saves.
// ---------------------------------------------------------------------------

int project_find_plc(Project* project, const char* name)
{
    for (int i = 0; i < project->plc_count; i++)
    {
        if (strcmp(project->plcs[i].name, name) == 0)
        {
            return i;
        }
    }
    plc_set_error("no plc named '%s'", name);
    return -1;
}

int project_find_group(Project* project, int plc_index, const char* name)
{
    for (int i = 0; i < project->group_count; i++)
    {
        if (project->groups[i].plc_index == plc_index &&
            strcmp(project->groups[i].name, name) == 0)
        {
            return i;
        }
    }

    if (plc_index >= 0 && plc_index < project->plc_count)
    {
        plc_set_error("plc '%s' has no group named '%s'", project->plcs[plc_index].name, name);
    }
    else
    {
        plc_set_error("there is no plc at index %d", plc_index);
    }
    return -1;
}

int project_find_tag(Project* project, int group_index, const char* name)
{
    for (int i = 0; i < project->tag_count; i++)
    {
        if (project->tags[i].group_index == group_index &&
            strcmp(project->tags[i].name, name) == 0)
        {
            return i;
        }
    }

    if (group_index >= 0 && group_index < project->group_count)
    {
        plc_set_error("group '%s' has no tag named '%s'", project->groups[group_index].name, name);
    }
    else
    {
        plc_set_error("there is no group at index %d", group_index);
    }
    return -1;
}

int project_begin(Project* project)
{
    return db_exec(project, "BEGIN");
}

int project_commit(Project* project)
{
    return db_exec(project, "COMMIT");
}

int project_rollback(Project* project)
{
    return db_exec(project, "ROLLBACK");
}

int project_insert_value(Project* project, int tag_index, int64_t t_ms, Value v)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "INSERT INTO tag_values (tag_id, t, good, i, f)"
                      " VALUES (?, ?, ?, ?, ?)";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    sqlite3_bind_int(statement, 1, project->tags[tag_index].id);
    sqlite3_bind_int64(statement, 2, t_ms);
    sqlite3_bind_int(statement, 3, v.good ? 1 : 0);

    // One column carries the value and the other stays null, so a row read back
    // cold still says which half of the struct meant anything.
    if (v.type == TAG_REAL)
    {
        sqlite3_bind_null(statement, 4);
        sqlite3_bind_double(statement, 5, (double)v.f);
    }
    else
    {
        sqlite3_bind_int(statement, 4, v.i);
        sqlite3_bind_null(statement, 5);
    }

    if (sqlite3_step(statement) != SQLITE_DONE)
    {
        plc_set_error("cannot log tag '%s': %s", project->tags[tag_index].name,
                      sqlite3_errmsg(project->db));
        sqlite3_finalize(statement);
        return -1;
    }
    sqlite3_finalize(statement);
    project->value_rows++;
    return 0;
}

// Columns are good, i, f in that order, starting at first_col.
static void row_to_value(sqlite3_stmt* statement, int first_col, unsigned char type, Value* out)
{
    out->type = type;
    out->good = (unsigned char)(sqlite3_column_int(statement, first_col) ? 1 : 0);
    out->i = sqlite3_column_int(statement, first_col + 1);
    out->f = (float)sqlite3_column_double(statement, first_col + 2);

    // A row from before the tag's type was changed filled the other column.
    // Neither filled is a real that was not a number, which SQLite keeps as null.
    if (type == TAG_REAL && sqlite3_column_type(statement, first_col + 2) == SQLITE_NULL)
    {
        bool is_nan = sqlite3_column_type(statement, first_col + 1) == SQLITE_NULL;
        out->f = is_nan ? NAN : (float)out->i;
    }
    else if (type != TAG_REAL && sqlite3_column_type(statement, first_col + 1) == SQLITE_NULL)
    {
        out->i = (int32_t)sqlite3_column_double(statement, first_col + 2);
    }
}

// A row as one plottable number: whichever column it actually filled, and NaN
// for a bad one so the plot draws a gap instead of a line across the outage. So does a real
// that is not a number, or is infinite: there is nowhere on the scale to draw it.
static double row_to_plot(sqlite3_stmt* statement, int first_col)
{
    if (!sqlite3_column_int(statement, first_col))
    {
        return (double)NAN;
    }
    if (sqlite3_column_type(statement, first_col + 2) != SQLITE_NULL)
    {
        double value = sqlite3_column_double(statement, first_col + 2);
        return isfinite(value) ? value : (double)NAN;
    }
    if (sqlite3_column_type(statement, first_col + 1) == SQLITE_NULL)
    {
        return (double)NAN;
    }
    return (double)sqlite3_column_int(statement, first_col + 1);
}

// The live value of a tag is its most recent stored row. Returns 1 when there
// is one, 0 when the tag has never been logged.
int project_last_value(Project* project, int tag_index, Value* out)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT good, i, f FROM tag_values WHERE tag_id = ?"
                      " ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, project->tags[tag_index].id);

    int found = 0;
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        row_to_value(statement, 0, project->tags[tag_index].type, out);
        found = 1;
    }
    sqlite3_finalize(statement);
    return found;
}

// Fills times[] and values[] in time order and returns how many rows landed.
int project_history(Project* project, int tag_index, int64_t from_ms, int64_t to_ms,
                    int64_t* times, Value* values, int max)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (max <= 0)
    {
        return 0;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT t, good, i, f FROM tag_values"
                      " WHERE tag_id = ? AND t >= ? AND t <= ?"
                      " ORDER BY t LIMIT ?";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, project->tags[tag_index].id);
    sqlite3_bind_int64(statement, 2, from_ms);
    sqlite3_bind_int64(statement, 3, to_ms);
    sqlite3_bind_int(statement, 4, max);

    int count = 0;
    while (count < max && sqlite3_step(statement) == SQLITE_ROW)
    {
        times[count] = sqlite3_column_int64(statement, 0);
        row_to_value(statement, 1, project->tags[tag_index].type, &values[count]);
        count++;
    }
    sqlite3_finalize(statement);
    return count;
}

// One statement run once per tag. Each lookup reads a single row off the
// (tag_id, t) index, so the cost does not grow with the length of the history --
// one GROUP BY over the table would read all of it, every frame.
int project_last_values(Project* project, Value* out, unsigned char* have, int max)
{
    if (max < project->tag_count)
    {
        plc_set_error("last values need room for %d tags, got %d", project->tag_count, max);
        return -1;
    }

    for (int i = 0; i < project->tag_count; i++)
    {
        memset(&out[i], 0, sizeof(out[i]));
        out[i].type = project->tags[i].type;
        if (have)
        {
            have[i] = 0;
        }
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT good, i, f FROM tag_values WHERE tag_id = ?"
                      " ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, nullptr) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }

    int found = 0;
    for (int i = 0; i < project->tag_count; i++)
    {
        sqlite3_reset(statement);
        sqlite3_bind_int(statement, 1, project->tags[i].id);
        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            continue;
        }
        row_to_value(statement, 0, project->tags[i].type, &out[i]);
        if (have)
        {
            have[i] = 1;
        }
        found++;
    }
    sqlite3_finalize(statement);
    return found;
}

// One chart series, built by holding the last known value across the gaps
// between change-only rows (section 7.5). The seed query is what makes a window
// that opens in the middle of a flat stretch draw the value that was in force
// rather than nothing.
int project_series(Project* project, int tag_index, int64_t from_ms, int64_t to_ms,
                   int interval_ms, double* times, double* values, int max)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (interval_ms < MIN_PERIOD_MS)
    {
        interval_ms = MIN_PERIOD_MS;
    }
    if (max <= 0 || to_ms < from_ms)
    {
        return 0;
    }

    int tag_id = project->tags[tag_index].id;

    // Too many points for the caller's buffer means wider steps, never a shorter
    // window: cutting it short would drop the newest part, the part being watched.
    int64_t step_ms = interval_ms;
    if ((to_ms - from_ms) / step_ms + 2 > max)
    {
        step_ms = max > 2 ? (to_ms - from_ms) / (max - 2) + 1 : to_ms - from_ms + 1;
    }

    // Sample on fixed clock instants, not offsets from the window's moving edge.
    // Otherwise every frame samples different instants and short pulses flicker.
    int64_t first_ms = (from_ms + step_ms - 1) / step_ms * step_ms;

    // Whatever was in force when the window opened, if anything.
    double held = (double)NAN;
    sqlite3_stmt* statement = nullptr;
    const char* seed = "SELECT good, i, f FROM tag_values"
                       " WHERE tag_id = ? AND t <= ? ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(project->db, seed, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, tag_id);
    sqlite3_bind_int64(statement, 2, from_ms);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        held = row_to_plot(statement, 0);
    }
    sqlite3_finalize(statement);

    const char* sql = "SELECT t, good, i, f FROM tag_values"
                      " WHERE tag_id = ? AND t > ? AND t <= ? ORDER BY t";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, 0) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, tag_id);
    sqlite3_bind_int64(statement, 2, from_ms);
    sqlite3_bind_int64(statement, 3, to_ms);

    // Walk the rows and the sample instants together, one pass through each.
    int have_row = (sqlite3_step(statement) == SQLITE_ROW);
    int64_t row_t = have_row ? sqlite3_column_int64(statement, 0) : 0;

    int count = 0;
    for (int64_t next_ms = first_ms; count < max; next_ms += step_ms)
    {
        // The last sample is the window's end itself, so the line reaches the edge.
        int64_t at = next_ms < to_ms ? next_ms : to_ms;

        while (have_row && row_t <= at)
        {
            held = row_to_plot(statement, 1);
            have_row = (sqlite3_step(statement) == SQLITE_ROW);
            row_t = have_row ? sqlite3_column_int64(statement, 0) : 0;
        }

        times[count] = (double)at / 1000.0; // unix seconds, what ImPlot's time axis takes
        values[count] = held;
        count++;
        if (at == to_ms)
        {
            break;
        }
    }

    sqlite3_finalize(statement);
    return count;
}

// Points a curve_thinned step can take: its first row's two, and its last row's two.
#define CURVE_POINTS_PER_STEP 4
#define CURVE_STEPS 1000 // about a point a pixel

// A curve being built, point by point, from rows in time order.
struct Curve
{
    double* times;
    double* values;
    int count;
    int64_t from_ms;
    int64_t period_ms;
    int64_t last_ms; // the row before, and what it held
    double last;
};

static void curve_point(Curve* curve, int64_t at_ms, double value)
{
    curve->times[curve->count] = (double)at_ms / 1000.0;
    curve->values[curve->count] = value;
    curve->count++;
}

// Rows further apart than this had unchanged polls between.
static bool curve_was_held(const Curve* curve, int64_t row_ms)
{
    return !isnan(curve->last) && row_ms - curve->last_ms > curve->period_ms * 3 / 2;
}

// Adds a row: up to two points. After rows that were left out it is joined with a plain line,
// since the value was moving in between.
static void curve_row(Curve* curve, int64_t row_ms, double value, bool rows_left_out)
{
    if (!isnan(curve->last) && isnan(value))
    {
        curve_point(curve, row_ms, curve->last);
    }
    else if (!rows_left_out && curve_was_held(curve, row_ms))
    {
        curve_point(curve, row_ms - curve->period_ms, curve->last);
    }
    // A value held since long ago need not start further back than the edge.
    int64_t edge_ms = curve->from_ms - curve->period_ms;
    curve_point(curve, row_ms > edge_ms ? row_ms : edge_ms, value);
    curve->last_ms = row_ms;
    curve->last = value;
}

// A curve with more rows than there is room for. The time is cut into steps, and each gives
// its first change and its last value, found through the index: the cost follows the number of
// steps, not the length of the recording, and a pulse shorter than a step still shows. Steps
// start on fixed clock instants, or the shape would shimmer as the view slides.
static int curve_thinned(Project* project, int tag_id, int64_t end_ms, Curve* curve, int max)
{
    const char* sql[2] = { "SELECT t, good, i, f FROM tag_values WHERE tag_id = ?1 AND t > ?2"
                           " AND t <= ?3 ORDER BY t LIMIT 1",
                           "SELECT t, good, i, f FROM tag_values WHERE tag_id = ?1 AND t > ?2"
                           " AND t <= ?3 ORDER BY t DESC LIMIT 1" };
    sqlite3_stmt* find[2] = {};
    for (int i = 0; i < 2; i++)
    {
        if (sqlite3_prepare_v2(project->db, sql[i], -1, &find[i], nullptr) != SQLITE_OK)
        {
            plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
            sqlite3_finalize(find[0]);
            return -1;
        }
        sqlite3_bind_int(find[i], 1, tag_id);
    }

    int steps = max / CURVE_POINTS_PER_STEP - 3; // the ends are cut short, and need room too
    steps = steps > CURVE_STEPS ? CURVE_STEPS : steps < 1 ? 1 : steps;
    int64_t step_ms = (end_ms - curve->from_ms) / steps + 1;

    // The row in force at the left edge, then on from it.
    sqlite3_bind_int64(find[1], 2, INT64_MIN);
    sqlite3_bind_int64(find[1], 3, curve->from_ms);
    if (sqlite3_step(find[1]) == SQLITE_ROW)
    {
        curve_row(curve, sqlite3_column_int64(find[1], 0), row_to_plot(find[1], 1), false);
    }
    int64_t done_ms = curve->from_ms;
    while (curve->count + CURVE_POINTS_PER_STEP <= max)
    {
        sqlite3_reset(find[0]);
        sqlite3_bind_int64(find[0], 2, done_ms);
        sqlite3_bind_int64(find[0], 3, end_ms);
        if (sqlite3_step(find[0]) != SQLITE_ROW)
        {
            break;
        }
        int64_t first_ms = sqlite3_column_int64(find[0], 0);
        curve_row(curve, first_ms, row_to_plot(find[0], 1), false);

        done_ms = (first_ms / step_ms + 1) * step_ms - 1; // the end of the step it is in
        done_ms = done_ms > end_ms ? end_ms : done_ms;
        sqlite3_reset(find[1]);
        sqlite3_bind_int64(find[1], 2, first_ms);
        sqlite3_bind_int64(find[1], 3, done_ms);
        if (sqlite3_step(find[1]) == SQLITE_ROW)
        {
            curve_row(curve, sqlite3_column_int64(find[1], 0), row_to_plot(find[1], 1), true);
        }
    }
    sqlite3_finalize(find[0]);
    sqlite3_finalize(find[1]);
    return 0;
}

int project_curve(Project* project, int tag_index, int64_t from_ms, int64_t to_ms, double* times,
                  double* values, int max)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (to_ms < from_ms || max < 2 * CURVE_POINTS_PER_STEP)
    {
        return 0;
    }

    const Tag* tag = &project->tags[tag_index];
    Curve empty = {};
    empty.times = times;
    empty.values = values;
    empty.from_ms = from_ms;
    empty.period_ms = project->groups[tag->group_index].period_ms;
    empty.last = (double)NAN;
    Curve curve = empty;
    int64_t end_ms = to_ms + curve.period_ms;

    // From the row in force when the window opens to one poll past its end, so the line runs off
    // both edges.
    const char* sql = "SELECT t, good, i, f FROM tag_values WHERE tag_id = ?1 AND t <= ?3"
                      " AND t >= COALESCE((SELECT MAX(t) FROM tag_values"
                      "                    WHERE tag_id = ?1 AND t <= ?2), ?2) ORDER BY t";
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, nullptr) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, tag->id);
    sqlite3_bind_int64(statement, 2, from_ms);
    sqlite3_bind_int64(statement, 3, end_ms);

    bool fits = true;
    while (fits && sqlite3_step(statement) == SQLITE_ROW)
    {
        fits = curve.count + 3 <= max; // two for this row, and one for the window's end
        if (fits)
        {
            curve_row(&curve, sqlite3_column_int64(statement, 0), row_to_plot(statement, 1),
                      false);
        }
    }
    sqlite3_finalize(statement);

    if (!fits)
    {
        curve = empty;
        if (curve_thinned(project, tag->id, end_ms, &curve, max - 1) < 0)
        {
            return -1;
        }
    }

    // Still holding. Within a poll of the last row nobody knows yet, so the line stops there.
    if (curve_was_held(&curve, to_ms))
    {
        curve_point(&curve, to_ms, curve.last);
    }
    return curve.count;
}

int project_value_at(Project* project, int tag_index, int64_t t_ms, Value* out)
{
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    const char* sql = "SELECT good, i, f FROM tag_values"
                      " WHERE tag_id = ? AND t <= ? ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(project->db, sql, -1, &statement, nullptr) != SQLITE_OK)
    {
        plc_set_error("sqlite: %s", sqlite3_errmsg(project->db));
        return -1;
    }
    sqlite3_bind_int(statement, 1, project->tags[tag_index].id);
    sqlite3_bind_int64(statement, 2, t_ms);

    int found = 0;
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        row_to_value(statement, 0, project->tags[tag_index].type, out);
        found = 1;
    }
    sqlite3_finalize(statement);
    return found;
}

const char* plc_sqlite_version(void)
{
    return sqlite3_libversion();
}
