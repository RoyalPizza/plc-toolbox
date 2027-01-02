#include "logger.hpp"

#include "log.hpp"
#include "plc.hpp"

#include <stdio.h>

#include <algorithm>
#include <string>
#include <unordered_set>

constexpr int WRITE_EVERY_MS = 250;
constexpr int ALIVE_EVERY_MS = 1000; // also when there is nothing to write
constexpr size_t LIVE_A_WRITE = 20000;
constexpr int WRITE_RETRY_MS = 1000;
constexpr int MAX_HOLD_MS = 2000; // a PLC that can't keep up is never done with its round
constexpr int BUSY_EVERY_MS = 5000;
constexpr int LOST_TIME_MS = 5000;        // without a look: the computer slept or was held up
constexpr size_t MAX_KEPT_EVENTS = 10000; // alarms and PLC states kept when giving up
constexpr size_t ROWS_A_WRITE = 20000;    // so that a backlog does not hold up the polling
constexpr int BEHIND_PERCENT = 100;
constexpr int CAUGHT_UP_PERCENT = 90;
constexpr int STOP_TRIES = 200;
constexpr int STOP_MS = 4000;       // Windows gives a closing console 5 s
constexpr int MAX_TOLD = 10;        // messages of one kind at a time
constexpr int MAX_ALARMS_TOLD = 20; // in a second

// Old rows are deleted a little after each write. A round every few hours and not all the time: a
// point has then whole pages to give back, which costs the disk far less than row by row.
constexpr int PURGE_EVERY_MS = 6 * 3600 * 1000;
constexpr int PURGE_ROWS = 5000;
constexpr size_t PURGE_POINTS = 500;
constexpr int64_t DAY_MS = 86400000;

// What is moved out of the recent table in one write.
constexpr size_t MOVE_POINTS = 200;
constexpr size_t MOVE_ROWS = 10000;
constexpr int64_t FORGET_ROWS = 20000;

// Everything in a PLC that has parts: "pump1" and "pump1.motor" for pump1.motor.speed. Made when
// first asked for, which is when a name was not found.
struct LoggerParts
{
    bool made = false;
    std::unordered_set<std::string> names;
};

static bool is_older(const LoggerRecent& a, const LoggerRecent& b);
static void look(Logger& logger);
static size_t live_due(const Logger& logger);
static void purge(Logger& logger);
static void mark_gap(Logger& logger, int64_t alive_ms);
static double deadband_for(Logger& logger, int plc, const std::string& folded,
                           std::vector<bool>* used);
static int find_or_add_point(Logger& logger, int plc, const BulkLeaf& leaf);
static void take_layout(Logger& logger, int plc, int64_t now_ms);
static void check_problems(Logger& logger, int plc, int64_t now_ms);
static const char* unmatched_reason(const Logger& logger, int plc, const std::string& folded,
                                    LoggerParts& parts, const char* if_part);
static void take_request(Logger& logger, int plc, int request, int64_t now_ms);
static void take_state(Logger& logger, int plc, int64_t now_ms);
static void set_tag_status(Logger& logger, int plc, int request, LogStatus status,
                           const std::string& error);
static LogStatus status_of(const BulkRequest& request);
static void set_point_status(Logger& logger, int point_index, LogStatus status, int64_t now_ms);
static void set_histories(Logger& logger, int plc_index, int64_t now_ms);
static int request_for(const LoggerPlc& plc, const std::string& folded);
static bool belong_to_tag(Logger& logger, Point& point, const std::string& folded);
static void push_point(Logger& logger, RowKind kind, const Point& point);
static void set_dirty(Logger& logger, int point_index);
static void set_live(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                     int64_t now_ms);
static void take_value(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                       int64_t now_ms);
static void take_alarms(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms);
static void step_alarm(Logger& logger, Alarm& alarm, const BulkValue& value, int64_t now_ms);
static void end_alarm(Logger& logger, const Alarm& alarm, int64_t now_ms, bool seen);
static const char* severity_name(const Logger& logger, int64_t id);
static bool may_tell(Logger& logger);
static void tell_more_alarms(Logger& logger);
static const char* place_alarm(Logger& logger, int alarm_index, LoggerParts& parts);
static void log_value(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                      int64_t now_ms);
static void check_busy(Logger& logger);
static bool write_pending(Logger& logger, int64_t now_ms);
static int64_t choose_moves(Logger& logger, std::vector<StoreMove>& moves, size_t& points);
static void note_recent(Logger& logger, size_t count, int64_t first_id, size_t moved_points);
static std::string event_key(const Row& row);
static void give_up_pending(Logger& logger);

bool logger_start(Logger& logger, const char* path)
{
    std::vector<OpenAlarm> open_alarms;
    int64_t alive_ms = 0;
    Store& store = logger.store;
    if (!store_open(store, path, StoreUse::RUN))
    {
        return false;
    }
    int64_t now_ms = plc_wall_ms();
    if (!store_load_config(store, logger.config) ||
        !store_load_points(store, logger.config, logger.points) ||
        !store_load_open_alarms(store, open_alarms) || !store_last_alive(store, alive_ms) ||
        !store_begin_run(store, now_ms))
    {
        store_close(store);
        return false;
    }

    logger.plcs.resize(logger.config.plcs.size());
    for (size_t i = 0; i < logger.config.deadbands.size(); i++)
    {
        const ConfigDeadband& deadband = logger.config.deadbands[i];
        logger.plcs[deadband.plc].deadbands[decide_fold(deadband.name)] = (int)i;
    }
    for (size_t i = 0; i < logger.config.histories.size(); i++)
    {
        const ConfigHistory& history = logger.config.histories[i];
        std::string folded = decide_fold(history.name);
        if (history.history >= 0)
        {
            logger.plcs[history.plc].by_hand[folded] = (int)i;
        }
        if (history.days >= 0)
        {
            logger.plcs[history.plc].days[folded] = (int)i;
        }
    }
    logger.alarms.swap(logger.config.alarms); // there may be very many: not twice
    for (size_t i = 0; i < logger.alarms.size(); i++)
    {
        logger.alarms_by_id[logger.alarms[i].id] = (int)i;
    }
    for (const OpenAlarm& open : open_alarms)
    {
        auto found = logger.alarms_by_id.find(open.alarm_id);
        if (found != logger.alarms_by_id.end())
        {
            Alarm& alarm = logger.alarms[found->second];
            alarm.on = true;
            alarm.unseen = true;
            alarm.began_ms = open.began_ms;
        }
    }

    for (size_t i = 0; i < logger.config.tags.size(); i++)
    {
        const ConfigTag& tag = logger.config.tags[i];
        const ConfigGroup& group = logger.config.groups[tag.group];
        LoggerPlc& plc = logger.plcs[group.plc];
        if (plc.bulk == nullptr)
        {
            const ConfigPlc& config = logger.config.plcs[group.plc];
            plc.bulk = bulk_create(config.name.c_str(), config.address.c_str());
        }
        bulk_add(plc.bulk, tag.name.c_str(), group.period_ms);
        plc.tag_of_request.push_back((int)i);
        plc.requests_by_name[decide_fold(tag.name)] = (int)plc.tag_of_request.size() - 1;
    }

    logger.last_look_ms = plc_monotonic_ms();
    logger.last_look_wall_ms = now_ms;
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        Point& point = logger.points[i];
        LoggerPlc& plc = logger.plcs[point.plc];
        std::string folded = decide_fold(point.name);
        plc.points_by_name[folded] = (int)i;
        if (belong_to_tag(logger, point, folded))
        {
            push_point(logger, RowKind::POINT_CHANGED, point);
        }
        logger.next_point_id = std::max(logger.next_point_id, point.id + 1);
        if (!point.recent_ids.empty())
        {
            logger.recent.push_back({ (int)i, point.recent_ids.front(), logger.last_look_ms });
        }
    }
    std::sort(logger.recent.begin(), logger.recent.end(), is_older);
    mark_gap(logger, alive_ms);
    return true;
}

void logger_tick(Logger& logger)
{
    look(logger);
    int64_t start_ms = plc_monotonic_ms();

    for (size_t i = 0; i < logger.plcs.size(); i++)
    {
        LoggerPlc& plc = logger.plcs[i];
        if (plc.bulk == nullptr)
        {
            if (!plc.checked)
            {
                check_problems(logger, (int)i, plc_wall_ms());
            }
            continue;
        }

        bulk_tick(plc.bulk);
        look(logger); // before anything is taken for just read
        const std::vector<BulkEvent>& events = bulk_events(plc.bulk);
        int64_t now_ms = events.empty() ? 0 : plc_wall_ms();
        for (const BulkEvent& event : events)
        {
            switch (event.kind)
            {
                case BulkEventKind::STATE:
                    take_state(logger, (int)i, now_ms);
                    break;
                case BulkEventKind::LAYOUT:
                    take_layout(logger, (int)i, now_ms);
                    break;
                case BulkEventKind::UPDATED:
                    take_request(logger, (int)i, event.request, now_ms);
                    break;
            }
        }
    }

    if (start_ms >= logger.next_busy_ms)
    {
        check_busy(logger);
        logger.next_busy_ms = start_ms + BUSY_EVERY_MS;
    }
    bool may_write = !logger.hold_writes || start_ms - logger.next_write_ms > MAX_HOLD_MS;
    if (start_ms >= logger.next_write_ms && may_write)
    {
        bool written = write_pending(logger, plc_wall_ms());
        bool more = written && logger_waiting_rows(logger) + live_due(logger) > 0;
        logger.next_write_ms = plc_monotonic_ms() + (more      ? 0
                                                     : written ? WRITE_EVERY_MS
                                                               : WRITE_RETRY_MS);
        if (written && !more)
        {
            int64_t purge_ms = plc_monotonic_ms();
            purge(logger);
            purge_ms = plc_monotonic_ms() - purge_ms;
            logger.counts.longest_purge_ms =
                std::max(logger.counts.longest_purge_ms, (int)purge_ms);
        }
    }
    look(logger);
    tell_more_alarms(logger);
    logger.counts.longest_pass_ms =
        std::max(logger.counts.longest_pass_ms, (int)(plc_monotonic_ms() - start_ms));
}

void logger_wait(Logger& logger)
{
    std::vector<Bulk*> bulks;
    for (const LoggerPlc& plc : logger.plcs)
    {
        if (plc.bulk != nullptr)
        {
            bulks.push_back(plc.bulk);
        }
    }
    int64_t until_write = logger.next_write_ms - plc_monotonic_ms();
    bulk_wait(bulks.data(), (int)bulks.size(),
              (int)std::clamp(until_write, (int64_t)0, (int64_t)WRITE_EVERY_MS));
}

bool logger_stop(Logger& logger)
{
    logger.told_since_ms = 0;
    tell_more_alarms(logger);
    mark_gap(logger, logger.last_look_wall_ms); // from here on nobody looks
    int64_t give_up_ms = plc_monotonic_ms() + STOP_MS;
    bool written = false;
    logger.next_alive_ms = 0;
    logger.live_now = true;
    for (int i = 0; i < STOP_TRIES && !written && plc_monotonic_ms() < give_up_ms; i++)
    {
        written = write_pending(logger, logger.last_look_wall_ms);
        if (!written)
        {
            bulk_wait(nullptr, 0, WRITE_EVERY_MS);
        }
        written = written && logger_waiting_rows(logger) + live_due(logger) == 0;
    }
    for (LoggerPlc& plc : logger.plcs)
    {
        if (plc.bulk != nullptr)
        {
            bulk_destroy(plc.bulk);
            plc.bulk = nullptr;
        }
    }
    store_close(logger.store);
    return written;
}

int logger_plcs_up(const Logger& logger)
{
    int count = 0;
    for (const LoggerPlc& plc : logger.plcs)
    {
        count += plc.up ? 1 : 0;
    }
    return count;
}

int logger_points_watched(const Logger& logger)
{
    int count = 0;
    for (const Point& point : logger.points)
    {
        count += point.watched ? 1 : 0;
    }
    return count;
}

// Rows only: how things are now is never behind by more than a write or two.
size_t logger_waiting_rows(const Logger& logger)
{
    return logger.pending.size() - logger.pending_at;
}

// Points whose row in tag_values_live is to be written by now.
static size_t live_due(const Logger& logger)
{
    return logger.live_when_told && !logger.live_now ? 0 : logger.dirty.size();
}

static bool is_older(const LoggerRecent& a, const LoggerRecent& b)
{
    return a.first_id < b.first_id;
}

// Notes that the loop runs. If it did not for long, nobody saw what happened meanwhile.
static void look(Logger& logger)
{
    int64_t now_ms = plc_monotonic_ms();
    if (now_ms - logger.last_look_ms > LOST_TIME_MS)
    {
        log_error("nothing was logged for %d s: the computer slept or was held up",
                  (int)((now_ms - logger.last_look_ms) / 1000));
        mark_gap(logger, logger.last_look_wall_ms);
    }
    logger.last_look_ms = now_ms;
    logger.last_look_wall_ms = plc_wall_ms();
}

// Nobody looked after alive_ms, so nothing is known from there on. Alarms that were on may have
// ended since.
static void mark_gap(Logger& logger, int64_t alive_ms)
{
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        const Point& point = logger.points[i];
        BulkValue none;
        none.type = point.type;
        if (point.live_status != LogStatus::NEVER_READ)
        {
            set_live(logger, (int)i, none, LogStatus::LOGGER_OFF, alive_ms + 1);
        }
        // Also of one whose history was turned off since: what was logged must have an end.
        if (point.have_last && point.last_status != LogStatus::LOGGER_OFF)
        {
            log_value(logger, (int)i, none, LogStatus::LOGGER_OFF, alive_ms + 1);
        }
    }
    for (size_t p = 0; p < logger.plcs.size(); p++)
    {
        const LoggerPlc& plc = logger.plcs[p];
        for (size_t i = 0; i < plc.tag_of_request.size(); i++)
        {
            if (logger.config.tags[plc.tag_of_request[i]].status != LogStatus::NEVER_READ)
            {
                set_tag_status(logger, (int)p, (int)i, LogStatus::LOGGER_OFF, "");
            }
        }
    }
    for (Alarm& alarm : logger.alarms)
    {
        alarm.unseen = alarm.on;
        alarm.waiting = false;
    }
    for (Point& point : logger.points)
    {
        point.bits_known = false;
        point.bits_waiting = 0;
    }
}

// The deadband set for the longest part of the name: for "pump1.speed" that, or else "pump1".
// Notes every one that covers it in used.
static double deadband_for(Logger& logger, int plc, const std::string& folded,
                           std::vector<bool>* used)
{
    const std::unordered_map<std::string, int>& deadbands = logger.plcs[plc].deadbands;
    double amount = 0.0;
    std::string part = deadbands.empty() ? std::string() : folded;
    while (!part.empty())
    {
        auto found = deadbands.find(part);
        if (found != deadbands.end())
        {
            amount = amount > 0.0 ? amount : logger.config.deadbands[found->second].amount;
            if (used != nullptr)
            {
                (*used)[found->second] = true;
            }
        }
        size_t cut = part.find_last_of(".[");
        part.resize(cut == std::string::npos ? 0 : cut);
    }
    return amount;
}

static int find_or_add_point(Logger& logger, int plc_index, const BulkLeaf& leaf)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    std::string folded = decide_fold(leaf.name);
    auto found = plc.points_by_name.find(folded);
    if (found != plc.points_by_name.end())
    {
        Point& point = logger.points[found->second];
        if (point.name != leaf.name) // the PLC spells it another way now
        {
            point.name = leaf.name;
            push_point(logger, RowKind::POINT_CHANGED, point);
        }
        return found->second;
    }

    int index = (int)logger.points.size();
    Point point;
    point.id = logger.next_point_id++;
    point.plc = plc_index;
    point.name = leaf.name;
    point.type = leaf.value.type;
    belong_to_tag(logger, point, folded);
    push_point(logger, RowKind::POINT, point);
    logger.points.push_back(point);
    plc.points_by_name[folded] = index;
    set_dirty(logger, index); // it has a row from now on
    return index;
}

static void push_point(Logger& logger, RowKind kind, const Point& point)
{
    logger.list_changes++;
    Row row;
    row.kind = kind;
    row.id = point.id;
    row.plc_id = logger.config.plcs[point.plc].id;
    row.name = point.name;
    row.value.type = point.type;
    row.end_ms = point.tag_id;
    row.flag = point.history;
    logger.pending.push_back(row);
}

static void set_dirty(Logger& logger, int point_index)
{
    Point& point = logger.points[point_index];
    if (!point.dirty)
    {
        point.dirty = true;
        logger.dirty.push_back(point_index);
    }
}

// Which tag asks for it, and what follows from that. True if the file has it otherwise.
static bool belong_to_tag(Logger& logger, Point& point, const std::string& folded)
{
    const LoggerPlc& plc = logger.plcs[point.plc];
    point.request = request_for(plc, folded);
    point.deadband = deadband_for(logger, point.plc, folded, nullptr);

    int days = decide_longest_part(plc.days, folded);
    point.days = days >= 0 ? logger.config.histories[days].days : logger.config.keep_days;

    int64_t tag_id =
        point.request < 0 ? 0 : logger.config.tags[plc.tag_of_request[point.request]].id;
    bool differs = tag_id != point.tag_id;
    point.tag_id = tag_id;
    return differs;
}

// The PLC's tags were looked up, perhaps because its program changed. Everything is found again by
// name; what is no longer there goes bad and keeps its history.
static void take_layout(Logger& logger, int plc_index, int64_t now_ms)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    const std::vector<BulkLeaf>& leaves = bulk_leaves(plc.bulk);
    std::vector<bool> present(logger.points.size() + leaves.size(), false);
    plc.point_of_leaf.assign(leaves.size(), -1);

    int doubled = 0;
    for (size_t i = 0; i < leaves.size(); i++)
    {
        int point_index = find_or_add_point(logger, plc_index, leaves[i]);
        if (present[point_index])
        {
            doubled++;
            continue;
        }
        present[point_index] = true;
        plc.point_of_leaf[i] = point_index;
        logger.points[point_index].watched = true;
        logger.points[point_index].type_now = leaves[i].value.type;
        logger.points[point_index].width_now = leaves[i].bits;
    }

    const std::vector<BulkRequest>& requests = bulk_requests(plc.bulk);
    for (size_t i = 0; i < requests.size(); i++)
    {
        ConfigTag& tag = logger.config.tags[plc.tag_of_request[i]];
        if (!requests[i].type.empty() && requests[i].type != tag.type)
        {
            tag.type = requests[i].type;
            Row row;
            row.kind = RowKind::TAG_TYPE;
            row.id = tag.id;
            row.text = tag.type;
            logger.pending.push_back(row);
        }
        LogStatus status = status_of(requests[i]);
        if (status != LogStatus::GOOD)
        {
            set_tag_status(logger, plc_index, (int)i, status, requests[i].error);
        }
    }
    int gone = 0;
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        Point& point = logger.points[i];
        if (point.plc != plc_index || point.request < 0 || present[i])
        {
            continue;
        }
        LogStatus status = status_of(requests[point.request]);
        status = status == LogStatus::GOOD ? LogStatus::NOT_FOUND : status;
        set_point_status(logger, (int)i, status, now_ms);
        gone += point.watched ? 1 : 0;
        point.watched = false;
    }

    const char* name = logger.config.plcs[plc_index].name.c_str();
    log_info("plc '%s': %d values to watch", name, (int)leaves.size() - doubled);
    if (gone > 0)
    {
        log_error("plc '%s': no longer there: %d", name, gone);
    }
    if (doubled > 0)
    {
        log_error("plc '%s': asked for twice, by name and as part of a UDT or array, and logged "
                  "once: %d",
                  name, doubled);
    }
    for (const BulkRequest& request : bulk_requests(plc.bulk))
    {
        if (!request.note.empty())
        {
            log_info("plc '%s': tag '%s': %s", name, request.name.c_str(), request.note.c_str());
        }
    }
    check_problems(logger, plc_index, now_ms);
}

// Alarms and deadbands that do nothing, because of a wrong name or the wrong kind of value, are
// told of and kept for "status".
static void check_problems(Logger& logger, int plc_index, int64_t now_ms)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    const char* plc_name = logger.config.plcs[plc_index].name.c_str();
    plc.checked = true;
    LoggerParts parts;
    for (Point& point : logger.points)
    {
        if (point.plc == plc_index)
        {
            point.first_alarm = -1;
            point.first_bit_alarm = -1;
            point.bits_known = false;
            point.bits_waiting = 0;
        }
    }
    int told = 0;
    for (size_t i = 0; i < logger.alarms.size(); i++)
    {
        Alarm& alarm = logger.alarms[i];
        if (alarm.plc != plc_index)
        {
            continue;
        }
        const char* problem = place_alarm(logger, (int)i, parts);
        if (*problem != 0 && alarm.on) // nothing could ever end it
        {
            alarm.on = false;
            end_alarm(logger, alarm, now_ms, false);
        }
        if (alarm.problem == problem)
        {
            continue;
        }
        alarm.problem = problem;
        if (*problem != 0 && ++told <= MAX_TOLD)
        {
            log_error("plc '%s': alarm %lld on '%s' does nothing: %s", plc_name,
                      (long long)alarm.id, decide_alarm_name(alarm).c_str(), problem);
        }
        Row row;
        row.kind = RowKind::ALARM_PROBLEM;
        row.id = alarm.id;
        row.text = problem;
        logger.pending.push_back(row);
    }

    set_histories(logger, plc_index, now_ms);

    std::vector<bool> used(logger.config.deadbands.size(), false);
    for (const Point& point : logger.points)
    {
        if (!plc.deadbands.empty() && point.plc == plc_index && point.watched &&
            point.type_now == BulkType::REAL)
        {
            deadband_for(logger, plc_index, decide_fold(point.name), &used);
        }
    }
    for (size_t i = 0; i < logger.config.deadbands.size(); i++)
    {
        ConfigDeadband& deadband = logger.config.deadbands[i];
        if (deadband.plc != plc_index)
        {
            continue;
        }
        const char* problem = used[i]
                                  ? ""
                                  : unmatched_reason(logger, plc_index, decide_fold(deadband.name),
                                                     parts, "there is no REAL in it");
        if (deadband.problem == problem)
        {
            continue;
        }
        deadband.problem = problem;
        if (*problem != 0 && ++told <= MAX_TOLD)
        {
            log_error("plc '%s': the deadband on '%s' does nothing: %s", plc_name,
                      deadband.name.c_str(), problem);
        }
        Row row;
        row.kind = RowKind::DEADBAND_PROBLEM;
        row.plc_id = logger.config.plcs[plc_index].id;
        row.name = deadband.name;
        row.text = problem;
        logger.pending.push_back(row);
    }
    for (ConfigHistory& history : logger.config.histories)
    {
        if (history.plc != plc_index)
        {
            continue;
        }
        const char* problem =
            unmatched_reason(logger, plc_index, decide_fold(history.name), parts, "");
        if (history.problem == problem)
        {
            continue;
        }
        history.problem = problem;
        if (*problem != 0 && ++told <= MAX_TOLD)
        {
            log_error("plc '%s': the history set for '%s' does nothing: %s", plc_name,
                      history.name.c_str(), problem);
        }
        Row row;
        row.kind = RowKind::HISTORY_PROBLEM;
        row.plc_id = logger.config.plcs[plc_index].id;
        row.name = history.name;
        row.text = problem;
        logger.pending.push_back(row);
    }
    if (told > MAX_TOLD)
    {
        log_error("plc '%s': and %d more alarms and deadbands: see status", plc_name,
                  told - MAX_TOLD);
    }
}

// Hangs the alarm on the point it is about. One on a bit goes on the integer, which is read once
// however many of its bits are looked at; or on the bit, where that is a tag by itself. Returns
// why it can't be, or "".
static const char* place_alarm(Logger& logger, int alarm_index, LoggerParts& parts)
{
    Alarm& alarm = logger.alarms[alarm_index];
    const std::unordered_map<std::string, int>& points = logger.plcs[alarm.plc].points_by_name;
    std::string folded = decide_fold(alarm.name);
    auto found = points.find(folded);
    Point* point = found == points.end() || !logger.points[found->second].watched
                       ? nullptr
                       : &logger.points[found->second];
    if (alarm.bit >= 0 && point != nullptr && point->type_now == BulkType::INTEGER)
    {
        if (point->width_now > 0 && alarm.bit >= point->width_now)
        {
            return "the integer does not have that many bits";
        }
        alarm.next_on_point = point->first_bit_alarm;
        point->first_bit_alarm = alarm_index;
        return "";
    }
    if (alarm.bit >= 0)
    {
        auto by_itself = points.find(decide_fold(decide_alarm_name(alarm)));
        bool there = by_itself != points.end() && logger.points[by_itself->second].watched;
        if (!there && point != nullptr)
        {
            return "only an integer has bits";
        }
        point = there ? &logger.points[by_itself->second] : nullptr;
    }

    if (point == nullptr)
    {
        return unmatched_reason(logger, alarm.plc, folded, parts,
                                "it has members or elements: an alarm goes on one of them");
    }
    if (!decide_alarm_fits(alarm.kind, point->type_now))
    {
        return "its value is not of a kind that can do that";
    }
    alarm.next_on_point = point->first_alarm;
    point->first_alarm = alarm_index;
    return "";
}

// A value with an on/off alarm on it needs no history: the alarm's says when. A limit alarm says
// little about the value, so there it stays. What was set by hand goes before both.
static void set_histories(Logger& logger, int plc_index, int64_t now_ms)
{
    const LoggerPlc& plc = logger.plcs[plc_index];
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        Point& point = logger.points[i];
        if (point.plc != plc_index || !point.watched)
        {
            continue;
        }
        bool on_off = point.first_bit_alarm >= 0;
        bool limit = false;
        for (int a = point.first_alarm; a >= 0; a = logger.alarms[a].next_on_point)
        {
            AlarmKind kind = logger.alarms[a].kind;
            bool is_on_off = kind == AlarmKind::ON_TRUE || kind == AlarmKind::ON_FALSE;
            on_off = on_off || is_on_off;
            limit = limit || !is_on_off;
        }
        int by_hand =
            plc.by_hand.empty() ? -1 : decide_longest_part(plc.by_hand, decide_fold(point.name));
        bool history =
            by_hand >= 0 ? logger.config.histories[by_hand].history == 1 : limit || !on_off;
        if (history == point.history)
        {
            continue;
        }
        point.history = history;
        push_point(logger, RowKind::POINT_CHANGED, point);
        if (!history && point.have_last && point.last_status != LogStatus::LOGGER_OFF)
        {
            BulkValue none;
            none.type = point.type;
            log_value(logger, (int)i, none, LogStatus::LOGGER_OFF, now_ms);
        }
    }
}

// if_part is the answer when there is something by that name, or under it.
static const char* unmatched_reason(const Logger& logger, int plc, const std::string& folded,
                                    LoggerParts& parts, const char* if_part)
{
    if (!parts.made)
    {
        parts.made = true;
        for (const Point& point : logger.points)
        {
            std::string part =
                point.plc == plc && point.watched ? decide_fold(point.name) : std::string();
            while (!part.empty() && parts.names.insert(part).second)
            {
                size_t cut = part.find_last_of(".[");
                part.resize(cut == std::string::npos ? 0 : cut);
            }
        }
    }
    return parts.names.count(folded) > 0 ? if_part : "nothing by that name is logged";
}

static void take_request(Logger& logger, int plc_index, int request_index, int64_t now_ms)
{
    const LoggerPlc& plc = logger.plcs[plc_index];
    const BulkRequest& request = bulk_requests(plc.bulk)[request_index];
    const std::vector<BulkLeaf>& leaves = bulk_leaves(plc.bulk);
    LogStatus status = status_of(request);
    // What one member had when it was last asked says nothing while the PLC is away.
    bool away = bulk_status(plc.bulk).state != BulkState::READING;
    if (away)
    {
        status = LogStatus::GOOD;
    }
    LogStatus if_bad = status == LogStatus::GOOD ? LogStatus::OFFLINE : status;
    bool any_good = false;
    for (int i = request.first_leaf; i < request.first_leaf + request.leaf_count; i++)
    {
        any_good = any_good || leaves[i].value.good;
        if (i < (int)plc.point_of_leaf.size() && plc.point_of_leaf[i] >= 0)
        {
            take_value(logger, plc.point_of_leaf[i], leaves[i].value,
                       leaves[i].value.good ? LogStatus::GOOD : if_bad, now_ms);
        }
    }
    bool good = status == LogStatus::GOOD && any_good;
    set_tag_status(logger, plc_index, request_index, good ? LogStatus::GOOD : if_bad,
                   away ? std::string() : request.error);
}

// What the PLC says of it; GOOD when nothing is wrong with it, whether it could be read or not.
static LogStatus status_of(const BulkRequest& request)
{
    switch (request.problem)
    {
        case BulkProblem::NONE:
            return LogStatus::GOOD;
        case BulkProblem::NOT_FOUND:
            return LogStatus::NOT_FOUND;
        case BulkProblem::REFUSED:
            return LogStatus::REFUSED;
        case BulkProblem::UNUSABLE:
            return LogStatus::UNUSABLE;
    }
    return LogStatus::UNUSABLE;
}

// The tag as it is now, kept in the file for whoever shows it. Written when it changes.
static void set_tag_status(Logger& logger, int plc_index, int request, LogStatus status,
                           const std::string& error)
{
    ConfigTag& tag = logger.config.tags[logger.plcs[plc_index].tag_of_request[request]];
    if (tag.status == status && tag.error == error)
    {
        return;
    }
    tag.status = status;
    tag.error = error;
    if (!error.empty() && ++logger.errors_told <= MAX_TOLD)
    {
        log_error("plc '%s': tag '%s' %s: %s", logger.config.plcs[plc_index].name.c_str(),
                  tag.name.c_str(), decide_status_name(status), error.c_str());
    }
    else if (!error.empty())
    {
        logger.more_errors++;
    }
    Row row;
    row.kind = RowKind::TAG_STATUS;
    row.id = tag.id;
    row.status = status;
    row.text = error;
    logger.pending.push_back(row);
}

// For one that is not read: there is no value, and this is why.
static void set_point_status(Logger& logger, int point_index, LogStatus status, int64_t now_ms)
{
    BulkValue none;
    none.type = logger.points[point_index].type;
    take_value(logger, point_index, none, status, now_ms);
}

// The tag a value came with: itself, or the UDT or array it is in. -1 if none asks for it now.
static int request_for(const LoggerPlc& plc, const std::string& folded)
{
    return decide_longest_part(plc.requests_by_name, folded);
}

static void take_state(Logger& logger, int plc_index, int64_t now_ms)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    const BulkStatus& status = bulk_status(plc.bulk);
    bool up = status.state == BulkState::READING;
    bool settling = status.state == BulkState::CONNECTING || status.state == BulkState::LOOKING_UP;
    if (settling && (!plc.state_known || !plc.up || status.error.empty()))
    {
        return; // on its way up, or looking up again after a program change
    }
    if (!up && !plc.state_known && status.error.empty())
    {
        return; // nothing has been tried yet
    }
    std::string error = up ? std::string() : status.error;
    BulkMode mode = up ? status.mode : BulkMode::UNKNOWN;
    if (plc.state_known && plc.up == up && plc.mode == mode && plc.error == error)
    {
        return;
    }

    const char* name = logger.config.plcs[plc_index].name.c_str();
    if (!up)
    {
        log_error("plc '%s' is not reachable: %s", name, error.c_str());
    }
    else
    {
        if (!plc.up)
        {
            log_info("plc '%s' is being read%s", name,
                     status.by_name ? ", by name: it can't be read by number" : "");
        }
        if (mode == BulkMode::PROGRAM || mode == BulkMode::FAULTED)
        {
            log_error("plc '%s' is %s: its values are not being worked on", name,
                      mode == BulkMode::PROGRAM ? "in program mode" : "faulted");
        }
        else if (plc.up && plc.mode != mode && plc.mode != BulkMode::UNKNOWN)
        {
            log_info("plc '%s' is in run mode", name);
        }
    }
    plc.state_known = true;
    plc.up = up;
    plc.mode = mode;
    plc.error = error;
    if (!up)
    {
        // What was good goes with its own read, which tells whether it was missed at all: a short
        // download is not. For the rest it is the PLC from now on.
        for (size_t i = 0; i < logger.points.size(); i++)
        {
            const Point& point = logger.points[i];
            if (point.plc == plc_index && point.request >= 0 &&
                point.live_status != LogStatus::GOOD)
            {
                set_point_status(logger, (int)i, LogStatus::OFFLINE, now_ms);
            }
        }
        for (size_t i = 0; i < plc.tag_of_request.size(); i++)
        {
            if (logger.config.tags[plc.tag_of_request[i]].status != LogStatus::GOOD)
            {
                set_tag_status(logger, plc_index, (int)i, LogStatus::OFFLINE, "");
            }
        }
    }

    Row row;
    row.kind = RowKind::PLC_STATE;
    row.id = logger.config.plcs[plc_index].id;
    row.time_ms = now_ms;
    row.flag = up;
    row.number = (int)mode;
    row.text = error;
    logger.pending.push_back(row);
}

static void take_value(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                       int64_t now_ms)
{
    Point& point = logger.points[point_index];
    logger.counts.reads++;
    set_live(logger, point_index, value, status, now_ms);
    if (point.history && (!point.have_last || decide_changed(point.last, point.last_status, value,
                                                             status, point.deadband)))
    {
        log_value(logger, point_index, value, status, now_ms);
    }
    if (point.first_alarm >= 0 || point.first_bit_alarm >= 0)
    {
        take_alarms(logger, point_index, value, now_ms);
    }
}

// Those on bits are only looked at when their bit changed, when their delay runs, or when nobody
// knew the integer before.
static void take_alarms(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms)
{
    Point& point = logger.points[point_index];
    for (int i = point.first_alarm; i >= 0; i = logger.alarms[i].next_on_point)
    {
        step_alarm(logger, logger.alarms[i], value, now_ms);
    }

    bool good = value.good && value.type == BulkType::INTEGER;
    uint64_t changed = ~0ULL;
    if (good && point.bits_known)
    {
        changed = (uint64_t)(point.bits ^ value.integer);
    }
    bool nothing = changed == 0 && point.bits_waiting == 0;
    if (point.first_bit_alarm < 0 || nothing || (!good && !point.bits_known))
    {
        return;
    }
    point.bits_waiting = 0;
    for (int i = point.first_bit_alarm; i >= 0; i = logger.alarms[i].next_on_point)
    {
        Alarm& alarm = logger.alarms[i];
        if ((changed >> alarm.bit & 1) != 0 || alarm.waiting)
        {
            BulkValue bit;
            bit.type = BulkType::BOOL;
            bit.good = good;
            bit.integer = value.integer >> alarm.bit & 1;
            step_alarm(logger, alarm, bit, now_ms);
        }
        point.bits_waiting += alarm.waiting ? 1 : 0;
    }
    point.bits_known = good;
    point.bits = value.integer;
}

static void step_alarm(Logger& logger, Alarm& alarm, const BulkValue& value, int64_t now_ms)
{
    AlarmChange change = decide_alarm(alarm, value, now_ms, logger.last_look_ms);
    if (change == AlarmChange::NONE)
    {
        return;
    }
    if (change != AlarmChange::BEGAN)
    {
        end_alarm(logger, alarm, now_ms, change == AlarmChange::ENDED);
        return;
    }

    if (may_tell(logger))
    {
        log_info("ALARM %s: %s. %s %s = %s (%s)", severity_name(logger, alarm.severity_id),
                 alarm.title.c_str(), logger.config.plcs[alarm.plc].name.c_str(),
                 decide_alarm_name(alarm).c_str(), decide_value_text(value).c_str(),
                 decide_condition_text(alarm).c_str());
    }
    else
    {
        logger.more_began++;
    }
    Row row;
    row.kind = RowKind::ALARM_BEGAN;
    row.id = alarm.id;
    row.time_ms = alarm.began_ms;
    row.value = value;
    logger.pending.push_back(row);
}

static const char* severity_name(const Logger& logger, int64_t id)
{
    for (const AlarmSeverity& severity : logger.config.severities)
    {
        if (severity.id == id)
        {
            return severity.name.c_str();
        }
    }
    return "?";
}

// Printing is slow, and nobody reads a thousand lines. So only the first few in a second.
static bool may_tell(Logger& logger)
{
    logger.alarms_told++;
    return logger.alarms_told <= MAX_ALARMS_TOLD;
}

static void tell_more_alarms(Logger& logger)
{
    if (logger.last_look_ms - logger.told_since_ms < 1000)
    {
        return;
    }
    if (logger.more_began + logger.more_ended > 0)
    {
        log_info("and %d more alarms began, %d ended: see alarms", logger.more_began,
                 logger.more_ended);
    }
    if (logger.more_errors > 0)
    {
        log_error("and %d more tags have an error: see status", logger.more_errors);
    }
    logger.told_since_ms = logger.last_look_ms;
    logger.errors_told = 0;
    logger.more_errors = 0;
    logger.alarms_told = 0;
    logger.more_began = 0;
    logger.more_ended = 0;
}

static void end_alarm(Logger& logger, const Alarm& alarm, int64_t now_ms, bool seen)
{
    if (may_tell(logger))
    {
        log_info("alarm over: %s. %s %s%s", alarm.title.c_str(),
                 logger.config.plcs[alarm.plc].name.c_str(), decide_alarm_name(alarm).c_str(),
                 seen ? "" : " (ended while nobody was looking)");
    }
    else
    {
        logger.more_ended++;
    }
    Row row;
    row.kind = RowKind::ALARM_ENDED;
    row.id = alarm.id;
    row.time_ms = alarm.began_ms;
    row.end_ms = decide_stamp(alarm.began_ms, now_ms);
    row.flag = seen;
    logger.pending.push_back(row);
}

// What a screen shows: every change, however small. A value stays when it is no longer good.
static void set_live(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                     int64_t now_ms)
{
    Point& point = logger.points[point_index];
    bool good = status == LogStatus::GOOD;
    if (good && value.type != point.type)
    {
        point.type = value.type;
        push_point(logger, RowKind::POINT_CHANGED, point);
    }
    if (good && (!point.live.good ||
                 decide_changed(point.live, LogStatus::GOOD, value, LogStatus::GOOD, 0.0)))
    {
        point.live = value;
        point.changed_ms = now_ms;
        logger.counts.changes++;
        set_dirty(logger, point_index);
    }
    if (status != point.live_status)
    {
        point.live_status = status;
        point.status_changed_ms = now_ms;
        set_dirty(logger, point_index);
    }
}

// A row in its history.
static void log_value(Logger& logger, int point_index, const BulkValue& value, LogStatus status,
                      int64_t now_ms)
{
    Point& point = logger.points[point_index];
    point.last = value;
    point.last_status = status;
    point.last_ms = decide_stamp(point.last_ms, now_ms);
    point.have_last = true;
    logger.counts.logged++;

    Row row;
    row.id = point.id;
    row.point = point_index;
    row.time_ms = point.last_ms;
    row.status = status;
    row.value = value;
    logger.pending.push_back(row);
}

// One step. A file that is locked just then is left for the next time.
static void purge(Logger& logger)
{
    int64_t steady_ms = plc_monotonic_ms();
    if (logger.purge_now_ms == 0)
    {
        if (steady_ms < logger.next_purge_ms)
        {
            return;
        }
        logger.next_purge_ms = steady_ms + PURGE_EVERY_MS;
        logger.purge_now_ms = plc_wall_ms();
        logger.purge_at = 0;
        logger.purged = 0;
    }

    int64_t deleted = 0;
    std::vector<StoreLimit> limits;
    std::vector<size_t> next; // where to go on after each of them
    for (size_t i = logger.purge_at; i < logger.points.size() && limits.size() < PURGE_POINTS; i++)
    {
        const Point& point = logger.points[i];
        if (point.days > 0 && point.have_last)
        {
            limits.push_back({ point.id, logger.purge_now_ms - point.days * DAY_MS });
            next.push_back(i + 1);
        }
    }
    if (!limits.empty())
    {
        size_t done = 0;
        if (store_purge_values(logger.store, limits, PURGE_ROWS, done, deleted))
        {
            logger.purge_at = done > 0 ? next[done - 1] : logger.purge_at;
            logger.purged += deleted;
        }
        return;
    }
    logger.purge_at = logger.points.size();

    const Config& config = logger.config;
    int64_t alarms_ms =
        config.keep_alarm_days > 0 ? logger.purge_now_ms - config.keep_alarm_days * DAY_MS : 0;
    int64_t states_ms = config.keep_days > 0 ? logger.purge_now_ms - config.keep_days * DAY_MS : 0;
    if (!store_purge_events(logger.store, config, alarms_ms, states_ms, PURGE_ROWS, deleted))
    {
        return;
    }
    logger.purged += deleted;
    if (deleted == 0) // nothing left to do
    {
        logger.purge_now_ms = 0;
        if (logger.purged > 0)
        {
            log_info("%lld rows deleted that were older than is kept", (long long)logger.purged);
        }
    }
}

static void check_busy(Logger& logger)
{
    for (size_t i = 0; i < logger.plcs.size(); i++)
    {
        LoggerPlc& plc = logger.plcs[i];
        if (plc.bulk == nullptr || !plc.up)
        {
            continue;
        }
        int busy = bulk_status(plc.bulk).busy_percent;
        const char* name = logger.config.plcs[i].name.c_str();
        if (!plc.behind && busy > BEHIND_PERCENT)
        {
            plc.behind = true;
            log_error("plc '%s' CAN'T KEEP UP: reading its tags takes %d%% of the time its rates "
                      "allow. Values are logged later than asked. Use slower groups or fewer tags",
                      name, busy);
        }
        else if (plc.behind && busy < CAUGHT_UP_PERCENT)
        {
            plc.behind = false;
            log_info("plc '%s' keeps up again (%d%%)", name, busy);
        }
        if (!logger.write_failed)
        {
            store_write_busy(logger.store, logger.config.plcs[i].id, busy); // only for "status"
        }
    }
}

// What can't be written stays pending and is tried again.
static bool write_pending(Logger& logger, int64_t now_ms)
{
    std::vector<StoreMove> moves;
    size_t moved_points = 0;
    int64_t keep_from = choose_moves(logger, moves, moved_points);
    size_t count = std::min(logger_waiting_rows(logger), ROWS_A_WRITE);
    const Row* rows = logger.pending.data() + logger.pending_at;
    int64_t first_id = logger.store.next_recent_id;

    // How things are now, once the rest is written: a point's own row comes before its value, and
    // an alarm goes with the value it is about.
    std::vector<const Point*> live;
    if (count == logger_waiting_rows(logger))
    {
        for (size_t i = 0; i < live_due(logger) && i < LIVE_A_WRITE; i++)
        {
            live.push_back(&logger.points[logger.dirty[i]]);
        }
    }
    bool nothing = count == 0 && live.empty() && keep_from == 0;
    if (nothing && plc_monotonic_ms() < logger.next_alive_ms && !logger.write_failed)
    {
        return true;
    }

    int64_t start_ms = plc_monotonic_ms();
    bool written = store_write(logger.store, rows, count, live, moves, keep_from, now_ms);
    logger.counts.longest_write_ms =
        std::max(logger.counts.longest_write_ms, (int)(plc_monotonic_ms() - start_ms));
    if (written)
    {
        if (logger.write_failed)
        {
            log_info("the file can be written again: %d waiting rows are being saved",
                     (int)logger_waiting_rows(logger));
        }
        logger.write_failed = false;
        logger.next_alive_ms = start_ms + ALIVE_EVERY_MS;
        for (size_t i = 0; i < live.size(); i++)
        {
            logger.points[logger.dirty[i]].dirty = false;
        }
        logger.dirty.erase(logger.dirty.begin(), logger.dirty.begin() + live.size());
        logger.forgotten_to = std::max(logger.forgotten_to, keep_from);
        note_recent(logger, count, first_id, moved_points);
        logger.pending_at += count;
        if (logger.pending_at == logger.pending.size())
        {
            logger.pending.clear();
            logger.pending_at = 0;
        }
        return true;
    }

    if (!logger.write_failed)
    {
        log_error("can't write to the file, keeping the values until it works: %s", store_error());
        logger.write_failed = true;
    }
    if (logger_waiting_rows(logger) > logger.max_pending)
    {
        give_up_pending(logger);
    }
    return false;
}

// The points whose recent rows have waited long enough to be moved, oldest first. Returns the
// number from which on recent rows are still needed, or 0 to forget none now.
static int64_t choose_moves(Logger& logger, std::vector<StoreMove>& moves, size_t& points)
{
    int64_t old_ms = plc_monotonic_ms() - logger.move_after_ms;
    size_t rows = 0;
    points = 0;
    for (size_t i = logger.recent_at; i < logger.recent.size() && points < MOVE_POINTS &&
                                      rows < MOVE_ROWS && logger.recent[i].since_ms <= old_ms;
         i++)
    {
        const Point& point = logger.points[logger.recent[i].point];
        moves.push_back({ point.id, point.recent_ids });
        rows += point.recent_ids.size();
        points++;
    }

    size_t next = logger.recent_at + points;
    int64_t needed =
        next < logger.recent.size() ? logger.recent[next].first_id : logger.store.next_recent_id;
    if (logger.forgotten_to == 0 && logger.recent_at < logger.recent.size())
    {
        logger.forgotten_to = logger.recent[logger.recent_at].first_id;
    }
    int64_t keep_from = std::min(needed, logger.forgotten_to + FORGET_ROWS);
    return keep_from > logger.forgotten_to ? keep_from : 0;
}

// After a write: which recent rows each point has now.
static void note_recent(Logger& logger, size_t count, int64_t first_id, size_t moved_points)
{
    for (size_t i = 0; i < moved_points; i++)
    {
        std::vector<int64_t>& ids =
            logger.points[logger.recent[logger.recent_at + i].point].recent_ids;
        ids.clear();
    }
    logger.recent_at += moved_points;
    if (logger.recent_at > logger.recent.size() / 2)
    {
        logger.recent.erase(logger.recent.begin(), logger.recent.begin() + logger.recent_at);
        logger.recent_at = 0;
    }

    int64_t id = first_id;
    for (size_t i = 0; i < count; i++)
    {
        const Row& row = logger.pending[logger.pending_at + i];
        if (row.kind != RowKind::VALUE)
        {
            continue;
        }
        std::vector<int64_t>& ids = logger.points[row.point].recent_ids;
        if (ids.empty())
        {
            logger.recent.push_back({ row.point, id, logger.last_look_ms });
        }
        ids.push_back(id++);
    }
}

static std::string event_key(const Row& row)
{
    return std::to_string(row.id) + " " + std::to_string(row.time_ms);
}

// Out of room. Values are thrown away, but the file must not claim the old ones still held: each
// point's first lost row becomes a bad one, and the next read is logged afresh. Of the rest, what
// is still true is kept, and the newest of what happened.
static void give_up_pending(Logger& logger)
{
    log_error("the file could not be written for too long: %d rows are lost",
              (int)logger_waiting_rows(logger));
    std::vector<Row> kept; // newest first
    std::vector<int> first_lost(logger.points.size(), -1);
    std::unordered_map<std::string, bool> told; // those of which only the last one counts
    // Beginnings that are lost too need no end; any other end is of an alarm that is in the file.
    std::unordered_set<std::string> began;
    for (size_t i = logger.pending_at; i < logger.pending.size(); i++)
    {
        if (logger.pending[i].kind == RowKind::ALARM_BEGAN)
        {
            began.insert(event_key(logger.pending[i]));
        }
    }
    size_t events = 0;
    for (size_t i = logger.pending.size(); i > logger.pending_at; i--)
    {
        const Row& row = logger.pending[i - 1];
        switch (row.kind)
        {
            case RowKind::VALUE:
                first_lost[row.point] = (int)(i - 1);
                break;
            case RowKind::POINT:
                kept.push_back(row);
                break;
            case RowKind::ALARM_BEGAN:
            case RowKind::ALARM_ENDED:
            case RowKind::PLC_STATE:
            {
                auto found = logger.alarms_by_id.find(row.id);
                bool is_on = row.kind == RowKind::ALARM_BEGAN &&
                             found != logger.alarms_by_id.end() &&
                             logger.alarms[found->second].on &&
                             logger.alarms[found->second].began_ms == row.time_ms;
                bool ends_filed =
                    row.kind == RowKind::ALARM_ENDED && began.count(event_key(row)) == 0;
                if (is_on || ends_filed || ++events <= MAX_KEPT_EVENTS)
                {
                    kept.push_back(row);
                }
                break;
            }
            case RowKind::POINT_CHANGED:
            case RowKind::TAG_STATUS:
            case RowKind::TAG_TYPE:
            case RowKind::ALARM_PROBLEM:
            case RowKind::DEADBAND_PROBLEM:
            case RowKind::HISTORY_PROBLEM:
            {
                std::string key = std::to_string((int)row.kind) + " " + std::to_string(row.id) +
                                  " " + std::to_string(row.plc_id) + " " + row.name;
                if (told.emplace(key, true).second)
                {
                    kept.push_back(row);
                }
                break;
            }
        }
    }
    std::reverse(kept.begin(), kept.end());

    for (size_t i = 0; i < first_lost.size(); i++)
    {
        if (first_lost[i] >= 0)
        {
            Row row = logger.pending[first_lost[i]];
            row.status = LogStatus::LOGGER_OFF; // for the file there was none
            row.value.good = false;
            row.value.type = logger.points[i].type;
            kept.push_back(row);
            logger.points[i].last = row.value;
            logger.points[i].last_status = row.status;
        }
    }
    logger.pending.swap(kept);
    logger.pending_at = 0;
}
