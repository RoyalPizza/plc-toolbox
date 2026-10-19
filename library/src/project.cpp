// SQLite: create, open, schema, configuration CRUD, value insert, history.
// Sections 5.6 and 5.9.

#include "project.h"
#include "engine.h"
#include "sqlite3.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *g_schema =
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

static int db_exec(Project *p, const char *sql)
{
    char *msg = 0;
    if (sqlite3_exec(p->db, sql, 0, 0, &msg) != SQLITE_OK) {
        plc_set_error("sqlite: %s", msg ? msg : "unknown error");
        sqlite3_free(msg);
        return -1;
    }
    sqlite3_free(msg);
    return 0;
}

static void copy_text(char *dst, int size, const unsigned char *src)
{
    if (!src) {
        dst[0] = 0;
        return;
    }
    strncpy(dst, (const char *)src, (size_t)size - 1);
    dst[size - 1] = 0;
}

static int plc_index_of_id(Project *p, int id)
{
    for (int i = 0; i < p->plc_count; i++)
        if (p->plcs[i].id == id)
            return i;
    return -1;
}

static int group_index_of_id(Project *p, int id)
{
    for (int i = 0; i < p->group_count; i++)
        if (p->groups[i].id == id)
            return i;
    return -1;
}

static int tag_index_of_id(Project *p, int id)
{
    for (int i = 0; i < p->tag_count; i++)
        if (p->tags[i].id == id)
            return i;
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

static int load_plcs(Project *p)
{
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT id, name, protocol, address FROM plcs ORDER BY id";

    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    p->plc_count = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (p->plc_count >= MAX_PLCS) {
            plc_set_error("project holds more than %d plcs", MAX_PLCS);
            sqlite3_finalize(st);
            return -1;
        }

        Plc *plc = &p->plcs[p->plc_count++];
        memset(plc, 0, sizeof(*plc));
        plc->id = sqlite3_column_int(st, 0);
        copy_text(plc->name, MAX_NAME, sqlite3_column_text(st, 1));
        plc->protocol = sqlite3_column_int(st, 2);
        copy_text(plc->address, MAX_ADDRESS, sqlite3_column_text(st, 3));
        plc->sock   = -1;
        plc->health = HEALTH_UNKNOWN;
    }

    sqlite3_finalize(st);
    return 0;
}

static int load_groups(Project *p)
{
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT id, plc_id, name, period_ms FROM groups"
                      " ORDER BY plc_id, id";

    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    p->group_count = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (p->group_count >= MAX_GROUPS) {
            plc_set_error("project holds more than %d groups", MAX_GROUPS);
            sqlite3_finalize(st);
            return -1;
        }

        Group *g = &p->groups[p->group_count];
        memset(g, 0, sizeof(*g));
        g->id        = sqlite3_column_int(st, 0);
        g->plc_index = plc_index_of_id(p, sqlite3_column_int(st, 1));
        copy_text(g->name, MAX_NAME, sqlite3_column_text(st, 2));
        g->period_ms = sqlite3_column_int(st, 3);

        if (g->plc_index < 0) {
            plc_set_error("group '%s' points at a plc that is not there", g->name);
            sqlite3_finalize(st);
            return -1;
        }
        p->group_count++;
    }

    sqlite3_finalize(st);
    return 0;
}

static int load_tags(Project *p)
{
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT id, group_id, name, type FROM tags"
                      " ORDER BY group_id, id";

    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    p->tag_count = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (p->tag_count >= MAX_TAGS) {
            plc_set_error("project holds more than %d tags", MAX_TAGS);
            sqlite3_finalize(st);
            return -1;
        }

        Tag *t = &p->tags[p->tag_count];
        memset(t, 0, sizeof(*t));
        t->id          = sqlite3_column_int(st, 0);
        t->group_index = group_index_of_id(p, sqlite3_column_int(st, 1));
        copy_text(t->name, MAX_NAME, sqlite3_column_text(st, 2));
        t->type   = (unsigned char)sqlite3_column_int(st, 3);
        t->health = HEALTH_UNKNOWN;

        if (t->group_index < 0) {
            plc_set_error("tag '%s' points at a group that is not there", t->name);
            sqlite3_finalize(st);
            return -1;
        }
        p->tag_count++;
    }

    sqlite3_finalize(st);

    // Tags arrived ordered by group, so each group's tags are already adjacent.
    // All that is left is to record where each slice starts and how long it is.
    for (int i = 0; i < p->tag_count; i++) {
        Group *g = &p->groups[p->tags[i].group_index];
        if (g->tag_count == 0)
            g->first_tag = i;
        g->tag_count++;
    }

    return 0;
}

static int load_charts(Project *p)
{
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT id, name, window_ms, interval_ms, y_auto, y_min, y_max"
                      " FROM charts ORDER BY id";

    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    p->chart_count = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (p->chart_count >= MAX_CHARTS) {
            plc_set_error("project holds more than %d charts", MAX_CHARTS);
            sqlite3_finalize(st);
            return -1;
        }

        Chart *c = &p->charts[p->chart_count++];
        memset(c, 0, sizeof(*c));
        c->id = sqlite3_column_int(st, 0);
        copy_text(c->name, MAX_NAME, sqlite3_column_text(st, 1));
        c->window_ms   = sqlite3_column_int(st, 2);
        c->interval_ms = sqlite3_column_int(st, 3);
        c->y_auto      = sqlite3_column_int(st, 4);
        c->y_min       = sqlite3_column_double(st, 5);
        c->y_max       = sqlite3_column_double(st, 6);
    }

    sqlite3_finalize(st);
    return 0;
}

// Ordered by chart and, within a chart, by the order the tags were added, so a
// chart's series are a contiguous slice and their colors stay put.
static int load_chart_tags(Project *p)
{
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT chart_id, tag_id, color FROM chart_tags"
                      " ORDER BY chart_id, rowid";

    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    p->chart_tag_count = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (p->chart_tag_count >= MAX_CHART_TAGS) {
            plc_set_error("project holds more than %d chart series", MAX_CHART_TAGS);
            sqlite3_finalize(st);
            return -1;
        }

        ChartTag *ct = &p->chart_tags[p->chart_tag_count];
        memset(ct, 0, sizeof(*ct));
        ct->tag_index = tag_index_of_id(p, sqlite3_column_int(st, 1));
        ct->color     = (unsigned int)sqlite3_column_int64(st, 2);

        int chart_id = sqlite3_column_int(st, 0);
        ct->chart_index = -1;
        for (int i = 0; i < p->chart_count; i++)
            if (p->charts[i].id == chart_id)
                ct->chart_index = i;

        if (ct->chart_index < 0 || ct->tag_index < 0) {
            plc_set_error("a chart series points at something that is not there");
            sqlite3_finalize(st);
            return -1;
        }
        p->chart_tag_count++;
    }

    sqlite3_finalize(st);

    // Same trick as a group's tags: they arrived ordered, so all that is left is
    // to record where each chart's slice starts and how long it is.
    for (int i = 0; i < p->chart_tag_count; i++) {
        Chart *c = &p->charts[p->chart_tags[i].chart_index];
        if (c->series_count == 0)
            c->first_series = i;
        c->series_count++;
    }

    return 0;
}

static int project_load(Project *p)
{
    if (load_plcs(p) < 0)        return -1;
    if (load_groups(p) < 0)      return -1;
    if (load_tags(p) < 0)        return -1;
    if (load_charts(p) < 0)      return -1;
    if (load_chart_tags(p) < 0)  return -1;
    return 0;
}

// ---------------------------------------------------------------------------
//  Lifecycle.
// ---------------------------------------------------------------------------

static int open_db(Project *p, const char *path)
{
    memset(p, 0, sizeof(*p));

    if (sqlite3_open(path, &p->db) != SQLITE_OK) {
        plc_set_error("cannot open '%s': %s", path,
                      p->db ? sqlite3_errmsg(p->db) : "out of memory");
        sqlite3_close(p->db);
        p->db = 0;
        return -1;
    }

    strncpy(p->path, path, MAX_PATH_CHARS - 1);
    p->path[MAX_PATH_CHARS - 1] = 0;

    // WAL is what lets the GUI and CLI read while the engine writes.
    if (db_exec(p, "PRAGMA journal_mode = WAL;"
                   "PRAGMA foreign_keys = ON;"
                   "PRAGMA synchronous  = NORMAL;") < 0) {
        sqlite3_close(p->db);
        p->db = 0;
        return -1;
    }
    return 0;
}

// Overwrites an existing file. The GUI never hits that case -- it creates
// projects through the native save dialog, which prompts on its own -- but the
// CLI does it without asking, so a mistyped path destroys a project.
int project_create(Project *p, const char *path)
{
    char side[MAX_PATH_CHARS + 8];

    remove(path);
    snprintf(side, sizeof(side), "%s-wal", path);
    remove(side);
    snprintf(side, sizeof(side), "%s-shm", path);
    remove(side);

    if (open_db(p, path) < 0)
        return -1;

    if (db_exec(p, g_schema) < 0) {
        project_close(p);
        return -1;
    }
    return 0;
}

int project_open(Project *p, const char *path)
{
    // sqlite3_open would happily create an empty file here, which is not what
    // "open" means to anybody.
    FILE *probe = fopen(path, "rb");
    if (!probe) {
        plc_set_error("no project file at '%s'", path);
        return -1;
    }
    fclose(probe);

    if (open_db(p, path) < 0)
        return -1;

    // No migration machinery in milestone 1: anything but version 1 is refused.
    sqlite3_stmt *st = 0;
    const char *sql = "SELECT value FROM meta WHERE key = 'schema_version'";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("'%s' is not a plc-toolbox project file", path);
        project_close(p);
        return -1;
    }

    int version = -1;
    if (sqlite3_step(st) == SQLITE_ROW)
        version = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);

    if (version != SCHEMA_VERSION) {
        plc_set_error("'%s' is schema version %d, this build reads version %d",
                      path, version, SCHEMA_VERSION);
        project_close(p);
        return -1;
    }

    if (project_load(p) < 0) {
        project_close(p);
        return -1;
    }
    return 0;
}

void project_close(Project *p)
{
    // Closing out from under a running engine would strand its connections and
    // whatever the protocol allocated behind them, so stop it first.
    engine_stop(p);

    if (p->db) {
        sqlite3_close(p->db);
        p->db = 0;
    }
    memset(p, 0, sizeof(*p));
}

// ---------------------------------------------------------------------------
//  Configuration. Stopped only, and each change is committed together with the
//  reload that follows it.
// ---------------------------------------------------------------------------

static int config_ready(Project *p)
{
    if (!p->db) {
        plc_set_error("no project is open");
        return -1;
    }
    if (p->running) {
        plc_set_error("configuration is frozen while the engine is running");
        return -1;
    }
    return 0;
}

// Reload inside the open transaction and commit. If the new configuration will
// not fit the fixed arrays, roll the change back and reload what was there
// before, so a refused edit leaves the project exactly as it was.
static int config_apply(Project *p)
{
    if (project_load(p) < 0) {
        sqlite3_exec(p->db, "ROLLBACK", 0, 0, 0);
        project_load(p);
        return -1;
    }
    return db_exec(p, "COMMIT");
}

// Abandon the open transaction, keeping the error already in the buffer.
static int config_fail(Project *p)
{
    sqlite3_exec(p->db, "ROLLBACK", 0, 0, 0);
    project_load(p);
    return -1;
}

int project_add_plc(Project *p, const char *name, int protocol, const char *address)
{
    if (config_ready(p) < 0)
        return -1;
    if (!name || !name[0]) {
        plc_set_error("a plc needs a name");
        return -1;
    }
    if (protocol < 0 || protocol >= PROTO_COUNT) {
        plc_set_error("protocol %d is not one this build knows", protocol);
        return -1;
    }
    if (!address)
        address = "";

    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    const char *sql = "INSERT INTO plcs (name, protocol, address) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int (st, 2, protocol);
    sqlite3_bind_text(st, 3, address, -1, SQLITE_STATIC);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot add plc '%s': %s", name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    int id = (int)sqlite3_last_insert_rowid(p->db);
    if (config_apply(p) < 0)
        return -1;
    return plc_index_of_id(p, id);
}

int project_add_group(Project *p, int plc_index, const char *name, int period_ms)
{
    if (config_ready(p) < 0)
        return -1;
    if (plc_index < 0 || plc_index >= p->plc_count) {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }
    if (!name || !name[0]) {
        plc_set_error("a group needs a name");
        return -1;
    }

    // Sub-10 ms is not achievable over TCP to a real PLC. Clamping here rather
    // than at engine start keeps the stored period the honest one. The clamp is
    // left in the error buffer for a caller that wants to report it; the add
    // itself still succeeds.
    if (period_ms < MIN_PERIOD_MS) {
        plc_set_error("group '%s': poll rate %d ms raised to the %d ms minimum",
                      name, period_ms, MIN_PERIOD_MS);
        period_ms = MIN_PERIOD_MS;
    }

    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    const char *sql = "INSERT INTO groups (plc_id, name, period_ms) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_int (st, 1, p->plcs[plc_index].id);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_int (st, 3, period_ms);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot add group '%s': %s", name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    int id = (int)sqlite3_last_insert_rowid(p->db);
    if (config_apply(p) < 0)
        return -1;
    return group_index_of_id(p, id);
}

int project_add_tag(Project *p, int group_index, const char *name, int type)
{
    if (config_ready(p) < 0)
        return -1;
    if (group_index < 0 || group_index >= p->group_count) {
        plc_set_error("there is no group at index %d", group_index);
        return -1;
    }
    if (!name || !name[0]) {
        plc_set_error("a tag needs a name");
        return -1;
    }
    if (type < 0 || type >= TAG_TYPE_COUNT) {
        plc_set_error("tag '%s': type %d is not one this build knows", name, type);
        return -1;
    }

    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    const char *sql = "INSERT INTO tags (group_id, name, type) VALUES (?, ?, ?)";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_int (st, 1, p->groups[group_index].id);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_int (st, 3, type);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot add tag '%s': %s", name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    int id = (int)sqlite3_last_insert_rowid(p->db);
    if (config_apply(p) < 0)
        return -1;

    for (int i = 0; i < p->tag_count; i++)
        if (p->tags[i].id == id)
            return i;
    return -1;
}

// The cascade takes everything below with it. Deleting a tag deletes its
// history along with it, and nothing asks first.
static int config_delete(Project *p, const char *sql, int id)
{
    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_int(st, 1, id);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    return config_apply(p);
}

int project_delete_plc(Project *p, int plc_index)
{
    if (config_ready(p) < 0)
        return -1;
    if (plc_index < 0 || plc_index >= p->plc_count) {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }
    return config_delete(p, "DELETE FROM plcs WHERE id = ?", p->plcs[plc_index].id);
}

int project_delete_group(Project *p, int group_index)
{
    if (config_ready(p) < 0)
        return -1;
    if (group_index < 0 || group_index >= p->group_count) {
        plc_set_error("there is no group at index %d", group_index);
        return -1;
    }
    return config_delete(p, "DELETE FROM groups WHERE id = ?", p->groups[group_index].id);
}

int project_delete_tag(Project *p, int tag_index)
{
    if (config_ready(p) < 0)
        return -1;
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    return config_delete(p, "DELETE FROM tags WHERE id = ?", p->tags[tag_index].id);
}

int project_reload(Project *p)
{
    if (config_ready(p) < 0)
        return -1;
    return project_load(p);
}

// ---------------------------------------------------------------------------
//  Charts. Section 7.5. A chart is edited in place, unlike a device: its window
//  and limits are knobs you turn while looking at the result, and turning one
//  cascades nothing. Stopped only for now, like every other configuration
//  change -- whether a chart may be edited while recording is still open.
// ---------------------------------------------------------------------------

int project_find_chart(Project *p, const char *name)
{
    for (int i = 0; i < p->chart_count; i++)
        if (strcmp(p->charts[i].name, name) == 0)
            return i;
    plc_set_error("no chart named '%s'", name);
    return -1;
}

// A sample interval below the poll floor is not real for the same reason a poll
// rate below it is not (section 5.7), and a window narrower than one sample
// would draw a single point. Both are clamped here so the stored numbers are
// the ones that will be used; the explanation is left in the error buffer and
// the call still succeeds.
static void clamp_chart(const char *name, int *window_ms, int *interval_ms)
{
    if (*interval_ms < MIN_PERIOD_MS) {
        plc_set_error("chart '%s': sample interval %d ms raised to the %d ms minimum",
                      name, *interval_ms, MIN_PERIOD_MS);
        *interval_ms = MIN_PERIOD_MS;
    }
    if (*window_ms < *interval_ms) {
        plc_set_error("chart '%s': window %d ms widened to one %d ms sample",
                      name, *window_ms, *interval_ms);
        *window_ms = *interval_ms;
    }
}

int project_add_chart(Project *p, const char *name, int window_ms, int interval_ms)
{
    if (config_ready(p) < 0)
        return -1;
    if (!name || !name[0]) {
        plc_set_error("a chart needs a name");
        return -1;
    }
    clamp_chart(name, &window_ms, &interval_ms);

    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    const char *sql = "INSERT INTO charts (name, window_ms, interval_ms, y_auto, y_min, y_max)"
                      " VALUES (?, ?, ?, 1, 0, 0)";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int (st, 2, window_ms);
    sqlite3_bind_int (st, 3, interval_ms);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot add chart '%s': %s", name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    int id = (int)sqlite3_last_insert_rowid(p->db);
    if (config_apply(p) < 0)
        return -1;

    for (int i = 0; i < p->chart_count; i++)
        if (p->charts[i].id == id)
            return i;
    return -1;
}

int project_update_chart(Project *p, int chart_index, const char *name,
                         int window_ms, int interval_ms,
                         int y_auto, double y_min, double y_max)
{
    if (config_ready(p) < 0)
        return -1;
    if (chart_index < 0 || chart_index >= p->chart_count) {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    if (!name || !name[0]) {
        plc_set_error("a chart needs a name");
        return -1;
    }
    clamp_chart(name, &window_ms, &interval_ms);

    if (!y_auto && y_max <= y_min) {
        plc_set_error("chart '%s': manual y axis needs max above min", name);
        return -1;
    }

    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    const char *sql = "UPDATE charts SET name = ?, window_ms = ?, interval_ms = ?,"
                      " y_auto = ?, y_min = ?, y_max = ? WHERE id = ?";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_text  (st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int   (st, 2, window_ms);
    sqlite3_bind_int   (st, 3, interval_ms);
    sqlite3_bind_int   (st, 4, y_auto ? 1 : 0);
    sqlite3_bind_double(st, 5, y_min);
    sqlite3_bind_double(st, 6, y_max);
    sqlite3_bind_int   (st, 7, p->charts[chart_index].id);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot update chart '%s': %s", name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    return config_apply(p);
}

int project_delete_chart(Project *p, int chart_index)
{
    if (config_ready(p) < 0)
        return -1;
    if (chart_index < 0 || chart_index >= p->chart_count) {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    // The cascade takes the chart's series with it. No value row is touched:
    // deleting a chart throws away a view of the history, not the history.
    return config_delete(p, "DELETE FROM charts WHERE id = ?", p->charts[chart_index].id);
}

// chart_id and tag_id, in that order, are bound to ? 1 and 2.
static int chart_tag_exec(Project *p, const char *sql, int chart_id, int tag_id,
                          unsigned int color, int bind_color)
{
    if (db_exec(p, "BEGIN") < 0)
        return -1;

    sqlite3_stmt *st = 0;
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return config_fail(p);
    }
    sqlite3_bind_int(st, 1, chart_id);
    sqlite3_bind_int(st, 2, tag_id);
    if (bind_color)
        sqlite3_bind_int64(st, 3, (int64_t)color);

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return config_fail(p);
    }
    sqlite3_finalize(st);

    return config_apply(p);
}

static int chart_and_tag(Project *p, int chart_index, int tag_index)
{
    if (config_ready(p) < 0)
        return -1;
    if (chart_index < 0 || chart_index >= p->chart_count) {
        plc_set_error("there is no chart at index %d", chart_index);
        return -1;
    }
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    return 0;
}

int project_add_chart_tag(Project *p, int chart_index, int tag_index, unsigned int color)
{
    if (chart_and_tag(p, chart_index, tag_index) < 0)
        return -1;

    return chart_tag_exec(p, "INSERT INTO chart_tags (chart_id, tag_id, color)"
                             " VALUES (?, ?, ?)",
                          p->charts[chart_index].id, p->tags[tag_index].id, color, 1);
}

int project_set_chart_color(Project *p, int chart_index, int tag_index, unsigned int color)
{
    if (chart_and_tag(p, chart_index, tag_index) < 0)
        return -1;

    return chart_tag_exec(p, "UPDATE chart_tags SET color = ?3"
                             " WHERE chart_id = ?1 AND tag_id = ?2",
                          p->charts[chart_index].id, p->tags[tag_index].id, color, 1);
}

int project_delete_chart_tag(Project *p, int chart_index, int tag_index)
{
    if (chart_and_tag(p, chart_index, tag_index) < 0)
        return -1;

    return chart_tag_exec(p, "DELETE FROM chart_tags WHERE chart_id = ? AND tag_id = ?",
                          p->charts[chart_index].id, p->tags[tag_index].id, 0, 0);
}

// ---------------------------------------------------------------------------
//  Values. The engine is the only writer.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  Lookups. A linear scan over tens of items, which is what the whole project
//  is sized for -- an index would cost more to keep straight than it saves.
// ---------------------------------------------------------------------------

int project_find_plc(Project *p, const char *name)
{
    for (int i = 0; i < p->plc_count; i++)
        if (strcmp(p->plcs[i].name, name) == 0)
            return i;
    plc_set_error("no plc named '%s'", name);
    return -1;
}

int project_find_group(Project *p, int plc_index, const char *name)
{
    for (int i = 0; i < p->group_count; i++)
        if (p->groups[i].plc_index == plc_index && strcmp(p->groups[i].name, name) == 0)
            return i;

    if (plc_index >= 0 && plc_index < p->plc_count)
        plc_set_error("plc '%s' has no group named '%s'", p->plcs[plc_index].name, name);
    else
        plc_set_error("there is no plc at index %d", plc_index);
    return -1;
}

int project_find_tag(Project *p, int group_index, const char *name)
{
    for (int i = 0; i < p->tag_count; i++)
        if (p->tags[i].group_index == group_index && strcmp(p->tags[i].name, name) == 0)
            return i;

    if (group_index >= 0 && group_index < p->group_count)
        plc_set_error("group '%s' has no tag named '%s'", p->groups[group_index].name, name);
    else
        plc_set_error("there is no group at index %d", group_index);
    return -1;
}

int project_value_count(Project *p)
{
    sqlite3_stmt *st = 0;

    if (sqlite3_prepare_v2(p->db, "SELECT COUNT(*) FROM tag_values", -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    int count = 0;
    if (sqlite3_step(st) == SQLITE_ROW)
        count = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return count;
}

int project_begin(Project *p)
{
    return db_exec(p, "BEGIN");
}

int project_commit(Project *p)
{
    return db_exec(p, "COMMIT");
}

int project_insert_value(Project *p, int tag_index, int64_t t_ms, Value v)
{
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }

    sqlite3_stmt *st = 0;
    const char *sql = "INSERT INTO tag_values (tag_id, t, good, i, f)"
                      " VALUES (?, ?, ?, ?, ?)";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    sqlite3_bind_int  (st, 1, p->tags[tag_index].id);
    sqlite3_bind_int64(st, 2, t_ms);
    sqlite3_bind_int  (st, 3, v.good ? 1 : 0);

    // One column carries the value and the other stays null, so a row read back
    // cold still says which half of the struct meant anything.
    if (v.type == TAG_REAL) {
        sqlite3_bind_null  (st, 4);
        sqlite3_bind_double(st, 5, (double)v.f);
    } else {
        sqlite3_bind_int (st, 4, v.i);
        sqlite3_bind_null(st, 5);
    }

    if (sqlite3_step(st) != SQLITE_DONE) {
        plc_set_error("cannot log tag '%s': %s",
                      p->tags[tag_index].name, sqlite3_errmsg(p->db));
        sqlite3_finalize(st);
        return -1;
    }
    sqlite3_finalize(st);
    return 0;
}

// Columns are good, i, f in that order, starting at first_col.
static void row_to_value(sqlite3_stmt *st, int first_col, unsigned char type, Value *out)
{
    out->type = type;
    out->good = (unsigned char)(sqlite3_column_int(st, first_col) ? 1 : 0);
    out->i    = sqlite3_column_int(st, first_col + 1);
    out->f    = (float)sqlite3_column_double(st, first_col + 2);
}

// A row as one plottable number: whichever column it actually filled, and NaN
// for a bad one so the plot draws a gap instead of a line across the outage.
static double row_to_plot(sqlite3_stmt *st, int first_col)
{
    if (!sqlite3_column_int(st, first_col))
        return (double)NAN;
    if (sqlite3_column_type(st, first_col + 2) != SQLITE_NULL)
        return sqlite3_column_double(st, first_col + 2);
    return (double)sqlite3_column_int(st, first_col + 1);
}

// The live value of a tag is its most recent stored row. Returns 1 when there
// is one, 0 when the tag has never been logged.
int project_last_value(Project *p, int tag_index, Value *out)
{
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }

    sqlite3_stmt *st = 0;
    const char *sql = "SELECT good, i, f FROM tag_values WHERE tag_id = ?"
                      " ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }
    sqlite3_bind_int(st, 1, p->tags[tag_index].id);

    int found = 0;
    if (sqlite3_step(st) == SQLITE_ROW) {
        row_to_value(st, 0, p->tags[tag_index].type, out);
        found = 1;
    }
    sqlite3_finalize(st);
    return found;
}

// Fills times[] and values[] in time order and returns how many rows landed.
int project_history(Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                    int64_t *times, Value *values, int max)
{
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (max <= 0)
        return 0;

    sqlite3_stmt *st = 0;
    const char *sql = "SELECT t, good, i, f FROM tag_values"
                      " WHERE tag_id = ? AND t >= ? AND t <= ?"
                      " ORDER BY t LIMIT ?";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }
    sqlite3_bind_int  (st, 1, p->tags[tag_index].id);
    sqlite3_bind_int64(st, 2, from_ms);
    sqlite3_bind_int64(st, 3, to_ms);
    sqlite3_bind_int  (st, 4, max);

    int count = 0;
    while (count < max && sqlite3_step(st) == SQLITE_ROW) {
        times[count] = sqlite3_column_int64(st, 0);
        row_to_value(st, 1, p->tags[tag_index].type, &values[count]);
        count++;
    }
    sqlite3_finalize(st);
    return count;
}

// The whole tag table in one statement rather than one statement per tag: the
// GUI reads this every frame (section 7.4), and 512 round trips a frame would
// be the wrong shape however fast each one is. The bare columns beside MAX(t)
// are sqlite's documented "row that holds the maximum" behaviour.
int project_last_values(Project *p, Value *out, unsigned char *have, int max)
{
    if (max < p->tag_count) {
        plc_set_error("last values need room for %d tags, got %d", p->tag_count, max);
        return -1;
    }

    for (int i = 0; i < p->tag_count; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        out[i].type = p->tags[i].type;
        if (have)
            have[i] = 0;
    }

    sqlite3_stmt *st = 0;
    const char *sql = "SELECT tag_id, good, i, f, MAX(t) FROM tag_values GROUP BY tag_id";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }

    int found = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        int index = tag_index_of_id(p, sqlite3_column_int(st, 0));
        if (index < 0)
            continue;               // a row whose tag is gone; the cascade will take it

        row_to_value(st, 1, p->tags[index].type, &out[index]);
        if (have)
            have[index] = 1;
        found++;
    }
    sqlite3_finalize(st);
    return found;
}

// One chart series, built by holding the last known value across the gaps
// between change-only rows (section 7.5). The seed query is what makes a window
// that opens in the middle of a flat stretch draw the value that was in force
// rather than nothing.
int project_series(Project *p, int tag_index, int64_t from_ms, int64_t to_ms,
                   int interval_ms, double *times, double *values, int max)
{
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (interval_ms < MIN_PERIOD_MS)
        interval_ms = MIN_PERIOD_MS;
    if (max <= 0 || to_ms < from_ms)
        return 0;

    int tag_id = p->tags[tag_index].id;
    int count  = (int)((to_ms - from_ms) / interval_ms) + 1;
    if (count > max)
        count = max;

    // Whatever was in force when the window opened, if anything.
    double held = (double)NAN;
    sqlite3_stmt *st = 0;
    const char *seed = "SELECT good, i, f FROM tag_values"
                       " WHERE tag_id = ? AND t <= ? ORDER BY t DESC LIMIT 1";
    if (sqlite3_prepare_v2(p->db, seed, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }
    sqlite3_bind_int  (st, 1, tag_id);
    sqlite3_bind_int64(st, 2, from_ms);
    if (sqlite3_step(st) == SQLITE_ROW)
        held = row_to_plot(st, 0);
    sqlite3_finalize(st);

    const char *sql = "SELECT t, good, i, f FROM tag_values"
                      " WHERE tag_id = ? AND t > ? AND t <= ? ORDER BY t";
    if (sqlite3_prepare_v2(p->db, sql, -1, &st, 0) != SQLITE_OK) {
        plc_set_error("sqlite: %s", sqlite3_errmsg(p->db));
        return -1;
    }
    sqlite3_bind_int  (st, 1, tag_id);
    sqlite3_bind_int64(st, 2, from_ms);
    sqlite3_bind_int64(st, 3, to_ms);

    // Walk the rows and the sample instants together, one pass through each.
    int     have_row = (sqlite3_step(st) == SQLITE_ROW);
    int64_t row_t    = have_row ? sqlite3_column_int64(st, 0) : 0;

    for (int k = 0; k < count; k++) {
        int64_t at = from_ms + (int64_t)k * interval_ms;

        while (have_row && row_t <= at) {
            held     = row_to_plot(st, 1);
            have_row = (sqlite3_step(st) == SQLITE_ROW);
            row_t    = have_row ? sqlite3_column_int64(st, 0) : 0;
        }

        times[k]  = (double)at / 1000.0;    // unix seconds, what ImPlot's time axis takes
        values[k] = held;
    }

    sqlite3_finalize(st);
    return count;
}
