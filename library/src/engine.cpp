// The tick loop (section 5.7) and the bounded one-shot operations (section 5.8).
// Both walk the same protocol table; the difference is that the loop holds its
// connections and records what it reads, while the one-shots connect, look, and
// leave no trace.

#include "engine.h"
#include "project.h"
#include "protocol.h"

#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>

// timeBeginPeriod, so the 1 ms idle sleep is really 1 ms and not the default
// ~15 ms. Named here rather than in every build script that links the library.
#pragma comment(lib, "winmm.lib")

// One poll's worth of results. A group is a slice of Project.tags, so the
// largest possible read is every tag in the project. Static because the tick
// loop does not allocate.
static Value g_scratch[MAX_TAGS];

// ---------------------------------------------------------------------------
//  Connections.
// ---------------------------------------------------------------------------

static void set_health(Plc *plc, int health, const char *text)
{
    plc->health = health;
    strncpy(plc->health_text, text, MAX_NAME - 1);
    plc->health_text[MAX_NAME - 1] = 0;
}

// Connect and record why not. Does not touch retry_at_ms -- the one-shot calls
// use this too, and they never retry.
static int connect_plc(Plc *plc)
{
    Protocol *proto = &g_protocols[plc->protocol];
    char text[MAX_NAME];

    plc->connected = 0;

    if (!proto->connect) {
        snprintf(text, sizeof(text), "%s is not implemented in this build", proto->name);
        plc_set_error("plc '%s': %s", plc->name, text);
        set_health(plc, HEALTH_BAD, text);
        return -1;
    }

    if (proto->connect(plc) < 0) {
        snprintf(text, sizeof(text), "%s", plc_last_error());
        set_health(plc, HEALTH_BAD, text);
        return -1;
    }

    plc->connected = 1;
    set_health(plc, HEALTH_GOOD, "connected");
    return 0;
}

static void disconnect_plc(Plc *plc)
{
    Protocol *proto = &g_protocols[plc->protocol];
    if (proto->disconnect)
        proto->disconnect(plc);
    plc->connected = 0;
}

// ---------------------------------------------------------------------------
//  Logging. The transaction opens on the first changed value of a tick and
//  closes at the end of it, so a tick costs one commit however many rows it
//  produced -- and none at all if nothing moved.
// ---------------------------------------------------------------------------

static void record(Project *p, int tag_index, Value v, int64_t wall_ms, int *in_txn)
{
    Tag *t = &p->tags[tag_index];

    if (t->have_last && !plc_value_changed(v, t->last))
        return;

    if (!*in_txn) {
        if (project_begin(p) < 0)
            return;
        *in_txn = 1;
    }

    // Leaving have_last alone on a failed insert means the next tick tries the
    // same value again rather than quietly skipping it forever.
    if (project_insert_value(p, tag_index, wall_ms, v) < 0)
        return;

    t->last      = v;
    t->have_last = 1;
    t->health    = v.good ? HEALTH_GOOD : HEALTH_BAD;
}

// A PLC dropped. Mark it down, give every one of its tags a single good = 0 row
// -- change detection is what keeps that to one row and not one per poll for as
// long as it is out -- and let the reconnect timer take over.
static void drop_plc(Project *p, int plc_index, int64_t now_ms, int64_t wall_ms, int *in_txn)
{
    Plc *plc = &p->plcs[plc_index];

    snprintf(plc->health_text, MAX_NAME, "%s", plc_last_error());
    plc->health      = HEALTH_BAD;
    plc->retry_at_ms = now_ms + RECONNECT_MS;
    disconnect_plc(plc);

    for (int gi = 0; gi < p->group_count; gi++) {
        Group *g = &p->groups[gi];
        if (g->plc_index != plc_index)
            continue;
        g->pending = 0;

        for (int k = 0; k < g->tag_count; k++) {
            int   ti = g->first_tag + k;
            Value bad;
            bad.type = p->tags[ti].type;
            bad.good = 0;
            bad.i    = 0;
            bad.f    = 0.0f;
            record(p, ti, bad, wall_ms, in_txn);
        }
    }
}

// ---------------------------------------------------------------------------
//  Start, tick, stop.
// ---------------------------------------------------------------------------

int engine_start(Project *p, int auto_stop_ms)
{
    if (!p->db) {
        plc_set_error("no project is open");
        return -1;
    }
    if (p->running) {
        plc_set_error("the engine is already running");
        return -1;
    }
    if (p->plc_count == 0) {
        plc_set_error("this project has no plcs to poll");
        return -1;
    }

    timeBeginPeriod(1);

    int64_t now = plc_monotonic_ms();
    int connected = 0;

    // The budget is the loop's own business, so a caller that wants to run for
    // a while writes `while (p->running) engine_tick(p);` and nothing else.
    p->stop_at_ms = auto_stop_ms > 0 ? now + auto_stop_ms : 0;

    for (int i = 0; i < p->plc_count; i++) {
        Plc *plc = &p->plcs[i];
        if (connect_plc(plc) == 0)
            connected++;
        else
            plc->retry_at_ms = now + RECONNECT_MS;
    }

    for (int gi = 0; gi < p->group_count; gi++) {
        Group *g = &p->groups[gi];
        if (g->period_ms < MIN_PERIOD_MS)
            g->period_ms = MIN_PERIOD_MS;
        g->next_due_ms = now;
        g->pending     = 0;
    }

    // Clearing the last-value map is what makes the first poll after a start
    // write a row for every tag whether or not it moved. A chart then has a
    // real point at the moment recording began, and a gap in the history reads
    // as a gap rather than a flat line drawn across it.
    for (int i = 0; i < p->tag_count; i++) {
        p->tags[i].have_last = 0;
        p->tags[i].health    = HEALTH_UNKNOWN;
        memset(&p->tags[i].last, 0, sizeof(p->tags[i].last));
    }

    p->write_count = 0;
    p->running     = 1;
    return connected;
}

void engine_stop(Project *p)
{
    if (!p->running)
        return;

    for (int i = 0; i < p->plc_count; i++)
        disconnect_plc(&p->plcs[i]);

    for (int gi = 0; gi < p->group_count; gi++)
        p->groups[gi].pending = 0;

    p->write_count = 0;
    p->stop_at_ms  = 0;
    p->running     = 0;
    timeEndPeriod(1);
}

void engine_tick(Project *p)
{
    if (!p->running)
        return;

    int64_t now = plc_monotonic_ms();

    // Out of budget. Stopping here rather than after the pass means the run
    // ends on a committed tick, with nothing left pending.
    if (p->stop_at_ms && now >= p->stop_at_ms) {
        engine_stop(p);
        return;
    }

    int64_t wall    = plc_wall_ms();
    int     in_txn  = 0;
    int     did_any = 0;

    // 1. Drain the write queue. Keeping writes here rather than on the caller's
    //    thread leaves the loop as the only thing that ever touches a
    //    connection. A request for a PLC that is down is dropped, not held.
    //
    //    A PLC with a group still in flight is skipped and its writes stay
    //    queued for the next tick: a connection carries one conversation at a
    //    time (section 5.4), and injecting a write here would have its reply
    //    read as the pending poll's. The simulator answers inside poll_begin so
    //    it could never happen there; a real connection is where it bites.
    int kept = 0;
    for (int i = 0; i < p->write_count; i++) {
        WriteRequest *w    = &p->write_queue[i];
        Tag          *t    = &p->tags[w->tag_index];
        int           pi   = p->groups[t->group_index].plc_index;
        Plc          *plc  = &p->plcs[pi];
        Protocol     *prot = &g_protocols[plc->protocol];

        if (!plc->connected || !prot->write) {
            plc_set_error("write to '%s' dropped: plc '%s' is not connected",
                          t->name, plc->name);
            continue;
        }

        int busy = 0;
        for (int gi = 0; gi < p->group_count && !busy; gi++)
            if (p->groups[gi].plc_index == pi && p->groups[gi].pending)
                busy = 1;
        if (busy) {
            p->write_queue[kept++] = *w;
            continue;
        }

        if (prot->write(plc, t, w->value) < 0)
            continue;                       // the protocol left the reason behind
        did_any = 1;
    }
    p->write_count = kept;

    // 2. Reconnect anything that is down and due. Other PLCs keep polling
    //    throughout; a healthy socket is never disposed before stop.
    for (int i = 0; i < p->plc_count; i++) {
        Plc *plc = &p->plcs[i];
        if (plc->connected || now < plc->retry_at_ms)
            continue;
        if (connect_plc(plc) < 0)
            plc->retry_at_ms = now + RECONNECT_MS;
    }

    // 3. Fire one request per PLC. A connection carries one conversation at a
    //    time -- there is nothing in a request or its answer that says which
    //    group it belonged to -- so a PLC with a group already in flight waits.
    //    Of the groups that are due, the one that has been waiting longest goes
    //    first, so a fast group cannot starve a slow one when ticks run long.
    for (int i = 0; i < p->plc_count; i++) {
        Plc      *plc  = &p->plcs[i];
        Protocol *prot = &g_protocols[plc->protocol];

        if (!plc->connected)
            continue;
        if (!prot->poll_begin || !prot->poll_read)
            continue;

        int pick = -1;
        int busy = 0;
        for (int gi = 0; gi < p->group_count; gi++) {
            Group *g = &p->groups[gi];
            if (g->plc_index != i || g->tag_count == 0)
                continue;
            if (g->pending) {
                pick = -1;                  // busy; nothing else on this PLC goes
                busy = 1;
                break;
            }
            if (now < g->next_due_ms)
                continue;
            if (pick < 0 || g->next_due_ms < p->groups[pick].next_due_ms)
                pick = gi;
        }
        if (pick < 0) {
            // Nothing due and nothing in flight. A protocol that has to keep an
            // idle connection alive gets its chance here (section 12.10); every
            // other one leaves the entry null and nothing happens.
            if (!busy && prot->idle && prot->idle(plc) < 0)
                drop_plc(p, i, now, wall, &in_txn);
            continue;
        }

        Group *g = &p->groups[pick];
        if (prot->poll_begin(plc, &p->tags[g->first_tag], g->tag_count) < 0) {
            drop_plc(p, i, now, wall, &in_txn);
            continue;
        }
        g->pending = 1;
        did_any    = 1;
    }

    // 4. Collect whatever has come back. A group that is not ready stays
    //    pending and is asked again next tick.
    for (int gi = 0; gi < p->group_count; gi++) {
        Group    *g    = &p->groups[gi];
        Plc      *plc  = &p->plcs[g->plc_index];
        Protocol *prot = &g_protocols[plc->protocol];

        if (!g->pending)
            continue;
        if (!plc->connected) {
            g->pending = 0;
            continue;
        }

        int ready = prot->poll_read(plc, &p->tags[g->first_tag], g->tag_count, g_scratch);
        if (ready < 0) {
            drop_plc(p, g->plc_index, now, wall, &in_txn);
            continue;
        }
        if (ready == 0)
            continue;

        for (int k = 0; k < g->tag_count; k++)
            record(p, g->first_tag + k, g_scratch[k], wall, &in_txn);

        g->pending      = 0;
        g->next_due_ms += g->period_ms;
        if (g->next_due_ms < now)               // fell behind; do not stampede
            g->next_due_ms = now + g->period_ms;
        did_any = 1;
    }

    // 5. One commit for the whole tick.
    if (in_txn)
        project_commit(p);

    if (!did_any)
        Sleep(1);
}

int engine_write_tag(Project *p, int tag_index, Value v)
{
    if (!p->running) {
        plc_set_error("the engine is not running, so nothing would send the write");
        return -1;
    }
    if (tag_index < 0 || tag_index >= p->tag_count) {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    if (v.type != p->tags[tag_index].type) {
        plc_set_error("tag '%s' is %s, not %s", p->tags[tag_index].name,
                      plc_type_name(p->tags[tag_index].type), plc_type_name(v.type));
        return -1;
    }
    if (p->write_count >= MAX_WRITE_QUEUE) {
        plc_set_error("the write queue is full (%d pending)", MAX_WRITE_QUEUE);
        return -1;
    }

    v.good = 1;
    p->write_queue[p->write_count].tag_index = tag_index;
    p->write_queue[p->write_count].value     = v;
    p->write_count++;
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
static int poll_group_now(Plc *plc, Group *g, Tag *tags, Value *out)
{
    Protocol *prot = &g_protocols[plc->protocol];

    if (!prot->poll_begin || !prot->poll_read) {
        plc_set_error("%s cannot read tags in this build", prot->name);
        return -1;
    }
    if (prot->poll_begin(plc, tags, g->tag_count) < 0)
        return -1;

    int64_t deadline = plc_monotonic_ms() + POLL_TIMEOUT_MS;
    for (;;) {
        int ready = prot->poll_read(plc, tags, g->tag_count, out);
        if (ready < 0)
            return -1;
        if (ready > 0)
            return 0;
        if (plc_monotonic_ms() >= deadline) {
            plc_set_error("plc '%s' did not answer group '%s' within %d ms",
                          plc->name, g->name, POLL_TIMEOUT_MS);
            return -1;
        }
        Sleep(1);
    }
}

// Asks a PLC what tags it has. Adds nothing to the project -- the caller copies
// the names it wants into project_add_tag -- so a browse never changes the
// configuration behind anybody's back. Returns how many names it filled.
int plc_browse(Project *p, int plc_index, char names[][MAX_NAME],
               unsigned char *types, int max)
{
    if (!p->db) {
        plc_set_error("no project is open");
        return -1;
    }
    if (p->running) {
        plc_set_error("the engine is running; stop it before browsing");
        return -1;
    }
    if (plc_index < 0 || plc_index >= p->plc_count) {
        plc_set_error("there is no plc at index %d", plc_index);
        return -1;
    }

    Plc      *plc  = &p->plcs[plc_index];
    Protocol *prot = &g_protocols[plc->protocol];

    if (!prot->browse) {
        plc_set_error("browse is not supported by %s", prot->name);
        return -1;
    }
    if (connect_plc(plc) < 0)
        return -1;

    int count = prot->browse(plc, names, types, max);
    disconnect_plc(plc);
    return count;
}

// Fills out[i] for p->tags[i] and returns how many it filled. Tags on a PLC
// that would not answer come back with good = 0 rather than failing the call --
// one dead device should not hide the readings from the others.
int plc_read_all(Project *p, Value *out, int max)
{
    if (!p->db) {
        plc_set_error("no project is open");
        return -1;
    }
    if (p->running) {
        plc_set_error("the engine is running; read its values from the project instead");
        return -1;
    }
    if (max < p->tag_count) {
        plc_set_error("room for %d values, but the project has %d tags", max, p->tag_count);
        return -1;
    }

    for (int i = 0; i < p->tag_count; i++) {
        out[i].type = p->tags[i].type;
        out[i].good = 0;
        out[i].i    = 0;
        out[i].f    = 0.0f;
    }

    for (int i = 0; i < p->plc_count; i++) {
        Plc *plc = &p->plcs[i];
        if (connect_plc(plc) < 0)
            continue;

        for (int gi = 0; gi < p->group_count; gi++) {
            Group *g = &p->groups[gi];
            if (g->plc_index != i || g->tag_count == 0)
                continue;
            poll_group_now(plc, g, &p->tags[g->first_tag], &out[g->first_tag]);
        }

        disconnect_plc(plc);
    }

    return p->tag_count;
}

// The whole of section 3.3 in one call: connect to every PLC and check every
// tag, by tag_check where the protocol offers one and by reading it where it
// does not. Returns the number of problems found, zero meaning healthy. The
// detail lands on the structs as it goes -- Plc.health and Plc.health_text per
// device, Tag.health per tag -- because "which one is wrong" is the question
// anybody has next.
//
// A device that will not connect counts as one problem, and its tags stay
// HEALTH_UNKNOWN: they were never checked, and calling them bad would inflate
// the count with one unknown per tag.
int plc_health_check(Project *p)
{
    if (!p->db) {
        plc_set_error("no project is open");
        return -1;
    }
    if (p->running) {
        plc_set_error("the engine is running; stop it before checking health");
        return -1;
    }

    for (int i = 0; i < p->plc_count; i++)
        set_health(&p->plcs[i], HEALTH_UNKNOWN, "not checked");
    for (int i = 0; i < p->tag_count; i++)
        p->tags[i].health = HEALTH_UNKNOWN;

    int problems = 0;

    for (int i = 0; i < p->plc_count; i++) {
        Plc      *plc  = &p->plcs[i];
        Protocol *prot = &g_protocols[plc->protocol];

        if (connect_plc(plc) < 0) {
            problems++;
            continue;
        }

        for (int gi = 0; gi < p->group_count; gi++) {
            Group *g = &p->groups[gi];
            if (g->plc_index != i || g->tag_count == 0)
                continue;

            if (prot->tag_check) {
                for (int k = 0; k < g->tag_count; k++) {
                    Tag *t = &p->tags[g->first_tag + k];
                    if (prot->tag_check(plc, t) < 0) {
                        t->health = HEALTH_BAD;
                        problems++;
                    } else {
                        t->health = HEALTH_GOOD;
                    }
                }
                continue;
            }

            // No direct check, so read the group. Reading answers the same
            // question -- does this tag exist -- the slow way.
            if (poll_group_now(plc, g, &p->tags[g->first_tag], g_scratch) < 0) {
                for (int k = 0; k < g->tag_count; k++)
                    p->tags[g->first_tag + k].health = HEALTH_BAD;
                problems += g->tag_count;
                continue;
            }

            for (int k = 0; k < g->tag_count; k++) {
                Tag *t = &p->tags[g->first_tag + k];
                if (g_scratch[k].good) {
                    t->health = HEALTH_GOOD;
                } else {
                    t->health = HEALTH_BAD;
                    problems++;
                }
            }
        }

        disconnect_plc(plc);
    }

    return problems;
}
