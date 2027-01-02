// relay.exe: reads a data logger's file and sends everything in it to screens, once a second.
//
//     relay <file> [--port <p>] [--address <ip>]
//
// The second of two designs, docs/scada-service-design.md S5: a program of its own between the
// logger and the screens. It only reads the file, and the logger does not know of it. The logger
// must save how things are now every second: datalogger save-live <file> 1
//
// It runs until Ctrl+C, or until its input is closed, and then says on one line what it cost.

#include "decide.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "store.hpp"

#include "sqlite3.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <math.h>
#include <stdlib.h>
#include <string>
#include <unordered_map>
#include <vector>

constexpr int LOOK_MS = 5;    // between looks whether the file changed
constexpr int DEAD_MS = 3500; // without a sign of life from the logger, which gives one a second
constexpr int SEND_AGAIN_MS = 1000; // with nothing new, so that screens know that we are here
constexpr int CHECK_ALIVE_MS = 250;
constexpr int RETRY_MS = 1000;
constexpr int SETTLE_MS = 10000; // after which the longest pass is noted

struct Relay
{
    Store store;
    Feed* feed = nullptr;
    sqlite3_stmt* version = nullptr;
    sqlite3_stmt* live = nullptr;
    sqlite3_stmt* alive = nullptr;
    sqlite3_stmt* on = nullptr;

    bool has_list = false;
    int64_t list = 0; // the logger's number of it
    int64_t list_ms = 0;
    int64_t round = 0; // the last one read
    int seen_version = -1;
    std::vector<int64_t> point_ids;
    std::vector<FeedType> types;
    std::vector<FeedValue> values;
    std::vector<std::string> texts;
    std::vector<int64_t> plc_ids;
    std::vector<FeedPlcState> plcs;
    std::unordered_map<int64_t, uint32_t> alarms; // by id: the number in the list
    std::vector<FeedActive> active;
    bool dead = false; // the logger does not run
    int64_t sent_ms = 0;
    int longest_read_us = 0;
};

static volatile long stopping = 0;

static BOOL WINAPI on_console_event(DWORD event);
static bool input_closed();
static int64_t clock_us();
static bool prepare_all(Relay& relay);
static bool file_changed(Relay& relay);
static bool load_list(Relay& relay);
static bool read_round(Relay& relay);
static void check_alive(Relay& relay);
static void send_round(Relay& relay);

int main(int argc, char** argv)
{
    int port = FEED_PORT;
    std::string address = "127.0.0.1";
    for (int i = 2; i + 1 < argc; i += 2)
    {
        std::string name = argv[i];
        port = name == "--port" ? atoi(argv[i + 1]) : port;
        address = name == "--address" ? argv[i + 1] : address;
    }
    if (argc < 2 || argc % 2 != 0 || port < 1 || port > 65535)
    {
        log_output("relay <file> [--port <p>] [--address <ip>]");
        return 1;
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    timeBeginPeriod(1);

    static Relay relay;
    if (!store_open(relay.store, argv[1], StoreUse::READ) || !prepare_all(relay))
    {
        log_error("%s", store_error());
        return 1;
    }
    relay.feed = feed_create();
    std::string error;
    if (!feed_listen(relay.feed, address.c_str(), port, error))
    {
        log_error("%s", error.c_str());
        return 1;
    }
    log_info("screens can connect to %s, port %d", address.c_str(), port);

    std::vector<NetWatch> watches;
    int64_t alive_ms = 0;
    int64_t input_ms = 0;
    int longest_us = 0;
    while (!stopping)
    {
        int64_t pass_us = clock_us();
        int64_t now_ms = plc_monotonic_ms();
        if (file_changed(relay))
        {
            read_round(relay);
        }
        if (now_ms >= alive_ms)
        {
            alive_ms = now_ms + CHECK_ALIVE_MS;
            check_alive(relay);
        }
        if (relay.has_list && now_ms - relay.sent_ms > SEND_AGAIN_MS + SEND_AGAIN_MS / 2)
        {
            send_round(relay);
        }
        if (now_ms >= input_ms)
        {
            input_ms = now_ms + RETRY_MS;
            if (input_closed())
            {
                break;
            }
        }
        bool more = feed_tick(relay.feed);
        if (relay.has_list && plc_monotonic_ms() - relay.list_ms > SETTLE_MS)
        {
            longest_us = std::max(longest_us, (int)(clock_us() - pass_us));
        }

        watches.clear();
        feed_watch(relay.feed, watches);
        net_watch(watches.data(), (int)watches.size(), more ? 0 : LOOK_MS);
    }

    const FeedStatus& status = feed_status(relay.feed);
    log_output("longest_us %d skipped %lld dropped %lld bytes %lld updates %lld sent %lld "
               "update_bytes %d list_bytes %d list_us %d",
               longest_us, (long long)status.skipped, (long long)status.dropped,
               (long long)status.bytes, (long long)status.updates, (long long)status.sent,
               status.update_bytes, status.list_bytes, relay.longest_read_us);
    feed_destroy(relay.feed);
    for (sqlite3_stmt* statement : { relay.version, relay.live, relay.alive, relay.on })
    {
        sqlite3_finalize(statement);
    }
    store_close(relay.store);
    timeEndPeriod(1);
    return 0;
}

static BOOL WINAPI on_console_event(DWORD)
{
    InterlockedExchange(&stopping, 1);
    return TRUE;
}

static bool input_closed()
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    return GetFileType(input) == FILE_TYPE_PIPE &&
           !PeekNamedPipe(input, nullptr, 0, nullptr, nullptr, nullptr);
}

static int64_t clock_us()
{
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return now.QuadPart / frequency.QuadPart * 1000000 +
           now.QuadPart % frequency.QuadPart * 1000000 / frequency.QuadPart;
}

static bool prepare_all(Relay& relay)
{
    sqlite3* db = relay.store.db;
    sqlite3_exec(db, "PRAGMA query_only = ON", nullptr, nullptr, nullptr);
    sqlite3_exec(db, "PRAGMA mmap_size = 1073741824", nullptr, nullptr, nullptr);
    sqlite3_busy_timeout(db, 0);
    return sqlite3_prepare_v2(db, "PRAGMA data_version", -1, &relay.version, nullptr) ==
               SQLITE_OK &&
           sqlite3_prepare_v2(db,
                              "SELECT p.id, v.status, v.value FROM points p "
                              "LEFT JOIN tag_values_live v ON v.point_id = p.id "
                              "WHERE p.tag_id IS NOT NULL ORDER BY p.id",
                              -1, &relay.live, nullptr) == SQLITE_OK &&
           sqlite3_prepare_v2(db, "SELECT alive FROM runs ORDER BY id DESC LIMIT 1", -1,
                              &relay.alive, nullptr) == SQLITE_OK &&
           sqlite3_prepare_v2(db, "SELECT alarm_id, began FROM alarms_active", -1, &relay.on,
                              nullptr) == SQLITE_OK;
}

// Somebody else wrote to it. Costs next to nothing to ask.
static bool file_changed(Relay& relay)
{
    int version = relay.seen_version;
    if (sqlite3_step(relay.version) == SQLITE_ROW)
    {
        version = sqlite3_column_int(relay.version, 0);
    }
    sqlite3_reset(relay.version);
    bool changed = version != relay.seen_version;
    relay.seen_version = version;
    return changed;
}

static bool load_list(Relay& relay)
{
    Config config;
    std::vector<Point> points;
    if (!store_load_config(relay.store, config))
    {
        return false;
    }
    FeedList list;
    relay.point_ids.clear();
    relay.types.clear();
    relay.plc_ids.clear();
    relay.alarms.clear();
    std::unordered_map<int64_t, int> plc_index;
    for (const ConfigPlc& plc : config.plcs)
    {
        plc_index[plc.id] = (int)list.plcs.size();
        relay.plc_ids.push_back(plc.id);
        list.plcs.push_back(plc.name);
    }

    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(relay.store.db,
                       "SELECT id, plc_id, type, name FROM points WHERE tag_id IS NOT NULL "
                       "ORDER BY id",
                       -1, &statement, nullptr);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        FeedTag tag;
        tag.plc = plc_index[sqlite3_column_int64(statement, 1)];
        tag.type = (FeedType)sqlite3_column_int(statement, 2);
        tag.name = (const char*)sqlite3_column_text(statement, 3);
        relay.point_ids.push_back(sqlite3_column_int64(statement, 0));
        relay.types.push_back(tag.type);
        list.tags.push_back(tag);
    }
    bool ok = sqlite3_finalize(statement) == SQLITE_OK;

    std::unordered_map<int64_t, int> severities;
    for (const AlarmSeverity& severity : config.severities)
    {
        severities[severity.id] = (int)list.severities.size();
        list.severities.push_back(
            { severity.name, (uint32_t)strtoul(severity.color.c_str() + 1, nullptr, 16) });
    }
    for (const Alarm& alarm : config.alarms)
    {
        relay.alarms[alarm.id] = (uint32_t)list.alarms.size();
        list.alarms.push_back({ alarm.plc, severities[alarm.severity_id], decide_alarm_name(alarm),
                                alarm.title, alarm.description });
    }
    relay.values.assign(relay.point_ids.size(), FeedValue());
    relay.texts.assign(relay.point_ids.size(), std::string());
    relay.plcs.assign(relay.plc_ids.size(), FeedPlcState());
    if (ok)
    {
        feed_set_list(relay.feed, list);
        relay.has_list = true;
        relay.list_ms = plc_monotonic_ms();
    }
    return ok;
}

// Reads what the logger says is whole, all in one view of the file, and sends it.
static bool read_round(Relay& relay)
{
    int64_t from_us = clock_us();
    sqlite3* db = relay.store.db;
    if (sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        return false;
    }
    int64_t round = 0;
    int64_t list = 0;
    bool ok = store_read_round(relay.store, round, list);
    if (!ok || round == 0 || round == relay.round)
    {
        sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
        return ok;
    }
    if (!relay.has_list || list != relay.list)
    {
        relay.has_list = false; // until it is all there
        ok = load_list(relay);
        relay.list = ok ? list : relay.list;
    }

    size_t at = 0;
    while (ok && sqlite3_step(relay.live) == SQLITE_ROW)
    {
        if (at >= relay.point_ids.size() ||
            sqlite3_column_int64(relay.live, 0) != relay.point_ids[at])
        {
            relay.has_list = false; // others than we know: next time with a new list
            ok = false;
            break;
        }
        FeedValue& value = relay.values[at];
        value.status = (uint8_t)sqlite3_column_int(relay.live, 1);
        switch (relay.types[at])
        {
            case FeedType::BOOL:
            case FeedType::INTEGER:
                value.integer = sqlite3_column_int64(relay.live, 2);
                break;
            case FeedType::REAL:
                value.real = sqlite3_column_type(relay.live, 2) == SQLITE_NULL
                                 ? NAN // that is how the logger writes it
                                 : sqlite3_column_double(relay.live, 2);
                break;
            case FeedType::TEXT:
            {
                const char* text = (const char*)sqlite3_column_text(relay.live, 2);
                relay.texts[at] = text != nullptr ? text : "";
                value.text = relay.texts[at].data();
                value.text_size = (uint32_t)relay.texts[at].size();
                break;
            }
        }
        at++;
    }
    sqlite3_reset(relay.live);
    ok = ok && at == relay.point_ids.size();

    relay.active.clear();
    while (ok && sqlite3_step(relay.on) == SQLITE_ROW)
    {
        auto alarm = relay.alarms.find(sqlite3_column_int64(relay.on, 0));
        if (alarm != relay.alarms.end())
        {
            relay.active.push_back({ alarm->second, sqlite3_column_int64(relay.on, 1) });
        }
    }
    sqlite3_reset(relay.on);
    for (size_t i = 0; ok && i < relay.plc_ids.size(); i++)
    {
        PlcNow now;
        ok = store_plc_now(relay.store, relay.plc_ids[i], now);
        relay.plcs[i].state = now.up ? (uint8_t)BulkState::READING : (uint8_t)BulkState::DOWN;
        relay.plcs[i].mode = (uint8_t)now.mode;
        relay.plcs[i].error = now.error;
    }
    sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    if (ok)
    {
        relay.round = round;
        relay.dead = false;
        send_round(relay);
    }
    relay.longest_read_us = std::max(relay.longest_read_us, (int)(clock_us() - from_us));
    return ok;
}

// A logger that was killed can't say so, and one that runs may not save how things are now often
// enough. Everything keeps its last value, and none of it is live.
static void check_alive(Relay& relay)
{
    int64_t alive_ms = 0;
    if (sqlite3_step(relay.alive) == SQLITE_ROW)
    {
        alive_ms = sqlite3_column_int64(relay.alive, 0);
    }
    sqlite3_reset(relay.alive);
    bool runs = plc_wall_ms() - alive_ms < DEAD_MS;
    if (relay.dead || !relay.has_list || (runs && plc_wall_ms() - relay.round < DEAD_MS))
    {
        return;
    }
    const char* why = runs ? "the logger does not save how things are now every second: "
                             "datalogger save-live <file> 1"
                           : "the logger does not run";
    log_error("%s", why);
    relay.dead = true;
    for (FeedValue& value : relay.values)
    {
        value.status = (uint8_t)LogStatus::LOGGER_OFF;
    }
    for (FeedPlcState& plc : relay.plcs)
    {
        plc = { (uint8_t)BulkState::DOWN, 0, why };
    }
    send_round(relay);
}

static void send_round(Relay& relay)
{
    FeedRound round;
    round.time_ms = plc_wall_ms();
    round.plcs = relay.plcs.data();
    round.plc_count = relay.plcs.size();
    round.values = relay.values.data();
    round.value_count = relay.values.size();
    round.active = relay.active.data();
    round.active_count = relay.active.size();
    feed_update(relay.feed, round);
    relay.sent_ms = plc_monotonic_ms();
}
