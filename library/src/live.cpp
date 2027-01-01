// Live tags. One connection, one request on it at a time: writes first, then the poll when due.

#include "live.hpp"

#include "protocol.hpp"

#include <stdio.h>
#include <string.h>

static LiveEvent* add_event(Live* live, int type, int tag_index, const char* text)
{
    LiveEvent* event = &live->events[live->event_count++];
    event->type = type;
    event->tag_index = tag_index;
    event->value = Value{};
    snprintf(event->text, sizeof(event->text), "%s", text);
    return event;
}

static void set_value(Live* live, int tag_index, Value value)
{
    Tag* tag = &live->tags[tag_index];
    if (tag->have_last && !plc_value_changed(value, tag->last))
    {
        return;
    }
    tag->last = value;
    tag->have_last = 1;
    add_event(live, LIVE_CHANGED, tag_index, "")->value = value;
}

// The first write in the queue is over.
static void finish_write(Live* live, int type, const char* text)
{
    LiveWrite done = live->write_queue[0];
    live->write_count--;
    memmove(live->write_queue, live->write_queue + 1,
            sizeof(LiveWrite) * (size_t)live->write_count);
    add_event(live, type, done.tag_index, text)->value = done.value;
}

// The connection is no good, for the reason in plc_last_error().
static void drop(Live* live, int64_t now_ms)
{
    add_event(live, LIVE_LOST, -1, plc_last_error());
    bool first_was_sent = live->request == LIVE_WRITING;
    live->request = LIVE_IDLE;
    protocol_drop(&live->plc);
    live->plc.connected = 0;
    live->plc.health = HEALTH_BAD;
    live->plc.retry_at_ms = now_ms + RECONNECT_MS;

    while (live->write_count > 0)
    {
        finish_write(live, LIVE_WRITE_FAILED,
                     first_was_sent ? "not confirmed: the connection was lost before the PLC "
                                      "answered, so it may have been written"
                                    : "not sent: the connection was lost");
        first_was_sent = false;
    }
    for (int i = 0; i < live->tag_count; i++)
    {
        Value bad = {};
        bad.type = live->tags[i].type;
        set_value(live, i, bad);
    }
}

static void tick_connection(Live* live, int64_t now_ms)
{
    Plc* plc = &live->plc;
    if (!plc->connecting && now_ms < plc->retry_at_ms)
    {
        return;
    }

    int result = plc->connecting ? protocol_connect_poll(plc) : protocol_connect_begin(plc);
    plc->connecting = result == 0 ? 1 : 0;
    if (result == 1)
    {
        plc->connected = 1;
        plc->health = HEALTH_GOOD;
        live->polls = 0;
        live->next_poll_ms = now_ms;
        add_event(live, LIVE_CONNECTED, -1, "");
    }
    else if (result < 0)
    {
        plc->retry_at_ms = now_ms + RECONNECT_MS;
        if (plc->health != HEALTH_BAD)
        {
            plc->health = HEALTH_BAD;
            add_event(live, LIVE_CONNECT_FAILED, -1, plc_last_error());
        }
    }
}

// Looks for the answer to the request in flight. False if the connection dropped.
static bool tick_answer(Live* live, int64_t now_ms)
{
    if (live->request == LIVE_WRITING)
    {
        int result = protocol_write_poll(&live->plc, &live->tags[live->write_queue[0].tag_index]);
        if (result == WRITE_BROKEN)
        {
            drop(live, now_ms);
            return false;
        }
        if (result != 0)
        {
            live->request = LIVE_IDLE;
            live->next_poll_ms = now_ms; // show what the write did as soon as possible
            finish_write(live, result == 1 ? LIVE_WRITTEN : LIVE_WRITE_FAILED,
                         result == 1 ? "" : plc_last_error());
        }
    }
    else if (live->request == LIVE_POLLING)
    {
        int result = protocol_poll_read(&live->plc, live->tags, live->tag_count, live->scratch);
        if (result < 0)
        {
            drop(live, now_ms);
            return false;
        }
        if (result == 1)
        {
            live->request = LIVE_IDLE;
            live->polls++;
            live->next_poll_ms += live->period_ms;
            if (live->next_poll_ms < now_ms) // fell behind; do not stampede
            {
                live->next_poll_ms = now_ms + live->period_ms;
            }
            for (int i = 0; i < live->tag_count; i++)
            {
                set_value(live, i, live->scratch[i]);
            }
        }
    }
    return true;
}

static void tick_request(Live* live, int64_t now_ms)
{
    if (live->request != LIVE_IDLE)
    {
        return;
    }

    if (live->write_count > 0)
    {
        LiveWrite* write = &live->write_queue[0];
        int result = protocol_write_begin(&live->plc, &live->tags[write->tag_index], write->value);
        if (result == WRITE_BROKEN)
        {
            live->request = LIVE_WRITING; // part of it may have gone out
            drop(live, now_ms);
        }
        else if (result == WRITE_REFUSED)
        {
            finish_write(live, LIVE_WRITE_FAILED, plc_last_error());
        }
        else
        {
            live->request = LIVE_WRITING;
        }
        return;
    }

    if (live->tag_count > 0 && now_ms >= live->next_poll_ms)
    {
        if (protocol_poll_begin(&live->plc, live->tags, live->tag_count) < 0)
        {
            drop(live, now_ms);
            return;
        }
        live->request = LIVE_POLLING;
        return;
    }

    if (protocol_idle(&live->plc) < 0)
    {
        drop(live, now_ms);
    }
}

void live_init(Live* live, const char* name, int protocol, const char* address, int period_ms)
{
    memset(live, 0, sizeof(*live));
    snprintf(live->plc.name, sizeof(live->plc.name), "%s", name);
    snprintf(live->plc.address, sizeof(live->plc.address), "%s", address);
    live->plc.protocol = protocol;
    live->plc.sock = -1;
    live->period_ms = period_ms < MIN_PERIOD_MS ? MIN_PERIOD_MS : period_ms;
}

int live_add_tag(Live* live, const char* name, int type)
{
    if (live->tag_count >= LIVE_MAX_TAGS)
    {
        plc_set_error("no room for tag '%s': %d is the most", name, LIVE_MAX_TAGS);
        return -1;
    }
    if (strlen(name) >= MAX_NAME)
    {
        plc_set_error("the tag name is longer than %d characters", MAX_NAME - 1);
        return -1;
    }
    Tag* tag = &live->tags[live->tag_count];
    snprintf(tag->name, sizeof(tag->name), "%s", name);
    tag->type = (unsigned char)type;
    tag->last.type = (unsigned char)type;
    return live->tag_count++;
}

void live_tick(Live* live)
{
    live->event_count = 0;
    int64_t now_ms = plc_monotonic_ms();

    if (!live->plc.connected)
    {
        tick_connection(live, now_ms);
        return;
    }
    if (tick_answer(live, now_ms))
    {
        tick_request(live, now_ms);
    }
}

int live_write(Live* live, int tag_index, Value value)
{
    if (tag_index < 0 || tag_index >= live->tag_count)
    {
        plc_set_error("there is no tag at index %d", tag_index);
        return -1;
    }
    const Tag* tag = &live->tags[tag_index];
    if (!live->plc.connected)
    {
        plc_set_error("'%s' not written: plc '%s' is not connected", tag->name, live->plc.name);
        return -1;
    }
    if (value.type != tag->type)
    {
        plc_set_error("tag '%s' is %s, not %s", tag->name, plc_type_name(tag->type),
                      plc_type_name(value.type));
        return -1;
    }
    if (plc_value_fits(tag->name, tag->type, value) < 0)
    {
        return -1;
    }
    if (live->write_count >= LIVE_MAX_WRITES)
    {
        plc_set_error("'%s' not written: %d writes are waiting already", tag->name,
                      LIVE_MAX_WRITES);
        return -1;
    }
    value.good = 1;
    live->write_queue[live->write_count].tag_index = tag_index;
    live->write_queue[live->write_count].value = value;
    live->write_count++;
    return 0;
}

int live_write_bool(Live* live, int tag_index, bool on)
{
    Value value = {};
    value.type = TAG_BOOL;
    value.i = on ? 1 : 0;
    return live_write(live, tag_index, value);
}

int live_writes_pending(const Live* live)
{
    return live->write_count;
}

void live_close(Live* live)
{
    protocol_disconnect(&live->plc);
    live->plc.connected = 0;
    live->plc.connecting = 0;
    live->request = LIVE_IDLE;
    live->write_count = 0;
    live->event_count = 0;
    for (int i = 0; i < live->tag_count; i++)
    {
        live->tags[i].last.good = 0; // nobody is looking any more
    }
}
