#include "serve.hpp"

#include "log.hpp"
#include "plc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>

constexpr int BEAT_MS = 1000;
constexpr int LATE_MS = 500;          // after which the beat does not wait for a slow PLC
constexpr int LONGEST_SLEEP_MS = 250;
constexpr int SETTLE_BEATS = 10;
constexpr int OPEN_AGAIN_MS = 5000;

static int64_t clock_us();
static bool round_is_done(const Logger& logger);
static void open_again(Serve& serve, int64_t now_ms);
static void set_list(Serve& serve, const Logger& logger);
static void send_round(Serve& serve, const Logger& logger);

bool serve_start(Serve& serve, Logger& logger, std::string& error)
{
    if (!store_load_serve(logger.store, serve.settings))
    {
        error = store_error();
        return false;
    }
    bool has_port = serve.settings.port > 0;
    if (serve.settings.live_seconds < 0) // without screens the file is the only place to look
    {
        serve.settings.live_seconds = has_port ? SAVE_WITH_SCREENS : 0;
    }
    serve.used = has_port || serve.settings.live_seconds > 0;
    logger.live_when_told = serve.settings.live_seconds > 0;
    serve.next_live_ms = plc_monotonic_ms() + serve.settings.live_seconds * 1000LL;
    if (!has_port)
    {
        return true;
    }
    serve.feed = feed_create();
    serve.open =
        feed_listen(serve.feed, serve.settings.address.c_str(), serve.settings.port, error);
    serve.next_open_ms = plc_monotonic_ms() + OPEN_AGAIN_MS;
    return serve.open;
}

static void open_again(Serve& serve, int64_t now_ms)
{
    if (serve.feed == nullptr || serve.open || now_ms < serve.next_open_ms)
    {
        return;
    }
    std::string error;
    serve.next_open_ms = now_ms + OPEN_AGAIN_MS;
    serve.open =
        feed_listen(serve.feed, serve.settings.address.c_str(), serve.settings.port, error);
    if (serve.open)
    {
        log_info("screens can connect now to %s, port %d", serve.settings.address.c_str(),
                 serve.settings.port);
    }
}

void serve_before(Serve& serve, Logger& logger)
{
    serve.pass_from_us = clock_us();
    logger.hold_writes = serve.used && !round_is_done(logger);
}

// A second has passed and everything that was due in it is read: that is the moment.
void serve_after(Serve& serve, Logger& logger)
{
    if (!serve.used)
    {
        return;
    }
    int64_t now_ms = serve.pass_from_us / 1000; // as it was before the PLCs were looked after, who
                                                // begin their round by the same clock
    int64_t beat = now_ms / BEAT_MS;
    bool late = now_ms - serve.beat * BEAT_MS > BEAT_MS + LATE_MS;
    if (beat > serve.beat && (round_is_done(logger) || late))
    {
        serve.beat = beat;
        if (serve.feed != nullptr)
        {
            send_round(serve, logger);
        }
        serve.list_changes = logger.list_changes;
        logger.hold_writes = false;
        logger.next_write_ms = 0; // after the screens, in the next pass
        if (logger.live_when_told && !serve.saving && now_ms >= serve.next_live_ms - LATE_MS)
        {
            serve.next_live_ms = now_ms + serve.settings.live_seconds * 1000LL;
            serve.saving = true;
            logger.live_now = true;
        }
    }
    else if (serve.saving && logger.next_write_ms > 0 && logger.dirty.empty() &&
             logger_waiting_rows(logger) == 0)
    {
        logger.live_now = false;
        serve.saving = false;
        serve.rounds++;
        store_mark_round(logger.store, plc_wall_ms(),
                         logger.store.run_id * 1000000 + logger.list_changes);
    }
    open_again(serve, now_ms);
    serve.more = serve.feed != nullptr && feed_tick(serve.feed);
    if (serve.list_changes != logger.list_changes || serve.settled_beat == 0)
    {
        serve.settled_beat = beat + SETTLE_BEATS;
    }
    if (beat >= serve.settled_beat)
    {
        serve.longest_pass_us =
            std::max(serve.longest_pass_us, (int)(clock_us() - serve.pass_from_us));
    }
}

void serve_wait(Serve& serve, Logger& logger)
{
    if (!serve.used)
    {
        logger_wait(logger);
        return;
    }

    bool reading = !round_is_done(logger);
    int64_t now_ms = plc_monotonic_ms();
    int64_t until = LONGEST_SLEEP_MS;
    serve.watches.clear();
    for (const LoggerPlc& plc : logger.plcs)
    {
        if (plc.bulk != nullptr)
        {
            bulk_watch(plc.bulk, serve.watches);
            until = std::min(until, (int64_t)bulk_until_due(plc.bulk));
        }
    }
    if (serve.feed != nullptr)
    {
        feed_watch(serve.feed, serve.watches);
    }
    if (!reading) // otherwise writing waits for the round, and that for the PLCs
    {
        until = std::min(until, logger.next_write_ms - now_ms);
    }
    until = serve.more ? 0 : std::max(until, (int64_t)0);
    net_watch(serve.watches.data(), (int)serve.watches.size(), (int)until);
}

void serve_stop(Serve& serve, Logger& logger)
{
    logger.hold_writes = false;
    if (serve.feed != nullptr)
    {
        const FeedStatus& status = feed_status(serve.feed);
        log_output("longest_us %d skipped %lld dropped %lld bytes %lld updates %lld sent %lld "
                   "update_bytes %d list_bytes %d list_us %d",
                   serve.longest_pass_us, (long long)status.skipped, (long long)status.dropped,
                   (long long)status.bytes, (long long)status.updates, (long long)status.sent,
                   status.update_bytes, status.list_bytes, serve.longest_pack_us);
        feed_destroy(serve.feed);
        serve.feed = nullptr;
    }
    else if (serve.used)
    {
        log_output("longest_us %d skipped 0 dropped 0 bytes 0 updates %lld sent 0 update_bytes 0 "
                   "list_bytes 0 list_us 0",
                   serve.longest_pass_us, (long long)serve.rounds);
    }
}

// The same clock as plc_monotonic_ms, finer.
static int64_t clock_us()
{
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return now.QuadPart / frequency.QuadPart * 1000000 +
           now.QuadPart % frequency.QuadPart * 1000000 / frequency.QuadPart;
}

static bool round_is_done(const Logger& logger)
{
    for (const LoggerPlc& plc : logger.plcs)
    {
        if (plc.bulk != nullptr && !bulk_is_idle(plc.bulk))
        {
            return false;
        }
    }
    return true;
}

static void set_list(Serve& serve, const Logger& logger)
{
    FeedList list;
    serve.list_changes = logger.list_changes;
    serve.points.clear();
    for (const ConfigPlc& plc : logger.config.plcs)
    {
        list.plcs.push_back(plc.name);
    }
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        const Point& point = logger.points[i];
        if (point.tag_id != 0)
        {
            serve.points.push_back((int)i);
            list.tags.push_back({ point.plc, (FeedType)point.type, point.name });
        }
    }
    std::unordered_map<int64_t, int> severities;
    for (const AlarmSeverity& severity : logger.config.severities)
    {
        severities[severity.id] = (int)list.severities.size();
        list.severities.push_back(
            { severity.name, (uint32_t)strtoul(severity.color.c_str() + 1, nullptr, 16) });
    }
    for (const Alarm& alarm : logger.alarms)
    {
        auto severity = severities.find(alarm.severity_id);
        list.alarms.push_back({ alarm.plc, severity != severities.end() ? severity->second : 0,
                                decide_alarm_name(alarm), alarm.title, alarm.description });
    }
    serve.values.assign(serve.points.size(), FeedValue());
    serve.plcs.assign(logger.config.plcs.size(), FeedPlcState());
    feed_set_list(serve.feed, list);
}

static void send_round(Serve& serve, const Logger& logger)
{
    int64_t from_us = clock_us();
    if (serve.list_changes != logger.list_changes)
    {
        set_list(serve, logger);
    }
    for (size_t i = 0; i < serve.points.size(); i++)
    {
        const Point& point = logger.points[serve.points[i]];
        FeedValue& value = serve.values[i];
        value.status = (uint8_t)point.live_status; // as in status_codes: 1 is good
        value.integer = point.live.integer;
        value.real = point.live.real;
        value.text = point.live.text.data();
        value.text_size = (uint32_t)point.live.text.size();
    }
    for (size_t i = 0; i < serve.plcs.size(); i++)
    {
        const LoggerPlc& plc = logger.plcs[i];
        serve.plcs[i].state = plc.up ? (uint8_t)BulkState::READING : (uint8_t)BulkState::DOWN;
        serve.plcs[i].mode = (uint8_t)plc.mode;
        serve.plcs[i].error = plc.error;
    }
    serve.active.clear();
    for (size_t i = 0; i < logger.alarms.size(); i++)
    {
        if (logger.alarms[i].on)
        {
            serve.active.push_back({ (uint32_t)i, logger.alarms[i].began_ms });
        }
    }

    FeedRound round;
    round.time_ms = plc_wall_ms();
    round.plcs = serve.plcs.data();
    round.plc_count = serve.plcs.size();
    round.values = serve.values.data();
    round.value_count = serve.values.size();
    round.active = serve.active.data();
    round.active_count = serve.active.size();
    feed_update(serve.feed, round);
    serve.longest_pack_us = std::max(serve.longest_pack_us, (int)(clock_us() - from_us));
}
