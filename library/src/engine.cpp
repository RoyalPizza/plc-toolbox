// The tick loop (section 5.7) and the bounded one-shot operations (section 5.8).
// Both walk the same protocol table; the difference is that the loop holds its
// connections and records what it reads, while the one-shots connect, look, and
// leave no trace.

#include "engine.hpp"
#include "project.hpp"
#include "log.hpp"
#include "net.hpp"
#include "protocol.hpp"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>

// timeBeginPeriod, so the 1 ms idle sleep is really 1 ms and not the default
// ~15 ms. Named here rather than in every build script that links the library.
#pragma comment(lib, "winmm.lib")

#define LOST_TIME_MS 5000 // between two ticks

// One poll's worth of results. A group is a slice of Project.tags, so the
// largest possible read is every tag in the project. Static because the tick
// loop does not allocate.
static Value poll_scratch[MAX_TAGS];

// ---------------------------------------------------------------------------
//  Events and connections.
// ---------------------------------------------------------------------------

static void report(Project* project, bool failed, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(project->event_text, sizeof(project->event_text), format, args);
    va_end(args);

    project->event_failed = failed ? 1 : 0;
    project->event_count++;
    if (failed)
    {
        log_error("%s", project->event_text);
    }
    else
    {
        log_info("%s", project->event_text);
    }
}

static void set_health(Plc* plc, int health, const char* text)
{
    plc->health = health;
    snprintf(plc->health_text, sizeof(plc->health_text), "%s", text);
}

static void disconnect_plc(Plc* plc)
{
    protocol_disconnect(plc);
    plc->connected = 0;
    plc->connecting = 0;
    plc->writing = 0;
}

// Takes what protocol_connect_begin or _poll answered and puts it on the struct.
static void take_connect_result(Plc* plc, int result)
{
    plc->connected = result == 1 ? 1 : 0;
    plc->connecting = result == 0 ? 1 : 0;
    if (result == 1)
    {
        set_health(plc, HEALTH_GOOD, "connected");
    }
    else if (result < 0)
    {
        set_health(plc, HEALTH_BAD, plc_last_error());
    }
}

// Connects and waits for the answer. For the one-shot calls, which never retry.
static int connect_plc_now(Plc* plc)
{
    int result = protocol_connect_begin(plc);
    while (result == 0)
    {
        net_sleep(1);
        result = protocol_connect_poll(plc);
    }
    take_connect_result(plc, result);
    return result < 0 ? -1 : 0;
}

// Moves one PLC's connection along: starts a due attempt, or looks at the one under way.
static void tick_connection(Project* project, Plc* plc, int64_t now_ms)
{
    if (plc->connected || (!plc->connecting && now_ms < plc->retry_at_ms))
    {
        return;
    }

    bool was_bad = plc->health == HEALTH_BAD;
    int result = plc->connecting ? protocol_connect_poll(plc) : protocol_connect_begin(plc);
    take_connect_result(plc, result);

    if (result == 1)
    {
        report(project, false, "plc '%s' connected", plc->name);
    }
    else if (result < 0)
    {
        plc->retry_at_ms = now_ms + RECONNECT_MS;
        if (!was_bad) // say it once, not every five seconds
        {
            report(project, true, "%s -- retrying every %d s", plc_last_error(),
                   RECONNECT_MS / 1000);
        }
    }
}

// ---------------------------------------------------------------------------
//  Logging values. The transaction opens on the first changed value of a tick
//  and closes at the end of it, so a tick costs one commit however many rows it
//  produced -- and none at all if nothing moved.
// ---------------------------------------------------------------------------

static void record(Project* project, int tag_index, Value v, int64_t wall_ms, int* in_txn)
{
    Tag* t = &project->tags[tag_index];

    if (t->have_last && !plc_value_changed(v, t->last))
    {
        return;
    }

    // Leaving have_last alone on a failure means the next poll tries the same
    // value again rather than quietly skipping it forever.
    if (!*in_txn)
    {
        if (project_begin(project) < 0)
        {
            report(project, true, "not recording: %s", plc_last_error());
            return;
        }
        *in_txn = 1;
    }
    if (project_insert_value(project, tag_index, wall_ms, v) < 0)
    {
        report(project, true, "not recording: %s", plc_last_error());
        return;
    }

    t->last = v;
    t->have_last = 1;
    t->health = v.good ? HEALTH_GOOD : HEALTH_BAD;
}

// One commit for the whole tick. A disk that is full or a file another program
// has locked fails here: the rows are gone, so forget them and let the next poll
// write every tag again.
static void commit_tick(Project* project, int rows_before)
{
    if (project_commit(project) == 0)
    {
        return;
    }
    report(project, true, "not recording: %s", plc_last_error());
    project_rollback(project);
    project->value_rows = rows_before;
    for (int i = 0; i < project->tag_count; i++)
    {
        project->tags[i].have_last = 0;
    }
}

// A PLC dropped, for the reason in plc_last_error(). Mark it down, give every one
// of its tags a single good = 0 row -- change detection is what keeps that to one
// row and not one per poll for as long as it is out -- and let the reconnect timer
// take over.
static void drop_plc(Project* project, int plc_index, int64_t now_ms, int64_t wall_ms, int* in_txn)
{
    Plc* plc = &project->plcs[plc_index];

    set_health(plc, HEALTH_BAD, plc_last_error());
    report(project, true, "lost %s -- reconnecting", plc_last_error());
    plc->retry_at_ms = now_ms + RECONNECT_MS;
    protocol_drop(plc);
    plc->connected = 0;
    plc->connecting = 0;
    plc->writing = 0;

    for (int group_index = 0; group_index < project->group_count; group_index++)
    {
        Group* g = &project->groups[group_index];
        if (g->plc_index != plc_index)
        {
            continue;
        }
        g->pending = 0;

        for (int k = 0; k < g->tag_count; k++)
        {
            int tag_index = g->first_tag + k;
            Value bad = {};
            bad.type = project->tags[tag_index].type;
            record(project, tag_index, bad, wall_ms, in_txn);
        }
    }
}

// ---------------------------------------------------------------------------
//  Start, tick, stop.
// ---------------------------------------------------------------------------

// The chart holds a value until the next row, so without these two a stretch nobody recorded
// would be drawn as a flat line. Stopping repeats each good value, which marks how far it is
// known to hold; starting again ends it there with a good = 0 row, which draws as a gap.
// good is what to write: the value again, or the end of it.
static void mark_held_values(Project* project, int64_t wall_ms, bool good)
{
    static Value values[MAX_TAGS];
    static unsigned char have[MAX_TAGS];
    if (project_last_values(project, values, have, MAX_TAGS) <= 0)
    {
        return; // nothing recorded yet
    }

    int rows_before = project->value_rows;
    bool ok = project_begin(project) == 0;
    for (int i = 0; ok && i < project->tag_count; i++)
    {
        if (have[i] && values[i].good)
        {
            values[i].good = good ? 1 : 0;
            ok = project_insert_value(project, i, wall_ms, values[i]) == 0;
        }
    }
    if (ok)
    {
        commit_tick(project, rows_before);
        return;
    }
    report(project, true, "not recording: %s", plc_last_error());
    project_rollback(project);
    project->value_rows = rows_before;
}

// The computer slept, or something else held the program up for longer than a poll could
// explain. Nobody read anything in that time, so it must not be drawn as if nothing changed.
static void end_lost_time(Project* project, int64_t wall_ms)
{
    int64_t lost_ms = wall_ms - project->recorded_to_ms;
    if (lost_ms < LOST_TIME_MS)
    {
        return;
    }
    mark_held_values(project, project->recorded_to_ms + 1, false);
    for (int i = 0; i < project->tag_count; i++)
    {
        project->tags[i].have_last = 0;
    }
    report(project, true, "nothing was recorded for %d s: the computer slept or was held up",
           (int)(lost_ms / 1000));
}

int engine_start(Project* project)
{
    if (!project->db)
    {
        plc_set_error("no project is open");
        return -1;
    }
    if (project->running)
    {
        plc_set_error("the engine is already running");
        return -1;
    }
    if (project->plc_count == 0)
    {
        plc_set_error("this project has no plcs to poll");
        return -1;
    }

    timeBeginPeriod(1);
    if (project->recorded_to_ms + 1 < plc_wall_ms())
    {
        mark_held_values(project, project->recorded_to_ms + 1, false);
    }
    project->recorded_to_ms = plc_wall_ms();

    // Windows may turn the screen off, but must not put the computer to sleep.
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);

    int64_t now = plc_monotonic_ms();

    for (int i = 0; i < project->plc_count; i++)
    {
        project->plcs[i].retry_at_ms = now;
        set_health(&project->plcs[i], HEALTH_UNKNOWN, "connecting");
    }

    for (int i = 0; i < project->group_count; i++)
    {
        Group* g = &project->groups[i];
        if (g->period_ms < MIN_PERIOD_MS)
        {
            g->period_ms = MIN_PERIOD_MS;
        }
        g->next_due_ms = now;
        g->pending = 0;
    }

    // Clearing the last-value map is what makes the first poll after a start
    // write a row for every tag whether or not it moved. A chart then has a
    // real point at the moment recording began.
    for (int i = 0; i < project->tag_count; i++)
    {
        project->tags[i].have_last = 0;
        project->tags[i].health = HEALTH_UNKNOWN;
        project->tags[i].last = Value{};
    }

    project->stop_at_ms = 0;
    project->write_count = 0;
    project->writes_done = 0;
    project->writes_failed = 0;
    project->running = 1;
    return 0;
}

void engine_stop_after(Project* project, int budget_ms)
{
    project->stop_at_ms = plc_monotonic_ms() + budget_ms;
}

int engine_connecting_count(const Project* project)
{
    int count = 0;
    for (int i = 0; i < project->plc_count; i++)
    {
        count += project->plcs[i].connecting;
    }
    return count;
}

int engine_connected_count(const Project* project)
{
    int count = 0;
    for (int i = 0; i < project->plc_count; i++)
    {
        count += project->plcs[i].connected;
    }
    return count;
}

void engine_stop(Project* project)
{
    if (!project->running)
    {
        return;
    }

    for (int i = 0; i < project->write_count; i++)
    {
        if (project->write_queue[i].sent)
        {
            project->writes_failed++;
            report(project, true, "write to '%s' not confirmed: stopped before the PLC answered",
                   project->tags[project->write_queue[i].tag_index].name);
        }
    }
    for (int i = 0; i < project->plc_count; i++)
    {
        disconnect_plc(&project->plcs[i]);
    }
    for (int i = 0; i < project->group_count; i++)
    {
        project->groups[i].pending = 0;
    }

    mark_held_values(project, project->recorded_to_ms, true);
    project->write_count = 0;
    project->stop_at_ms = 0;
    project->running = 0;
    SetThreadExecutionState(ES_CONTINUOUS);
    timeEndPeriod(1);
}

// A connection carries one conversation at a time (section 5.4): there is nothing
// in a request or its answer that says which group it belonged to.
static bool plc_is_busy(const Project* project, int plc_index)
{
    if (project->plcs[plc_index].writing)
    {
        return true;
    }
    for (int i = 0; i < project->group_count; i++)
    {
        if (project->groups[i].plc_index == plc_index && project->groups[i].pending)
        {
            return true;
        }
    }
    return false;
}

// Keeping writes here rather than in the caller leaves the loop as the only thing
// that ever touches a connection. A write waits for its PLC to finish connecting or
// polling; one for a PLC that is down fails. The answer is looked for on later ticks.
// Returns how many it dealt with.
static int tick_writes(Project* project, int64_t now_ms, int64_t wall_ms, int* in_txn)
{
    int kept = 0;
    int handled = 0;

    for (int i = 0; i < project->write_count; i++)
    {
        WriteRequest request = project->write_queue[i];
        Tag* t = &project->tags[request.tag_index];
        int plc_index = project->groups[t->group_index].plc_index;
        Plc* plc = &project->plcs[plc_index];

        int result = 0;
        if (request.sent)
        {
            result = protocol_write_poll(plc, t);
        }
        else if (plc->connecting || plc_is_busy(project, plc_index))
        {
            project->write_queue[kept++] = request;
            continue;
        }
        else if (!plc->connected)
        {
            handled++;
            project->writes_failed++;
            report(project, true, "write to '%s' not sent: plc '%s' is not connected", t->name,
                   plc->name);
            continue;
        }

        else
        {
            handled++;
            result = protocol_write_begin(plc, t, request.value);
            request.sent = 1;
            plc->writing = result == 0 ? 1 : 0;
        }
        if (result == 0)
        {
            project->write_queue[kept++] = request;
            continue;
        }

        handled++;
        plc->writing = 0;
        if (result == 1)
        {
            char text[64];
            plc_value_text(request.value, text, sizeof(text));
            project->writes_done++;
            report(project, false, "wrote %s = %s", t->name, text);
            continue;
        }

        project->writes_failed++;
        report(project, true, "%s", plc_last_error()); // names the tag or the plc itself
        if (result == WRITE_BROKEN)
        {
            drop_plc(project, plc_index, now_ms, wall_ms, in_txn);
        }
    }

    project->write_count = kept;
    return handled;
}

// Fires one request on this PLC if a group is due. Of the groups that are, the one
// that has been waiting longest goes first, so a fast group cannot starve a slow
// one when ticks run long. Returns 1 if it sent something.
static int tick_request(Project* project, int plc_index, int64_t now_ms, int64_t wall_ms,
                        int* in_txn)
{
    Plc* plc = &project->plcs[plc_index];
    if (!plc->connected || plc_is_busy(project, plc_index))
    {
        return 0;
    }

    Group* due = nullptr;
    for (int i = 0; i < project->group_count; i++)
    {
        Group* g = &project->groups[i];
        if (g->plc_index != plc_index || g->tag_count == 0 || now_ms < g->next_due_ms)
        {
            continue;
        }
        if (due == nullptr || g->next_due_ms < due->next_due_ms)
        {
            due = g;
        }
    }

    if (due == nullptr)
    {
        if (protocol_idle(plc) < 0) // section 12.10
        {
            drop_plc(project, plc_index, now_ms, wall_ms, in_txn);
        }
        return 0;
    }
    if (protocol_poll_begin(plc, &project->tags[due->first_tag], due->tag_count) < 0)
    {
        drop_plc(project, plc_index, now_ms, wall_ms, in_txn);
        return 0;
    }
    due->pending = 1;
    return 1;
}

// Collects a group's answer if it has come back. One that is not ready stays
// pending and is asked again next tick. Returns 1 if it took one.
static int tick_reply(Project* project, Group* g, int64_t now_ms, int64_t wall_ms, int* in_txn)
{
    Plc* plc = &project->plcs[g->plc_index];
    if (!g->pending)
    {
        return 0;
    }

    int ready = protocol_poll_read(plc, &project->tags[g->first_tag], g->tag_count, poll_scratch);
    if (ready < 0)
    {
        drop_plc(project, g->plc_index, now_ms, wall_ms, in_txn);
        return 0;
    }
    if (ready == 0)
    {
        return 0;
    }

    for (int k = 0; k < g->tag_count; k++)
    {
        record(project, g->first_tag + k, poll_scratch[k], wall_ms, in_txn);
    }

    g->pending = 0;
    g->next_due_ms += g->period_ms;
    if (g->next_due_ms < now_ms) // fell behind; do not stampede
    {
        g->next_due_ms = now_ms + g->period_ms;
    }
    return 1;
}

void engine_tick(Project* project)
{
    if (!project->running)
    {
        return;
    }

    int64_t now = plc_monotonic_ms();

    // Stopping here rather than after the pass means the run ends on a committed
    // tick, with nothing left pending.
    if (project->stop_at_ms && now >= project->stop_at_ms)
    {
        engine_stop(project);
        return;
    }

    int64_t wall = plc_wall_ms();
    end_lost_time(project, wall);
    int rows_before = project->value_rows;
    int in_txn = 0;

    for (int i = 0; i < project->plc_count; i++)
    {
        tick_connection(project, &project->plcs[i], now);
    }

    int did_any = tick_writes(project, now, wall, &in_txn);
    for (int i = 0; i < project->plc_count; i++)
    {
        did_any += tick_request(project, i, now, wall, &in_txn);
    }
    for (int i = 0; i < project->group_count; i++)
    {
        did_any += tick_reply(project, &project->groups[i], now, wall, &in_txn);
    }

    if (in_txn)
    {
        commit_tick(project, rows_before);
    }
    project->recorded_to_ms = wall;

    if (did_any == 0)
    {
        net_sleep(1);
    }
}

int engine_write_tag(Project* project, int tag_index, Value v)
{
    if (!project->running)
    {
        plc_set_error("the engine is not running, so nothing would send the write");
        return -1;
    }
    if (tag_index < 0 || tag_index >= project->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (v.type != project->tags[tag_index].type)
    {
        plc_set_error("tag '%s' is %s, not %s", project->tags[tag_index].name,
                      plc_type_name(project->tags[tag_index].type), plc_type_name(v.type));
        return -1;
    }
    if (plc_value_fits(project->tags[tag_index].name, v.type, v) < 0)
    {
        return -1;
    }
    if (project->write_count >= MAX_WRITE_QUEUE)
    {
        plc_set_error("the write queue is full (%d pending)", MAX_WRITE_QUEUE);
        return -1;
    }

    v.good = 1;
    project->write_queue[project->write_count].tag_index = tag_index;
    project->write_queue[project->write_count].value = v;
    project->write_queue[project->write_count].sent = 0;
    project->write_count++;
    return 0;
}

// ---------------------------------------------------------------------------
//  One-shot operations (section 5.8).
//
//  A bounded path: start up, do one thing, dispose. Every call below is
//  diagnostic and never writes a value row, which is what separates them from a
//  bounded engine run -- a health check must not pollute the history a chart
//  replays. They refuse to run while the engine does, since a second connection
//  to a device the engine already holds answers a question nobody asked.
// ---------------------------------------------------------------------------

// Read one group, blocking up to POLL_TIMEOUT_MS. Only the one-shot path may do
// this; the tick loop never blocks on a PLC.
static int poll_group_now(Plc* plc, Group* g, Tag* tags, Value* out)
{
    if (protocol_poll_begin(plc, tags, g->tag_count) < 0)
    {
        return -1;
    }

    int64_t deadline = plc_monotonic_ms() + POLL_TIMEOUT_MS;
    for (;;)
    {
        int ready = protocol_poll_read(plc, tags, g->tag_count, out);
        if (ready < 0)
        {
            return -1;
        }
        if (ready > 0)
        {
            return 0;
        }
        if (plc_monotonic_ms() >= deadline)
        {
            plc_set_error("plc '%s' did not answer group '%s' within %d ms", plc->name, g->name,
                          POLL_TIMEOUT_MS);
            return -1;
        }
        Sleep(1);
    }
}

// Asks a PLC what tags it has. Adds nothing to the project -- the caller copies
// the names it wants into project_add_tag -- so a browse never changes the
// configuration behind anybody's back. Returns how many names it filled.
int plc_browse(Project* project, int plc_index, char names[][MAX_NAME], unsigned char* types,
               int max)
{
    if (!project->db)
    {
        plc_set_error("no project is open");
        return -1;
    }
    if (project->running)
    {
        plc_set_error("the engine is running; stop it before browsing");
        return -1;
    }
    if (plc_index < 0 || plc_index >= project->plc_count)
    {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }

    Plc* plc = &project->plcs[plc_index];
    if (connect_plc_now(plc) < 0)
    {
        return -1;
    }

    int count = protocol_browse(plc, names, types, max);
    disconnect_plc(plc);
    return count;
}

// Fills out[i] for project->tags[i] and returns how many it filled. Tags on a PLC
// that would not answer come back with good = 0 rather than failing the call --
// one dead device should not hide the readings from the others.
int plc_read_all(Project* project, Value* out, int max)
{
    if (!project->db)
    {
        plc_set_error("no project is open");
        return -1;
    }
    if (project->running)
    {
        plc_set_error("the engine is running; read its values from the project instead");
        return -1;
    }
    if (max < project->tag_count)
    {
        plc_set_error("room for %d values, but the project has %d tags", max, project->tag_count);
        return -1;
    }

    for (int i = 0; i < project->tag_count; i++)
    {
        out[i].type = project->tags[i].type;
        out[i].good = 0;
        out[i].i = 0;
        out[i].f = 0.0f;
    }

    for (int i = 0; i < project->plc_count; i++)
    {
        Plc* plc = &project->plcs[i];
        if (connect_plc_now(plc) < 0)
        {
            continue;
        }

        for (int group_index = 0; group_index < project->group_count; group_index++)
        {
            Group* g = &project->groups[group_index];
            if (g->plc_index != i || g->tag_count == 0)
            {
                continue;
            }
            poll_group_now(plc, g, &project->tags[g->first_tag], &out[g->first_tag]);
        }

        disconnect_plc(plc);
    }

    return project->tag_count;
}

// The whole of section 3.3 in one call: connect to every PLC and check every
// tag by reading it. Returns the number of problems found, zero meaning healthy. The
// detail lands on the structs as it goes -- Plc.health and Plc.health_text per
// device, Tag.health per tag -- because "which one is wrong" is the question
// anybody has next.
//
// A device that will not connect counts as one problem, and its tags stay
// HEALTH_UNKNOWN: they were never checked, and calling them bad would inflate
// the count with one unknown per tag.
int plc_health_check(Project* project)
{
    if (!project->db)
    {
        plc_set_error("no project is open");
        return -1;
    }
    if (project->running)
    {
        plc_set_error("the engine is running; stop it before checking health");
        return -1;
    }

    for (int i = 0; i < project->plc_count; i++)
    {
        set_health(&project->plcs[i], HEALTH_UNKNOWN, "not checked");
    }
    for (int i = 0; i < project->tag_count; i++)
    {
        project->tags[i].health = HEALTH_UNKNOWN;
    }

    int problems = 0;

    for (int i = 0; i < project->plc_count; i++)
    {
        Plc* plc = &project->plcs[i];

        if (connect_plc_now(plc) < 0)
        {
            problems++;
            continue;
        }

        for (int group_index = 0; group_index < project->group_count; group_index++)
        {
            Group* g = &project->groups[group_index];
            if (g->plc_index != i || g->tag_count == 0)
            {
                continue;
            }

            // Reading a tag is what answers whether it exists.
            if (poll_group_now(plc, g, &project->tags[g->first_tag], poll_scratch) < 0)
            {
                for (int k = 0; k < g->tag_count; k++)
                {
                    project->tags[g->first_tag + k].health = HEALTH_BAD;
                }
                problems += g->tag_count;
                continue;
            }

            for (int k = 0; k < g->tag_count; k++)
            {
                Tag* t = &project->tags[g->first_tag + k];
                if (poll_scratch[k].good)
                {
                    t->health = HEALTH_GOOD;
                }
                else
                {
                    t->health = HEALTH_BAD;
                    problems++;
                }
            }
        }

        disconnect_plc(plc);
    }

    return problems;
}
