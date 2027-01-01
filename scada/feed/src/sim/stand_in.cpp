// feed-stand-in.exe: a service with made-up values, to try the feed and the pretend screens
// without a PLC or a logger.
//
//     feed-stand-in [--values n] [--port p] [--address ip] [--alarms n]
//
// Every second a tenth of the values changes. Most carry the time at which they did, so that a
// screen can tell how late it has them. It runs until Ctrl+C, or until its input is closed, and
// then says on one line what it cost, for feed-bench.

#include "bench_link.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "pretend.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <stdlib.h>
#include <string>
#include <vector>

constexpr int ROUND_MS = 1000;
constexpr int PLCS = 4;
constexpr int ACTIVE_EVERY = 10; // one alarm in so many is on

static volatile long stopping = 0;

static BOOL WINAPI on_console_event(DWORD event);
static bool input_closed();

int main(int argc, char** argv)
{
    int count = 5000;
    int port = FEED_PORT;
    int alarms = 500;
    std::string address = "127.0.0.1";
    for (int i = 1; i + 1 < argc; i += 2)
    {
        std::string name = argv[i];
        int number = std::max(atoi(argv[i + 1]), 0);
        count = name == "--values" ? number : count;
        port = name == "--port" ? number : port;
        alarms = name == "--alarms" ? number : alarms;
        address = name == "--address" ? argv[i + 1] : address;
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    timeBeginPeriod(1);

    FeedList list;
    list.severities = { { "low", 0x6BD68A }, { "medium", 0xFFB627 }, { "high", 0xFF5A3C } };
    for (int i = 0; i < PLCS; i++)
    {
        list.plcs.push_back("PLC " + std::to_string(i + 1));
    }
    for (int i = 0; i < count; i++)
    {
        FeedTag tag;
        tag.plc = i * PLCS / count;
        tag.type = i % 10 == 9 ? FeedType::REAL : i % 10 == 8 ? FeedType::BOOL : FeedType::INTEGER;
        tag.name =
            (tag.type == FeedType::BOOL ? "Conveyor_Running_" : STAMP_NAME) + std::to_string(i);
        list.tags.push_back(tag);
    }
    for (int i = 0; i < alarms && count > 0; i++)
    {
        const FeedTag& tag = list.tags[i % count];
        list.alarms.push_back({ tag.plc, i % 3, tag.name,
                                "Conveyor " + std::to_string(i) + " has a made-up fault", "" });
    }

    Feed* feed = feed_create();
    std::string error;
    if (!feed_listen(feed, address.c_str(), port, error))
    {
        log_error("%s", error.c_str());
        return 1;
    }
    int64_t list_us = link_now_us();
    feed_set_list(feed, list);
    list_us = link_now_us() - list_us;

    std::vector<FeedValue> values((size_t)count);
    for (FeedValue& value : values)
    {
        value.status = 1;
        value.integer = 0;
    }
    std::vector<FeedPlcState> plcs(PLCS, FeedPlcState{ 3, 1, "" });
    std::vector<FeedActive> active;
    for (int i = 0; i < (int)list.alarms.size(); i += ACTIVE_EVERY)
    {
        active.push_back({ (uint32_t)i, plc_wall_ms() });
    }

    std::vector<NetWatch> watches;
    int64_t next_ms = plc_monotonic_ms();
    int64_t longest_us = 0;
    int64_t round = 0;
    while (!stopping)
    {
        int64_t pass_us = link_now_us();
        if (plc_monotonic_ms() >= next_ms)
        {
            next_ms += ROUND_MS;
            int64_t now_us = link_now_us();
            for (int i = 0; i < count; i += 10) // one of every ten, each in its turn
            {
                int at = i + (int)((i / 10 + round) % 10);
                if (at < count)
                {
                    bool is_bool = list.tags[at].type == FeedType::BOOL;
                    values[at].integer = is_bool ? 1 - values[at].integer : now_us;
                    values[at].real = (double)now_us;
                }
            }
            round++;
            FeedRound everything;
            everything.time_ms = plc_wall_ms();
            everything.plcs = plcs.data();
            everything.plc_count = plcs.size();
            everything.values = values.data();
            everything.value_count = values.size();
            everything.active = active.data();
            everything.active_count = active.size();
            feed_update(feed, everything);
            if (input_closed())
            {
                break;
            }
        }
        bool more = feed_tick(feed);
        longest_us = std::max(longest_us, link_now_us() - pass_us);

        watches.clear();
        feed_watch(feed, watches);
        int wait_ms = (int)std::max(next_ms - plc_monotonic_ms(), (int64_t)0);
        net_watch(watches.data(), (int)watches.size(), more ? 0 : std::min(wait_ms, 200));
    }

    const FeedStatus& status = feed_status(feed);
    log_output("longest_us %lld skipped %lld dropped %lld bytes %lld updates %lld sent %lld "
               "update_bytes %d list_bytes %d list_us %lld",
               (long long)longest_us, (long long)status.skipped, (long long)status.dropped,
               (long long)status.bytes, (long long)status.updates, (long long)status.sent,
               status.update_bytes, status.list_bytes, (long long)list_us);
    feed_destroy(feed);
    timeEndPeriod(1);
    return 0;
}

static BOOL WINAPI on_console_event(DWORD)
{
    InterlockedExchange(&stopping, 1);
    return TRUE;
}

// The bench holds the other end of our input. By itself, with a console, there is no such thing.
static bool input_closed()
{
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    return GetFileType(input) == FILE_TYPE_PIPE &&
           !PeekNamedPipe(input, nullptr, 0, nullptr, nullptr, nullptr);
}
