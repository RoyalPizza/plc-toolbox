// Writing one tag and putting it back. Only after --write, and only a tag made for it: see
// packet_may_be_written.

#include "checks.hpp"

#include "live.hpp"
#include "log.hpp"
#include "net.hpp"
#include "packet.hpp"
#include "plc.hpp"
#include "report.hpp"

#include <math.h>
#include <string.h>

#include <memory>

constexpr int READ_MS = 10000;
constexpr int WRITE_MS = 5000;
constexpr int RESTORE_MS = 60000;
constexpr int HOLD_MS = 500; // long enough to see whether the PLC's program writes it as well

enum class Sent
{
    DONE,
    REFUSED, // and not written
    UNKNOWN, // the connection went, so nobody knows
};

static bool tick_until_polled(Live* live, int polls, int ms, bool even_when_stopping);
static Sent send_value(Live* live, Value value, std::string& why, bool even_when_stopping);
static Value other_value(Value old);
static bool same_value(Value a, Value b);
static std::string text_of(Value value);

void write_run(Check& check, const std::string& tag)
{
    std::string step = "write " + tag;
    const ReaderTag* found = reader_find(check.reader, tag);
    int type = found == nullptr                 ? -1
               : (found->type & 0xF0FF) == 0xC1 ? TAG_BOOL
               : found->type == 0xC3            ? TAG_INT
               : found->type == 0xC4            ? TAG_DINT
               : found->type == 0xCA            ? TAG_REAL
                                                : -1;
    if (stopping || type < 0)
    {
        report_row(stopping || found == nullptr ? Result::SKIPPED : Result::NOT_SUPPORTED,
                   step.c_str(), "%s",
                   stopping           ? "stopped"
                   : found == nullptr ? "the PLC has no such tag"
                                      : "only a BOOL, INT, DINT or REAL can be written");
        return;
    }

    std::unique_ptr<Live> live = std::make_unique<Live>();
    live_init(live.get(), "PLC", PROTO_ABCIP, check.options.address.c_str(), 100);
    live_add_tag(live.get(), found->name.c_str(), type);
    const Value& now = live->tags[0].last;
    if (!tick_until_polled(live.get(), 1, READ_MS, false) || !now.good)
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, step.c_str(),
                   "%s, so nothing was written", stopping ? "stopped" : "it can't be read");
        live_close(live.get());
        return;
    }

    Value old = now;
    Value other = other_value(old);
    report_note("it is %s; writing %s, then %s again", text_of(old).c_str(),
                text_of(other).c_str(), text_of(old).c_str());
    log_output("%s is %s. Writing %s, and then %s again.", tag.c_str(), text_of(old).c_str(),
               text_of(other).c_str(), text_of(old).c_str());
    report_save(); // what it was is in the file before anything is sent
    if (!packet_allow_write(found->name.c_str()))
    {
        report_row(Result::FAIL, step.c_str(), "this name may not be written");
        live_close(live.get());
        return;
    }

    std::string why;
    Sent sent = send_value(live.get(), other, why, false);
    bool seen = false;
    std::string read_back;
    if (sent == Sent::DONE)
    {
        int64_t end_ms = plc_monotonic_ms() + HOLD_MS;
        while (plc_monotonic_ms() < end_ms && !stopping)
        {
            live_tick(live.get());
            check_pass(check, 2);
        }
        BulkValue by_name;
        std::string error;
        bool read = !stopping && tick_until_polled(live.get(), 2, READ_MS, false) &&
                    check_reconnect(check, 5000) &&
                    reader_value(check.reader, found->name, false, by_name, error);
        double number = by_name.type == BulkType::REAL ? by_name.real : (double)by_name.integer;
        double wanted = type == TAG_REAL ? other.f : (double)other.i;
        seen = read && same_value(now, other) && number == wanted;
        read_back = read ? reader_value_text(by_name) : "nothing";
    }

    // Whatever happened, it goes back: also after Ctrl+C, and after a connection that was lost.
    bool restored = false;
    std::string last;
    int64_t end_ms = plc_monotonic_ms() + RESTORE_MS;
    while (!restored && plc_monotonic_ms() < end_ms)
    {
        if (!tick_until_polled(live.get(), 2, READ_MS, true))
        {
            last = "it can't be read";
            continue;
        }
        restored = now.good && same_value(now, old);
        if (!restored)
        {
            send_value(live.get(), old, last, true);
        }
    }
    packet_forbid_writes();
    live_close(live.get());

    if (!restored)
    {
        report_say("PUT IT BACK BY HAND: %s was %s.", tag.c_str(), text_of(old).c_str());
        report_row(Result::FAIL, step.c_str(), "NOT PUT BACK, it was %s: %s", text_of(old).c_str(),
                   last.c_str());
    }
    else if (sent == Sent::DONE && seen)
    {
        report_row(Result::PASS, step.c_str(), "%s was written, read back, and %s put back",
                   text_of(other).c_str(), text_of(old).c_str());
    }
    else if (stopping)
    {
        report_row(Result::SKIPPED, step.c_str(), "stopped; it is %s again", text_of(old).c_str());
    }
    else
    {
        report_row(Result::FAIL, step.c_str(), "%s; it is %s again",
                   sent == Sent::DONE ? ("written, but it read back as " + read_back).c_str()
                                      : why.c_str(),
                   text_of(old).c_str());
    }
}

static bool tick_until_polled(Live* live, int polls, int ms, bool even_when_stopping)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    int from = live->polls;
    while (plc_monotonic_ms() < end_ms && (even_when_stopping || !stopping))
    {
        live_tick(live);
        from = live->polls < from ? live->polls : from; // it connected again
        if (live->polls >= from + polls && live->request == LIVE_IDLE)
        {
            return true;
        }
        net_sleep(2);
    }
    return false;
}

static Sent send_value(Live* live, Value value, std::string& why, bool even_when_stopping)
{
    if ((stopping && !even_when_stopping) || live_write(live, 0, value) < 0)
    {
        why = stopping ? "stopped" : plc_last_error();
        return Sent::REFUSED;
    }
    // From here on it may have gone out, so it is waited for, Ctrl+C or not.
    int64_t end_ms = plc_monotonic_ms() + WRITE_MS;
    while (plc_monotonic_ms() < end_ms)
    {
        live_tick(live);
        for (int i = 0; i < live->event_count; i++)
        {
            const LiveEvent& event = live->events[i];
            if (event.type == LIVE_WRITTEN)
            {
                return Sent::DONE;
            }
            if (event.type == LIVE_WRITE_FAILED)
            {
                why = event.text;
                return live->plc.connected ? Sent::REFUSED : Sent::UNKNOWN;
            }
        }
        net_sleep(2);
    }
    why = "no answer";
    return Sent::UNKNOWN;
}

static Value other_value(Value old)
{
    Value other = old;
    switch (old.type)
    {
        case TAG_BOOL:
            other.i = old.i ? 0 : 1;
            break;
        case TAG_INT:
            other.i = old.i == INT16_MAX ? old.i - 1 : old.i + 1;
            break;
        case TAG_DINT:
            other.i = old.i == INT32_MAX ? old.i - 1 : old.i + 1;
            break;
        case TAG_REAL:
            other.f = old.f == 1.5f ? 2.5f : 1.5f;
            break;
    }
    return other;
}

static bool same_value(Value a, Value b)
{
    return a.type == TAG_REAL ? memcmp(&a.f, &b.f, sizeof(a.f)) == 0 : a.i == b.i;
}

static std::string text_of(Value value)
{
    char text[64];
    plc_value_text(value, text, (int)sizeof(text));
    return text;
}
