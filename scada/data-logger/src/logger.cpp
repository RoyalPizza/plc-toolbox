#include "logger.hpp"

#include "log.hpp"
#include "plc.hpp"

#include <stdio.h>

#include <algorithm>
#include <string>

constexpr int WRITE_EVERY_MS = 250;
constexpr int WRITE_RETRY_MS = 1000;
constexpr int BUSY_EVERY_MS = 5000;
constexpr int LOST_TIME_MS = 5000;        // without a look: the computer slept or was held up
constexpr size_t MAX_KEPT_EVENTS = 10000; // alarms and PLC states kept when giving up
constexpr size_t ROWS_A_WRITE = 20000;    // so that a backlog does not hold up the polling
constexpr int BEHIND_PERCENT = 100;
constexpr int CAUGHT_UP_PERCENT = 90;
constexpr int STOP_TRIES = 200;
constexpr int STOP_MS = 4000; // Windows gives a closing console 5 s
constexpr int MAX_TOLD = 10;  // messages of one kind at a time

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

static bool is_older(const LoggerRecent& a, const LoggerRecent& b);
static void look(Logger& logger);
static void purge(Logger& logger);
static void mark_gap(Logger& logger, int64_t alive_ms);
static double deadband_for(Logger& logger, int plc, const std::string& folded,
                           std::vector<bool>* used);
static int find_or_add_point(Logger& logger, int plc, const BulkLeaf& leaf);
static void take_layout(Logger& logger, int plc, int64_t now_ms);
static void check_problems(Logger& logger, int plc, int64_t now_ms);
static const char* unmatched_reason(const Logger& logger, int plc, const std::string& folded,
                                    const char* if_part);
static void take_request(Logger& logger, int plc, int request, int64_t now_ms);
static void take_state(Logger& logger, int plc, int64_t now_ms);
static void take_errors(Logger& logger, int plc);
static void take_value(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms);
static void end_alarm(Logger& logger, const Alarm& alarm, int64_t now_ms, bool seen);
static void log_value(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms);
static void check_busy(Logger& logger);
static bool write_pending(Logger& logger, int64_t now_ms);
static int64_t choose_moves(Logger& logger, std::vector<StoreMove>& moves, size_t& points);
static void note_recent(Logger& logger, size_t count, int64_t first_id, size_t moved_points);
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
    logger.alarms = logger.config.alarms;
    for (size_t i = 0; i < logger.alarms.size(); i++)
    {
        Alarm& alarm = logger.alarms[i];
        std::unordered_map<std::string, int>& first = logger.plcs[alarm.plc].first_alarms;
        auto other = first.find(decide_fold(alarm.name));
        alarm.next_on_point = other == first.end() ? -1 : other->second;
        first[decide_fold(alarm.name)] = (int)i;
        for (const OpenAlarm& open : open_alarms)
        {
            if (open.alarm_id == alarm.id)
            {
                alarm.on = true;
                alarm.unseen = true;
                alarm.began_ms = open.began_ms;
            }
        }
    }

    logger.last_look_ms = plc_monotonic_ms();
    logger.last_look_wall_ms = now_ms;
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        Point& point = logger.points[i];
        LoggerPlc& plc = logger.plcs[point.plc];
        std::string folded = decide_fold(point.name);
        plc.points_by_name[folded] = (int)i;
        auto alarm = plc.first_alarms.find(folded);
        point.first_alarm = alarm == plc.first_alarms.end() ? -1 : alarm->second;
        point.deadband = deadband_for(logger, point.plc, folded, nullptr);
        logger.next_point_id = std::max(logger.next_point_id, point.id + 1);
        if (!point.recent_ids.empty())
        {
            logger.recent.push_back({ (int)i, point.recent_ids.front(), logger.last_look_ms });
        }
    }
    std::sort(logger.recent.begin(), logger.recent.end(), is_older);
    mark_gap(logger, alive_ms);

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
        plc.request_errors.push_back(tag.error);
    }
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
    if (start_ms >= logger.next_write_ms)
    {
        bool written = write_pending(logger, plc_wall_ms());
        bool more = written && logger_waiting_rows(logger) > 0;
        logger.next_write_ms = plc_monotonic_ms() + (more      ? 0
                                                     : written ? WRITE_EVERY_MS
                                                               : WRITE_RETRY_MS);
        if (written && !more && logger.config.keep_days > 0)
        {
            int64_t purge_ms = plc_monotonic_ms();
            purge(logger);
            purge_ms = plc_monotonic_ms() - purge_ms;
            logger.counts.longest_purge_ms =
                std::max(logger.counts.longest_purge_ms, (int)purge_ms);
        }
    }
    look(logger);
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
    int64_t give_up_ms = plc_monotonic_ms() + STOP_MS;
    bool written = false;
    for (int i = 0; i < STOP_TRIES && !written && plc_monotonic_ms() < give_up_ms; i++)
    {
        written = write_pending(logger, logger.last_look_wall_ms);
        if (!written)
        {
            bulk_wait(nullptr, 0, WRITE_EVERY_MS);
        }
        written = written && logger_waiting_rows(logger) == 0;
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

size_t logger_waiting_rows(const Logger& logger)
{
    return logger.pending.size() - logger.pending_at;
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

// Nobody looked after alive_ms, so every value that was good is no longer known from there on.
// Alarms that were on may have ended since.
static void mark_gap(Logger& logger, int64_t alive_ms)
{
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        const Point& point = logger.points[i];
        if (point.have_last && point.last.good)
        {
            BulkValue bad;
            bad.type = point.last.type;
            log_value(logger, (int)i, bad, alive_ms + 1);
        }
    }
    for (Alarm& alarm : logger.alarms)
    {
        alarm.unseen = alarm.on;
        alarm.waiting = false;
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
    Row row;
    row.plc_id = logger.config.plcs[plc_index].id;
    row.name = leaf.name;
    auto found = plc.points_by_name.find(folded);
    if (found != plc.points_by_name.end())
    {
        Point& point = logger.points[found->second];
        if (point.name != leaf.name) // the PLC spells it another way now
        {
            point.name = leaf.name;
            row.kind = RowKind::POINT_CHANGED;
            row.id = point.id;
            row.value.type = point.last.type;
            logger.pending.push_back(row);
        }
        return found->second;
    }

    int index = (int)logger.points.size();
    Point point;
    point.id = logger.next_point_id++;
    point.plc = plc_index;
    point.name = leaf.name;
    point.last.type = leaf.value.type;
    point.deadband = deadband_for(logger, plc_index, folded, nullptr);
    auto alarm = plc.first_alarms.find(folded);
    point.first_alarm = alarm == plc.first_alarms.end() ? -1 : alarm->second;
    logger.points.push_back(point);
    plc.points_by_name[folded] = index;

    row.kind = RowKind::POINT;
    row.id = point.id;
    row.value.type = leaf.value.type;
    logger.pending.push_back(row);
    return index;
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
    }

    int gone = 0;
    for (size_t i = 0; i < logger.points.size(); i++)
    {
        Point& point = logger.points[i];
        if (point.plc == plc_index && point.watched && !present[i])
        {
            BulkValue bad;
            bad.type = point.last.type;
            take_value(logger, (int)i, bad, now_ms);
            point.watched = false;
            gone++;
        }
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
    take_errors(logger, plc_index);
    check_problems(logger, plc_index, now_ms);
}

// Alarms and deadbands that do nothing, because of a wrong name or the wrong kind of value, are
// told of and kept for "status".
static void check_problems(Logger& logger, int plc_index, int64_t now_ms)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    const char* plc_name = logger.config.plcs[plc_index].name.c_str();
    plc.checked = true;
    int told = 0;
    for (Alarm& alarm : logger.alarms)
    {
        if (alarm.plc != plc_index)
        {
            continue;
        }
        std::string folded = decide_fold(alarm.name);
        auto found = plc.points_by_name.find(folded);
        const Point* point =
            found == plc.points_by_name.end() ? nullptr : &logger.points[found->second];
        const char* problem = "";
        if (point == nullptr || !point->watched)
        {
            problem = unmatched_reason(logger, plc_index, folded,
                                       "it has members or elements: an alarm goes on one of them");
            if (alarm.on) // what it was about is gone, so it would stay on for ever
            {
                alarm.on = false;
                end_alarm(logger, alarm, now_ms, false);
            }
        }
        else if (!decide_alarm_fits(alarm.kind, point->type_now))
        {
            problem = "its value is not of a kind that can do that";
        }
        if (alarm.problem == problem)
        {
            continue;
        }
        alarm.problem = problem;
        if (*problem != 0 && ++told <= MAX_TOLD)
        {
            log_error("plc '%s': alarm %lld on '%s' does nothing: %s", plc_name,
                      (long long)alarm.id, alarm.name.c_str(), problem);
        }
        Row row;
        row.kind = RowKind::ALARM_PROBLEM;
        row.id = alarm.id;
        row.text = problem;
        logger.pending.push_back(row);
    }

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
                                                     "there is no REAL in it");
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
    if (told > MAX_TOLD)
    {
        log_error("plc '%s': and %d more alarms and deadbands: see status", plc_name,
                  told - MAX_TOLD);
    }
}

// if_part is the answer when there is something by that name, or under it.
static const char* unmatched_reason(const Logger& logger, int plc, const std::string& folded,
                                    const char* if_part)
{
    for (const Point& point : logger.points)
    {
        if (point.plc == plc && point.watched && decide_is_under(decide_fold(point.name), folded))
        {
            return if_part;
        }
    }
    return "nothing by that name is logged";
}

static void take_request(Logger& logger, int plc_index, int request_index, int64_t now_ms)
{
    const LoggerPlc& plc = logger.plcs[plc_index];
    const BulkRequest& request = bulk_requests(plc.bulk)[request_index];
    const std::vector<BulkLeaf>& leaves = bulk_leaves(plc.bulk);
    for (int i = request.first_leaf; i < request.first_leaf + request.leaf_count; i++)
    {
        if (i < (int)plc.point_of_leaf.size() && plc.point_of_leaf[i] >= 0)
        {
            take_value(logger, plc.point_of_leaf[i], leaves[i].value, now_ms);
        }
    }
    if (request.error != plc.request_errors[request_index])
    {
        take_errors(logger, plc_index);
    }
}

// Why tags can't be read, kept with the tag for "status".
static void take_errors(Logger& logger, int plc_index)
{
    LoggerPlc& plc = logger.plcs[plc_index];
    const std::vector<BulkRequest>& requests = bulk_requests(plc.bulk);
    int told = 0;
    for (size_t i = 0; i < requests.size(); i++)
    {
        if (requests[i].error == plc.request_errors[i])
        {
            continue;
        }
        plc.request_errors[i] = requests[i].error;
        if (!requests[i].error.empty() && ++told <= MAX_TOLD)
        {
            log_error("plc '%s': tag '%s': %s", logger.config.plcs[plc_index].name.c_str(),
                      requests[i].name.c_str(), requests[i].error.c_str());
        }
        Row row;
        row.kind = RowKind::TAG_ERROR;
        row.id = logger.config.tags[plc.tag_of_request[i]].id;
        row.text = requests[i].error;
        logger.pending.push_back(row);
    }
    if (told > MAX_TOLD)
    {
        log_error("plc '%s': and %d more tags: see status",
                  logger.config.plcs[plc_index].name.c_str(), told - MAX_TOLD);
    }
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

    Row row;
    row.kind = RowKind::PLC_STATE;
    row.id = logger.config.plcs[plc_index].id;
    row.time_ms = now_ms;
    row.flag = up;
    row.number = (int)mode;
    row.text = error;
    logger.pending.push_back(row);
}

static void take_value(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms)
{
    Point& point = logger.points[point_index];
    logger.counts.reads++;
    if (!point.have_last || decide_changed(point.last, value, point.deadband))
    {
        log_value(logger, point_index, value, now_ms);
    }

    for (int i = point.first_alarm; i >= 0; i = logger.alarms[i].next_on_point)
    {
        Alarm& alarm = logger.alarms[i];
        AlarmChange change = decide_alarm(alarm, value, now_ms, logger.last_look_ms);
        if (change == AlarmChange::BEGAN)
        {
            log_info("ALARM %s: %s %s = %s (%s) %s", decide_severity_name(alarm.severity),
                     logger.config.plcs[point.plc].name.c_str(), point.name.c_str(),
                     decide_value_text(value).c_str(), decide_condition_text(alarm).c_str(),
                     alarm.message.c_str());
            Row row;
            row.kind = RowKind::ALARM_BEGAN;
            row.id = alarm.id;
            row.time_ms = alarm.began_ms;
            row.value = value;
            logger.pending.push_back(row);
        }
        else if (change != AlarmChange::NONE)
        {
            end_alarm(logger, alarm, now_ms, change == AlarmChange::ENDED);
        }
    }
}

static void end_alarm(Logger& logger, const Alarm& alarm, int64_t now_ms, bool seen)
{
    log_info("alarm over: %s %s (%s) %s%s", logger.config.plcs[alarm.plc].name.c_str(),
             alarm.name.c_str(), decide_condition_text(alarm).c_str(), alarm.message.c_str(),
             seen ? "" : " (ended while nobody was looking)");
    Row row;
    row.kind = RowKind::ALARM_ENDED;
    row.id = alarm.id;
    row.time_ms = alarm.began_ms;
    row.end_ms = decide_stamp(alarm.began_ms, now_ms);
    row.flag = seen;
    logger.pending.push_back(row);
}

static void log_value(Logger& logger, int point_index, const BulkValue& value, int64_t now_ms)
{
    Point& point = logger.points[point_index];
    if (value.type != point.last.type)
    {
        Row changed;
        changed.kind = RowKind::POINT_CHANGED;
        changed.id = point.id;
        changed.name = point.name;
        changed.value.type = value.type;
        logger.pending.push_back(changed);
    }
    point.last = value;
    point.last_ms = decide_stamp(point.last_ms, now_ms);
    point.have_last = true;
    logger.counts.changes++;

    Row row;
    row.id = point.id;
    row.point = point_index;
    row.time_ms = point.last_ms;
    row.value = value;
    logger.pending.push_back(row);
}

// One step. A file that is locked just then is left for the next time.
static void purge(Logger& logger)
{
    int64_t steady_ms = plc_monotonic_ms();
    if (logger.purge_before_ms == 0)
    {
        if (steady_ms < logger.next_purge_ms)
        {
            return;
        }
        logger.next_purge_ms = steady_ms + PURGE_EVERY_MS;
        logger.purge_before_ms = plc_wall_ms() - logger.config.keep_days * DAY_MS;
        logger.purge_at = 0;
        logger.purged = 0;
    }

    int64_t deleted = 0;
    if (logger.purge_at < logger.points.size())
    {
        std::vector<int64_t> ids;
        size_t end = std::min(logger.purge_at + PURGE_POINTS, logger.points.size());
        for (size_t i = logger.purge_at; i < end; i++)
        {
            ids.push_back(logger.points[i].id);
        }
        size_t done = 0;
        if (store_purge_values(logger.store, ids, logger.purge_before_ms, PURGE_ROWS, done,
                               deleted))
        {
            logger.purge_at += done;
            logger.purged += deleted;
        }
        return;
    }
    if (!store_purge_events(logger.store, logger.config, logger.purge_before_ms, PURGE_ROWS,
                            deleted))
    {
        return;
    }
    logger.purged += deleted;
    if (deleted == 0) // nothing left to do
    {
        logger.purge_before_ms = 0;
        if (logger.purged > 0)
        {
            log_info("%lld rows older than %d days deleted", (long long)logger.purged,
                     logger.config.keep_days);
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

    int64_t start_ms = plc_monotonic_ms();
    bool written = store_write(logger.store, rows, count, moves, keep_from, now_ms);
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

// Out of room. Values are thrown away, but the file must not claim the old ones still held: each
// point's first lost row becomes a bad one, and the next read is logged afresh. Of the rest, what
// is still true is kept, and the newest of what happened.
static void give_up_pending(Logger& logger)
{
    log_error("the file could not be written for too long: %d rows are lost",
              (int)logger_waiting_rows(logger));
    std::vector<Row> kept; // newest first
    std::vector<int> first_lost(logger.points.size(), -1);
    std::unordered_map<std::string, bool> told; // messages of which only the last one counts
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
                bool is_on = false;
                for (const Alarm& alarm : logger.alarms)
                {
                    is_on = is_on || (row.kind == RowKind::ALARM_BEGAN && alarm.on &&
                                      alarm.id == row.id && alarm.began_ms == row.time_ms);
                }
                if (is_on || ++events <= MAX_KEPT_EVENTS)
                {
                    kept.push_back(row);
                }
                break;
            }
            case RowKind::POINT_CHANGED:
            case RowKind::TAG_ERROR:
            case RowKind::ALARM_PROBLEM:
            case RowKind::DEADBAND_PROBLEM:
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
            row.value.good = false;
            row.value.type = logger.points[i].last.type;
            kept.push_back(row);
            logger.points[i].last = row.value;
        }
    }
    logger.pending.swap(kept);
    logger.pending_at = 0;
}
