#include "pretend.hpp"

#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "screen.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <string.h>
#include <vector>

constexpr int PASS_BYTES = 8 * 1024 * 1024; // of one screen in one pass
constexpr double SLOW_SECONDS = 2.5;        // for one update
constexpr int FROZEN_AFTER = 2;             // updates
constexpr int SETTLE_MS = 20000;
constexpr size_t DELAY_STEPS = 60000; // tenths of a millisecond; longer ones are put in the last
constexpr int SLOW_LOOK_MS = 20;
constexpr double NETWORK_BURST_US = 5000.0; // what a switch may hold
constexpr double NETWORK_SHARE = 65536.0;   // bytes for one screen before the next has its turn

enum class PretendKind
{
    GOOD,
    SLOW,
    FROZEN,
};

constexpr int64_t NOT_SEEN = -1;

struct PretendScreen
{
    ScreenData data;
    PretendKind kind = PretendKind::GOOD;
    std::vector<int> stamps; // tags with the time of their change
    std::vector<int64_t> stamp_before; // NOT_SEEN until an update brought it
    int64_t newest_us = 0;
    int64_t updated_us = 0;
    int64_t time_before_ms = 0;
    int unused_before = 0;
    double allowance = 0.0; // bytes a slow one may take now
    int64_t allowance_us = 0;
};

// How often each delay came.
struct PretendDelays
{
    std::vector<int64_t> steps = std::vector<int64_t>(DELAY_STEPS, 0);
    int64_t count = 0;
    int64_t worst_us = 0;
};

static void add_delay(PretendDelays& delays, int64_t delay_us);
static int64_t delay_below(const PretendDelays& delays, double part);
static int may_take(PretendScreen& screen, int64_t now_us);
static bool was_dropped(int sock);
static void look_at_list(PretendScreen& screen);
static void look_at_update(PretendScreen& screen, int64_t now_us, int64_t clock_ahead_us,
                           bool measuring, LinkResult& result, PretendDelays& delays,
                           PretendDelays& fresh);
static int64_t processor_us();

LinkResult pretend_run(const std::string& address, const LinkRun& run, int64_t clock_ahead_us,
                       const volatile long& stop)
{
    std::vector<PretendScreen> screens(run.screens + run.slow + run.frozen);
    for (size_t i = 0; i < screens.size(); i++)
    {
        screen_init(screens[i].data, address, (int)run.port);
        screens[i].kind = i < run.screens              ? PretendKind::GOOD
                          : i < run.screens + run.slow ? PretendKind::SLOW
                                                       : PretendKind::FROZEN;
    }

    LinkResult result;
    PretendDelays delays;
    PretendDelays fresh;
    std::vector<ScreenEventKind> events;
    std::vector<NetWatch> watches;
    int64_t begun_us = link_now_us();
    int64_t measured_from_us = 0;
    int64_t processor_before_us = 0;
    double network = 0.0; // bytes that all may still take, with a limit
    int64_t network_us = begun_us;
    size_t turn = 0;
    while (!stop)
    {
        int64_t pass_us = link_now_us();
        if (run.network > 0)
        {
            double per_us = (double)run.network; // MB a second is bytes a microsecond
            network = std::min(network + per_us * (double)(pass_us - network_us),
                               per_us * NETWORK_BURST_US);
            network_us = pass_us;
        }
        if (measured_from_us > 0 && pass_us - measured_from_us >= run.seconds * 1000000LL)
        {
            break;
        }
        if (measured_from_us == 0 && pass_us - begun_us > SETTLE_MS * 1000LL)
        {
            log_error("not every screen got its first update within %d s", SETTLE_MS / 1000);
            result.lost++;
            break;
        }

        bool measuring = measured_from_us > 0;
        size_t right = 0;
        watches.clear();
        bool slow = false;
        turn++;
        for (size_t i = 0; i < screens.size(); i++)
        {
            PretendScreen& screen = screens[(turn + i) % screens.size()];
            events.clear();
            int most = may_take(screen, pass_us);
            if (run.network > 0) // everybody's packets share the wire
            {
                most = std::min(most, (int)std::max(std::min(network, NETWORK_SHARE), 0.0));
            }
            int taken = most > 0 || screen.data.step != ScreenStep::LISTENING
                            ? screen_tick(screen.data, most, events)
                            : 0;
            screen.allowance -= taken;
            network -= taken;
            result.bytes += measuring ? taken : 0;
            for (ScreenEventKind event : events)
            {
                switch (event)
                {
                    case ScreenEventKind::CONNECTED:
                        break;
                    case ScreenEventKind::LIST:
                        look_at_list(screen);
                        break;
                    case ScreenEventKind::UPDATE:
                        look_at_update(screen, link_now_us(), clock_ahead_us, measuring, result,
                                       delays, fresh);
                        break;
                    case ScreenEventKind::LOST:
                        if (measuring)
                        {
                            // A slow one may well be longer than 3 s without an update.
                            result.lost += screen.kind == PretendKind::GOOD ? 1 : 0;
                        }
                        break;
                }
            }
            right += screen.kind == PretendKind::GOOD && screen.data.live ? 1 : 0;
            slow = slow || screen.kind == PretendKind::SLOW;
            bool listens = screen.data.step == ScreenStep::LISTENING;
            if (listens && screen.kind == PretendKind::GOOD && run.network == 0)
            {
                watches.push_back({ screen.data.sock, false });
            }
        }
        if (measured_from_us == 0 && right == run.screens)
        {
            measured_from_us = link_now_us();
            result.settled_us = measured_from_us - begun_us;
            processor_before_us = processor_us();
        }
        result.longest_us = std::max(result.longest_us, measuring ? link_now_us() - pass_us : 0);
        net_watch(watches.data(), (int)watches.size(),
                  run.network > 0 || measured_from_us == 0 ? 1 : SLOW_LOOK_MS);
    }

    result.processor_us = processor_us() - processor_before_us;
    for (PretendScreen& screen : screens)
    {
        if (screen.kind == PretendKind::FROZEN)
        {
            result.frozen_lost += was_dropped(screen.data.sock) ? 1 : 0;
        }
        screen_close(screen.data);
    }
    result.samples = delays.count;
    result.delay_usual_us = delay_below(delays, 0.5);
    result.delay_most_us = delay_below(delays, 0.99);
    result.delay_worst_us = delays.worst_us;
    result.fresh_usual_us = delay_below(fresh, 0.5);
    result.fresh_most_us = delay_below(fresh, 0.99);
    return result;
}

// A frozen screen reads nothing, and so does not notice that the service gave it up. This looks,
// past all that had still come in, and all that was still on its way.
static bool was_dropped(int sock)
{
    std::vector<uint8_t> waste(1 << 20);
    int64_t end_ms = plc_monotonic_ms() + 500;
    int got = 1;
    while (sock >= 0 && got >= 0 && plc_monotonic_ms() < end_ms)
    {
        got = net_recv(sock, waste.data(), (int)waste.size());
        if (got == 0)
        {
            net_sleep(1);
        }
    }
    return sock < 0 || got < 0;
}

// How many bytes this screen takes in this pass.
static int may_take(PretendScreen& screen, int64_t now_us)
{
    bool fed = screen.data.updates > 0;
    if (screen.kind == PretendKind::GOOD || !fed)
    {
        return PASS_BYTES;
    }
    if (screen.kind == PretendKind::FROZEN)
    {
        return screen.data.updates < FROZEN_AFTER ? PASS_BYTES : 0;
    }
    double per_second = (double)screen.data.values.size() * 9.0 / SLOW_SECONDS;
    double passed = screen.allowance_us > 0 ? (double)(now_us - screen.allowance_us) / 1e6 : 0.0;
    screen.allowance = std::min(screen.allowance + per_second * passed, per_second);
    screen.allowance_us = now_us;
    return std::max((int)screen.allowance, 0);
}

static void look_at_list(PretendScreen& screen)
{
    screen.stamps.clear();
    for (size_t i = 0; i < screen.data.list.tags.size(); i++)
    {
        const FeedTag& tag = screen.data.list.tags[i];
        if (tag.type != FeedType::TEXT && tag.type != FeedType::BOOL &&
            tag.name.compare(0, strlen(STAMP_NAME), STAMP_NAME) == 0)
        {
            screen.stamps.push_back((int)i);
        }
    }
    for (FeedTag& tag : screen.data.list.tags) // fifty copies of the names would only fill memory
    {
        std::string().swap(tag.name);
    }
    screen.stamp_before.assign(screen.stamps.size(), NOT_SEEN);
    screen.time_before_ms = 0;
}

// Every value is looked at, as a picture would.
static void look_at_update(PretendScreen& screen, int64_t now_us, int64_t clock_ahead_us,
                           bool measuring, LinkResult& result, PretendDelays& delays,
                           PretendDelays& fresh)
{
    bool wrong =
        screen.data.time_ms < screen.time_before_ms || screen.data.unused != screen.unused_before;
    screen.time_before_ms = screen.data.time_ms;
    screen.unused_before = screen.data.unused;

    bool counts = measuring && screen.kind == PretendKind::GOOD;
    int64_t service_now_us = now_us + clock_ahead_us;
    int64_t newest_us = 0;
    size_t good = 0;
    for (size_t i = 0; i < screen.stamps.size(); i++)
    {
        int tag = screen.stamps[i];
        const ScreenValue& value = screen.data.values[tag];
        int64_t stamp_us = screen.data.list.tags[tag].type == FeedType::REAL
                               ? (int64_t)screen_real(value)
                               : value.bits;
        if (value.status != 1)
        {
            continue;
        }
        good++;
        if (stamp_us != screen.stamp_before[i])
        {
            wrong = wrong || stamp_us < screen.stamp_before[i];
            if (counts && screen.stamp_before[i] != NOT_SEEN)
            {
                add_delay(delays, service_now_us - stamp_us);
            }
            screen.stamp_before[i] = stamp_us;
        }
        newest_us = std::max(newest_us, stamp_us);
    }
    result.wrong += wrong ? 1 : 0;

    bool news = newest_us > screen.newest_us;
    screen.newest_us = std::max(newest_us, screen.newest_us);
    if (!measuring)
    {
        screen.updated_us = now_us;
        return;
    }
    if (!counts)
    {
        result.slow_updates += screen.kind == PretendKind::SLOW ? 1 : 0;
        return;
    }
    result.updates++;
    result.gap_us = std::max(result.gap_us, now_us - screen.updated_us);
    screen.updated_us = now_us;
    if (news)
    {
        add_delay(fresh, service_now_us - newest_us);
    }
    if (good == 0 && !screen.stamps.empty() && result.off_from_us == 0)
    {
        result.off_from_us = service_now_us;
    }
    if (good > 0 && result.off_from_us != 0 && result.off_to_us == 0)
    {
        result.off_to_us = service_now_us;
    }
}

static void add_delay(PretendDelays& delays, int64_t delay_us)
{
    size_t step = (size_t)std::max(delay_us / 100, (int64_t)0);
    delays.steps[std::min(step, DELAY_STEPS - 1)]++;
    delays.count++;
    delays.worst_us = std::max(delays.worst_us, delay_us);
}

// The delay that so large a part of them did not exceed.
static int64_t delay_below(const PretendDelays& delays, double part)
{
    int64_t seen = 0;
    for (size_t i = 0; i < DELAY_STEPS; i++)
    {
        seen += delays.steps[i];
        if (seen > 0 && (double)seen >= part * (double)delays.count)
        {
            return (int64_t)(i + 1) * 100;
        }
    }
    return 0;
}

static int64_t processor_us()
{
    FILETIME created;
    FILETIME exited;
    FILETIME kernel;
    FILETIME user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    uint64_t ticks = (((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime) +
                     (((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime);
    return (int64_t)(ticks / 10);
}
