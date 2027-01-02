// Tests for the feed and a screen's side of it. Plain functions that report each failure; exit
// code 1 if any failed. Loopback only.
//
//     feed-tests.exe              everything, as parts side by side
//     feed-tests.exe <part>       basics, hostile, crowd or trouble

#include "bench_link.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "messages.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "screen.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <stdio.h>
#include <string>
#include <vector>

constexpr const char* ADDRESS = "127.0.8.10";
constexpr int NUMBERS = 9999;
#ifdef __SANITIZE_ADDRESS__
constexpr int TROUBLE_TAGS = 6000; // checking them all takes long in such a build
#else
constexpr int TROUBLE_TAGS = 30000;
#endif
constexpr int ALL = 64 * 1024 * 1024; // bytes a tick: no limit
#ifdef NDEBUG
constexpr int SMOOTH_PASS_US = 20000;
#else
constexpr int SMOOTH_PASS_US = 100000000; // a debug build's times say nothing
#endif

struct Part
{
    const char* name;
    int port;
};
static const Part PARTS[] = {
    { "basics", 47201 }, { "hostile", 47202 }, { "crowd", 47203 }, { "trouble", 47204 }
};

static int port = 47200;
static int checks = 0;
static int failures = 0;
static uint32_t random_state = 1;

// A service with something to send, and what it sends.
struct Service
{
    Feed* feed = nullptr;
    FeedList list;
    std::vector<FeedValue> values;
    std::vector<std::string> texts;
    std::vector<FeedPlcState> plcs;
    std::vector<FeedActive> active;
    int64_t number = 0; // of the last round; every value follows from it
    int64_t longest_us = 0;
};

static int run_parts(const char* exe);
static void check(bool ok, const char* what);
static uint32_t next_random();
static int64_t clock_us();
static void start(Service& service, int tags, int kind);
static void stop(Service& service);
static void make_list(Service& service, int tags, int kind);
static bool send_round(Service& service);
static void pass(Service& service);
static int64_t expected_number(int64_t round, size_t tag);
static bool is_right(const ScreenData& screen);
static bool feed_until(Service& service, std::vector<ScreenData>& screens, int updates, int ms);

static void test_everything_arrives();
static void test_list_changes();
static void test_list_behind_update();
static void test_refusals();
static void test_restart();
static void test_silence();
static void test_service_gone();
static void test_hostile_screens();
static void test_hostile_service();
static void test_hostile_orders();
static void test_crowd();
static void test_very_many();
static void test_coming_and_going();
static void test_slow_and_frozen();

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return run_parts(argv[0]);
    }
    std::string part = argv[1];
    for (const Part& known : PARTS)
    {
        port = part == known.name ? known.port : port;
    }
    timeBeginPeriod(1);
    if (part == "basics")
    {
        test_everything_arrives();
        test_list_changes();
        test_list_behind_update();
        test_refusals();
        test_restart();
        test_silence();
        test_service_gone();
    }
    else if (part == "hostile")
    {
        test_hostile_screens();
        test_hostile_service();
        test_hostile_orders();
    }
    else if (part == "crowd")
    {
        test_crowd();
        test_very_many();
        test_coming_and_going();
    }
    else if (part == "trouble")
    {
        test_slow_and_frozen();
    }
    timeEndPeriod(1);
    log_output("%s: %d checks, %d failed", part.c_str(), checks, failures);
    return failures > 0 || checks == 0 ? 1 : 0;
}

// Each part in a process of its own, all at once. A crash fails its part.
static int run_parts(const char* exe)
{
    HANDLE running[sizeof(PARTS) / sizeof(PARTS[0])];
    int count = 0;
    for (const Part& part : PARTS)
    {
        char command[1024];
        snprintf(command, sizeof(command), "\"%s\" %s", exe, part.name);
        STARTUPINFOA startup = {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process = {};
        if (!CreateProcessA(nullptr, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                            &startup, &process))
        {
            log_error("can't start part %s", part.name);
            return 1;
        }
        CloseHandle(process.hThread);
        running[count++] = process.hProcess;
    }
    int failed = 0;
    for (int i = 0; i < count; i++)
    {
        DWORD code = 1;
        WaitForSingleObject(running[i], INFINITE);
        GetExitCodeProcess(running[i], &code);
        CloseHandle(running[i]);
        if (code != 0)
        {
            log_error("part %s failed (0x%08lX)", PARTS[i].name, code);
            failed = 1;
        }
    }
    return failed;
}

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s", what);
    }
}

static uint32_t next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static int64_t clock_us()
{
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (int64_t)((double)now.QuadPart * 1000000.0 / (double)frequency.QuadPart);
}

// ---------------------------------------------------------------------------
//  A service whose every value can be told from the number of the round.
// ---------------------------------------------------------------------------

static void start(Service& service, int tags, int kind)
{
    service.feed = feed_create();
    std::string error;
    if (!feed_listen(service.feed, ADDRESS, port, error))
    {
        check(false, error.c_str());
    }
    make_list(service, tags, kind);
}

static void stop(Service& service)
{
    feed_destroy(service.feed);
    service = Service();
}

// kind: another one gives other names and types. NUMBERS: no strings, for very many.
static void make_list(Service& service, int tags, int kind)
{
    service.list = FeedList();
    service.list.plcs = { "North", "South" };
    service.list.severities = { { "low", 0x00FF00 }, { "high", 0xFF0000 } };
    for (int i = 0; i < tags; i++)
    {
        FeedTag tag;
        tag.plc = i % 2;
        tag.type = (FeedType)((i + kind) % (kind == NUMBERS ? 3 : 4));
        tag.name = "K" + std::to_string(kind) + "_" + std::to_string(i);
        service.list.tags.push_back(tag);
    }
    for (int i = 0; i < 10; i++)
    {
        service.list.alarms.push_back(
            { i % 2, i % 2, "Tag", "Alarm " + std::to_string(i), "More" });
    }
    service.values.assign((size_t)tags, FeedValue());
    service.texts.assign((size_t)tags, std::string());
    service.plcs.assign(2, FeedPlcState());
    feed_set_list(service.feed, service.list);
}

static int64_t expected_number(int64_t round, size_t tag)
{
    return round * 1000003 + (int64_t)tag * 17 - 5;
}

static bool send_round(Service& service)
{
    service.number++;
    for (size_t i = 0; i < service.values.size(); i++)
    {
        FeedValue& value = service.values[i];
        int64_t number = expected_number(service.number, i);
        value.status = (uint8_t)(number % 3 != 0);
        value.integer = service.list.tags[i].type == FeedType::BOOL ? number & 1 : number;
        value.real = (double)number / 7.0;
        if (service.list.tags[i].type == FeedType::TEXT)
        {
            service.texts[i] = std::string((size_t)(number % 90), 'x') + std::to_string(number);
            value.text = service.texts[i].data();
            value.text_size = (uint32_t)service.texts[i].size();
        }
    }
    service.plcs[0] = { 3, 1, "" };
    service.plcs[1] = { 0, 0, "no answer " + std::to_string(service.number) };
    service.active.clear();
    for (uint32_t i = 0; i < (uint32_t)(service.number % 10); i++)
    {
        service.active.push_back({ i, service.number * 10 + i });
    }
    FeedRound round;
    round.time_ms = service.number; // stands for the round, so that a screen can be checked
    round.plcs = service.plcs.data();
    round.plc_count = service.plcs.size();
    round.values = service.values.data();
    round.value_count = service.values.size();
    round.active = service.active.data();
    round.active_count = service.active.size();
    int64_t before = clock_us();
    bool ok = feed_update(service.feed, round);
    service.longest_us = std::max(service.longest_us, clock_us() - before);
    return ok;
}

static void pass(Service& service)
{
    int64_t before = clock_us();
    feed_tick(service.feed);
    service.longest_us = std::max(service.longest_us, clock_us() - before);
}

// Everything in the screen belongs to the one round it says it has.
static bool is_right(const ScreenData& screen)
{
    int64_t round = screen.time_ms;
    bool right = screen.live && screen.list.plcs.size() == 2 && screen.list.alarms.size() == 10 &&
                 screen.list.severities[1].color == 0xFF0000 &&
                 screen.list.alarms[7].title == "Alarm 7" &&
                 screen.list.alarms[7].description == "More" &&
                 screen.plcs[1].error == "no answer " + std::to_string(round) &&
                 screen.plcs[0].state == 3 && screen.active.size() == (size_t)(round % 10);
    for (size_t i = 0; right && i < screen.active.size(); i++)
    {
        right = screen.active[i].alarm == i && screen.active[i].began_ms == round * 10 + (int)i;
    }
    for (size_t i = 0; right && i < screen.values.size(); i++)
    {
        int64_t number = expected_number(round, i);
        right = screen.values[i].status == (uint8_t)(number % 3 != 0);
        switch (screen.list.tags[i].type)
        {
            case FeedType::BOOL:
                right = right && screen.values[i].bits == (number & 1);
                break;
            case FeedType::INTEGER:
                right = right && screen.values[i].bits == number;
                break;
            case FeedType::REAL:
                right = right && screen_real(screen.values[i]) == (double)number / 7.0;
                break;
            case FeedType::TEXT:
                right = right && screen.texts[i] == std::string((size_t)(number % 90), 'x') +
                                                        std::to_string(number);
                break;
        }
    }
    return right;
}

// Rounds every 20 ms until every screen has had so many more updates, each of them checked.
static bool feed_until(Service& service, std::vector<ScreenData>& screens, int updates, int ms)
{
    std::vector<int> wanted;
    for (const ScreenData& screen : screens)
    {
        wanted.push_back(screen.updates + updates);
    }
    int64_t end = plc_monotonic_ms() + ms;
    int64_t next = 0;
    bool right = true;
    std::vector<ScreenEventKind> events;
    while (plc_monotonic_ms() < end)
    {
        if (plc_monotonic_ms() >= next)
        {
            next = plc_monotonic_ms() + 20;
            send_round(service);
        }
        pass(service);
        bool done = true;
        for (size_t i = 0; i < screens.size(); i++)
        {
            events.clear();
            screen_tick(screens[i], ALL, events);
            for (ScreenEventKind event : events)
            {
                right = right && (event != ScreenEventKind::UPDATE || is_right(screens[i]));
            }
            done = done && screens[i].updates >= wanted[i];
        }
        if (done)
        {
            return right;
        }
        net_sleep(0);
    }
    return false;
}

// ---------------------------------------------------------------------------
//  Basics.
// ---------------------------------------------------------------------------

static void test_everything_arrives()
{
    Service service;
    start(service, 400, 0);
    std::vector<ScreenData> screens(3);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    check(feed_until(service, screens, 30, 5000), "every kind of value, state and alarm arrives");
    check(screens[0].list.tags[7].name == "K0_7" && screens[0].list.tags[7].plc == 1,
          "with the names");
    check(feed_status(service.feed).screens == 3, "three screens");

    FeedRound round;
    check(!feed_update(service.feed, round), "a round that does not fit the list is not sent");
    FeedValue one;
    round.values = &one;
    round.value_count = 1;
    check(!feed_update(service.feed, round), "nor one with too few values");

    // No tags at all is a list too.
    make_list(service, 0, 0);
    check(feed_until(service, screens, 3, 3000), "an empty list");
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

static void test_list_changes()
{
    Service service;
    start(service, 300, 0);
    std::vector<ScreenData> screens(4);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    bool right = feed_until(service, screens, 3, 3000);
    for (int i = 1; i <= 40; i++)
    {
        send_round(service); // on its way while the list changes
        if (i % 3 == 0)
        {
            pass(service);
        }
        make_list(service, 100 + (int)(next_random() % 400), i);
        right = feed_until(service, screens, 1 + i % 2, 3000) && right;
    }
    check(right, "through 40 new lists every update goes by its own");
    int unused = 0;
    for (ScreenData& screen : screens)
    {
        unused += screen.unused;
        screen_close(screen);
    }
    check(unused == 0, "and none had to be thrown away");
    stop(service);
}

// Both are there when the screen looks, and the round by the new list is not there yet.
static void test_list_behind_update()
{
    Service service;
    start(service, 300, 0);
    std::vector<ScreenData> screens(1);
    screen_init(screens[0], ADDRESS, port);
    check(feed_until(service, screens, 2, 3000), "a screen");
    std::vector<ScreenEventKind> events;
    net_sleep(20);
    screen_tick(screens[0], ALL, events); // what is left of that
    pass(service);

    send_round(service);
    pass(service);
    make_list(service, 50, 1);
    pass(service);
    net_sleep(50);
    events.clear();
    screen_tick(screens[0], ALL, events);
    check(!events.empty() && events.back() == ScreenEventKind::UPDATE && is_right(screens[0]) &&
              screens[0].values.size() == 300,
          "after an update the screen still has the list that it goes by");
    events.clear();
    screen_tick(screens[0], ALL, events);
    check(events.size() == 1 && events[0] == ScreenEventKind::LIST && !screens[0].live &&
              screens[0].values.size() == 50,
          "the new list comes with the next look");
    check(feed_until(service, screens, 2, 3000), "and it goes on");
    screen_close(screens[0]);
    stop(service);
}

static int say_hello(const char* name, uint32_t version)
{
    int sock = net_connect_begin(ADDRESS, port);
    while (net_connect_poll(sock) == 0)
    {
        net_sleep(1);
    }
    MessageBytes hello;
    message_begin(hello, MessageKind::HELLO);
    hello.insert(hello.end(), name, name + 4);
    message_put_u32(hello, version);
    message_end(hello);
    net_send(sock, hello.data(), (int)hello.size());
    return sock;
}

static void test_refusals()
{
    Service service;
    start(service, 10, 0);
    send_round(service);
    int old = say_hello("PTBX", 99);
    int other = say_hello("HTTP", 1);
    MessageBytes heard(4096);
    int got = 0;
    int other_got = 0;
    for (int i = 0; i < 200 && (got <= 0 || other_got == 0); i++)
    {
        pass(service);
        int now = net_recv(old, heard.data(), (int)heard.size());
        got = now > 0 ? now : got;
        uint8_t ignored[64];
        other_got = other_got != 0 ? other_got : net_recv(other, ignored, sizeof(ignored));
        net_sleep(1);
    }
    MessageReader reader = { .data = heard.data(),
                             .size = (size_t)std::max(got, 0),
                             .at = MESSAGE_HEADER };
    std::string why = message_take_text(reader);
    check(got > 0 && heard[4] == (uint8_t)MessageKind::REFUSED &&
              why.find("version 99") != std::string::npos,
          "another version is told so");
    check(other_got < 0, "something that is no screen is hung up on");
    net_close(old);
    net_close(other);

    // One screen more than there may be.
    std::vector<ScreenData> screens(FEED_MOST_SCREENS + 1);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    std::vector<ScreenEventKind> events;
    int refused = 0;
    int64_t end = plc_monotonic_ms() + 8000;
    int64_t next = 0;
    while (plc_monotonic_ms() < end &&
           (refused == 0 || feed_status(service.feed).screens < FEED_MOST_SCREENS))
    {
        if (plc_monotonic_ms() > next)
        {
            send_round(service);
            next = plc_monotonic_ms() + 50;
        }
        pass(service);
        refused = 0;
        for (ScreenData& screen : screens)
        {
            events.clear();
            screen_tick(screen, ALL, events);
            refused += screen.error.find("screens already") != std::string::npos ? 1 : 0;
        }
    }
    check(feed_status(service.feed).screens == FEED_MOST_SCREENS && refused == 1,
          "as many as there may be, and one is refused");
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

static void test_restart()
{
    Service service;
    start(service, 200, 0);
    std::vector<ScreenData> screens(5);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    check(feed_until(service, screens, 3, 3000), "before");
    stop(service);
    std::vector<ScreenEventKind> events;
    int lost = 0;
    int64_t end = plc_monotonic_ms() + 1500;
    while (plc_monotonic_ms() < end)
    {
        for (ScreenData& screen : screens)
        {
            events.clear();
            screen_tick(screen, ALL, events);
            lost += (int)std::count(events.begin(), events.end(), ScreenEventKind::LOST);
        }
        net_sleep(5);
    }
    bool live = false;
    for (const ScreenData& screen : screens)
    {
        live = live || screen.live || screen.error.empty();
    }
    check(!live && lost == 5, "each screen says once that the service is gone, and why");

    start(service, 150, 2); // the same list number as before, but another run
    int64_t began = plc_monotonic_ms();
    check(feed_until(service, screens, 3, 8000), "and all are right again after it starts");
    log_output("  right again after %d ms", (int)(plc_monotonic_ms() - began));
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

// A service that is there but sends nothing.
static void test_silence()
{
    Service service;
    start(service, 20, 0);
    std::vector<ScreenData> screens(1);
    screen_init(screens[0], ADDRESS, port);
    feed_until(service, screens, 2, 3000);
    std::vector<ScreenEventKind> events;
    int64_t end = plc_monotonic_ms() + 3400;
    while (plc_monotonic_ms() < end)
    {
        pass(service);
        screen_tick(screens[0], ALL, events);
        net_sleep(5);
    }
    check(!screens[0].live && std::count(events.begin(), events.end(), ScreenEventKind::LOST) == 1,
          "after 3 s without an update nothing is live");
    check(feed_until(service, screens, 1, 2000), "and the next one makes it live again");
    screen_close(screens[0]);
    stop(service);
}

// The service's computer lost its power: nothing comes any more, not even the end of the
// connection. A socket that takes the screen in and says nothing is the same to the screen.
static void test_service_gone()
{
    int listener = net_listen(ADDRESS, port);
    std::vector<int> socks;
    std::vector<ScreenEventKind> events;
    ScreenData screen;
    screen_init(screen, ADDRESS, port);
    int64_t end = plc_monotonic_ms() + 13000;
    while (plc_monotonic_ms() < end && socks.size() < 2)
    {
        int sock = net_accept(listener);
        if (sock >= 0)
        {
            socks.push_back(sock);
        }
        screen_tick(screen, ALL, events);
        net_sleep(5);
    }
    check(socks.size() == 2 && events.size() > 1 && events[1] == ScreenEventKind::LOST,
          "a screen connects again when nothing comes for long");
    screen_close(screen);
    for (int sock : socks)
    {
        net_close(sock);
    }
    net_close(listener);
}

// ---------------------------------------------------------------------------
//  Hostile bytes.
// ---------------------------------------------------------------------------

static void test_hostile_screens()
{
    Service service;
    start(service, 500, 0);
    std::vector<ScreenData> good(2);
    for (ScreenData& screen : good)
    {
        screen_init(screen, ADDRESS, port);
    }
    bool right = feed_until(service, good, 3, 3000);
    std::vector<int> socks;
    for (int round = 0; round < 150; round++)
    {
        for (int i = 0; i < 20; i++)
        {
            int sock = net_connect_begin(ADDRESS, port);
            if (sock < 0)
            {
                continue;
            }
            for (int t = 0; t < 50 && net_connect_poll(sock) == 0; t++)
            {
                pass(service);
            }
            MessageBytes bytes;
            message_begin(bytes, MessageKind::HELLO);
            bytes.insert(bytes.end(), { 'P', 'T', 'B', 'X' });
            message_put_u32(bytes, MESSAGE_VERSION);
            message_end(bytes);
            if (next_random() % 4 != 0) // the others say hello properly, and then too much
            {
                bytes[next_random() % bytes.size()] = (uint8_t)next_random();
            }
            for (uint32_t extra = next_random() % 40; extra > 0; extra--)
            {
                bytes.push_back((uint8_t)next_random());
            }
            bytes.resize(next_random() % 5 == 0 ? next_random() % bytes.size() : bytes.size());
            if (!bytes.empty())
            {
                net_send(sock, bytes.data(), (int)bytes.size());
            }
            socks.push_back(sock);
        }
        right = feed_until(service, good, 1, 3000) && right;
        for (int sock : socks)
        {
            net_close(sock);
        }
        socks.clear();
    }
    check(right, "3,000 bad visitors, and the good screens notice nothing");
    for (ScreenData& screen : good)
    {
        screen_close(screen);
    }
    stop(service);
}

// Damaged messages, straight into screens through a real connection.
static void test_hostile_service()
{
    Service service;
    start(service, 120, 0);
    send_round(service);

    // What a healthy service sends, to damage.
    int sock = say_hello("PTBX", MESSAGE_VERSION);
    MessageBytes healthy;
    int64_t end = plc_monotonic_ms() + 500;
    while (plc_monotonic_ms() < end)
    {
        pass(service);
        uint8_t buffer[4096];
        int got = net_recv(sock, buffer, sizeof(buffer));
        healthy.insert(healthy.end(), buffer, buffer + std::max(got, 0));
    }
    net_close(sock);
    stop(service);
    check(healthy.size() > 1000, "a list and an update to damage");

    int listener = net_listen(ADDRESS, port);
    int damaged = 0;
    int survived = 0;
    int64_t longest = 0;
    end = plc_monotonic_ms() + 60000;
    while (damaged < 4000 && plc_monotonic_ms() < end)
    {
        ScreenData screen;
        screen_init(screen, ADDRESS, port);
        std::vector<ScreenEventKind> events;
        int client = -1;
        for (int i = 0; i < 200 && client < 0; i++)
        {
            screen_tick(screen, ALL, events);
            client = net_accept(listener);
        }
        screen_tick(screen, ALL, events);
        MessageBytes bytes = healthy;
        for (uint32_t hits = 1 + next_random() % 4; hits > 0; hits--)
        {
            uint32_t at = next_random() % 3 == 0 ? next_random() % 40
                                                 : next_random() % (uint32_t)bytes.size();
            bytes[at] = next_random() % 2 == 0 ? (uint8_t)0xFF : (uint8_t)next_random();
        }
        net_send(client, bytes.data(), (int)bytes.size());
        for (int i = 0; i < 20 && screen.step != ScreenStep::AWAY && screen.updates == 0; i++)
        {
            int64_t before = clock_us();
            screen_tick(screen, ALL, events);
            longest = std::max(longest, clock_us() - before);
        }
        survived += screen.updates;
        damaged++;
        net_close(client);
        screen_close(screen);
    }
    net_close(listener);
    log_output("  %d damaged messages, %d of them still usable, longest pass %d us", damaged,
               survived, (int)longest);
    check(damaged == 4000, "a screen takes any bytes");
    check(longest < SMOOTH_PASS_US, "and none of them for long");
}

// What screen-sim --wait hears from a computer that is not our bench.
static void test_hostile_orders()
{
    bool bounded = true;
    int taken = 0;
    for (int i = 0; i < 200000; i++)
    {
        MessageBytes bytes;
        link_begin(bytes, LinkKind::RUN);
        link_put_run(bytes, { .port = 47110, .screens = 5, .slow = 1, .seconds = 3 });
        for (uint32_t hits = next_random() % 4; hits > 0; hits--)
        {
            bytes[MESSAGE_HEADER + next_random() % (bytes.size() - MESSAGE_HEADER)] =
                (uint8_t)next_random();
        }
        bytes.resize(bytes.size() - (next_random() % 5 == 0 ? next_random() % 20 : 0));
        MessageReader reader = { .data = bytes.data(),
                                 .size = bytes.size(),
                                 .at = MESSAGE_HEADER };
        LinkRun run;
        if (link_take_run(reader, run))
        {
            taken++;
            bounded = bounded && run.screens + run.slow + run.frozen <= LINK_MOST_SCREENS &&
                      run.seconds <= LINK_MOST_SECONDS && run.port < 65536;
        }
    }
    check(bounded && taken > 0 && taken < 200000, "an order out of bounds is not taken");

    int listener = net_listen(ADDRESS, port);
    LinkPipe pipe;
    pipe.sock = net_connect_begin(ADDRESS, port);
    int other = -1;
    while (other < 0)
    {
        other = net_accept(listener);
    }
    const unsigned char endless[] = { 0xFF, 0xFF, 0xFF, 0x7F, 102 };
    net_send(other, endless, (int)sizeof(endless));
    MessageBytes message;
    int got = 0;
    for (int i = 0; i < 200 && got == 0; i++)
    {
        got = link_receive(pipe, message);
        net_sleep(1);
    }
    check(got == -1, "nor a message without an end");
    net_close(other);
    net_close(pipe.sock);
    net_close(listener);
}

// ---------------------------------------------------------------------------
//  Many screens.
// ---------------------------------------------------------------------------

static void test_crowd()
{
    Service service;
    start(service, 5000, 1);
    std::vector<ScreenData> screens(50);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    check(feed_until(service, screens, 20, 30000), "50 screens, 5,000 values, strings among them");
    log_output("  50 screens: %d bytes an update, longest pass %d us",
               feed_status(service.feed).update_bytes, (int)service.longest_us);
    check(service.longest_us < SMOOTH_PASS_US, "the service's loop is never held up");
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

// 300,000 names to screens that all come at once.
static void test_very_many()
{
    Service service;
    int64_t before = clock_us();
    start(service, 300000, NUMBERS);
    int64_t list_us = clock_us() - before;
    std::vector<ScreenData> screens(8);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    int64_t began = plc_monotonic_ms();
    check(feed_until(service, screens, 2, 60000), "300,000 values and their names");
    log_output(
        "  300,000 values: list %d ms to make and pack, %.1f MB; 8 screens right after %d ms; "
        "longest pass %d us",
        (int)(list_us / 1000), feed_status(service.feed).list_bytes / 1e6,
        (int)(plc_monotonic_ms() - began), (int)service.longest_us);
    check(service.longest_us < SMOOTH_PASS_US, "the names do not hold up the loop");
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

static void test_coming_and_going()
{
    Service service;
    start(service, 1000, 0);
    std::vector<ScreenData> screens(20);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    bool right = true;
    int restarts = 0;
    for (int round = 0; round < 150; round++)
    {
        // Some hang up in the middle of anything, and come back at once.
        for (ScreenData& screen : screens)
        {
            if (next_random() % 8 == 0)
            {
                screen_close(screen);
                screen_init(screen, ADDRESS, port);
                restarts++;
            }
        }
        std::vector<ScreenEventKind> events;
        send_round(service);
        for (uint32_t i = next_random() % 6; i > 0; i--)
        {
            pass(service);
            for (ScreenData& screen : screens)
            {
                events.clear();
                screen_tick(screen, 1 + (int)(next_random() % 20000), events);
                right = right && (screen.updates == 0 || !screen.live || is_right(screen));
            }
        }
    }
    check(right && feed_until(service, screens, 2, 5000), "screens come and go at any moment");
    log_output("  %d comings and goings", restarts);
    check(feed_status(service.feed).screens == 20, "and the service keeps count");
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}

// ---------------------------------------------------------------------------
//  Screens in trouble beside good ones.
// ---------------------------------------------------------------------------

static void test_slow_and_frozen()
{
    Service service;
    start(service, TROUBLE_TAGS, 0);
    std::vector<ScreenData> screens(6);
    for (ScreenData& screen : screens)
    {
        screen_init(screen, ADDRESS, port);
    }
    ScreenData& slow = screens[4];
    ScreenData& frozen = screens[5];
    std::vector<ScreenEventKind> events;
    bool right = true;
    int rounds = 0;
    int slow_rounds = 0;
    int64_t late = 0;
    int64_t dropped_ms = 0;
    int64_t started = plc_monotonic_ms();
    int64_t next = started;
    int64_t slow_next = 0;
    while (plc_monotonic_ms() - started < 22000)
    {
        int64_t now = plc_monotonic_ms();
        if (now >= next)
        {
            next += 200;
            rounds++;
            for (int i = 0; i < 4; i++) // the good ones have had the last round by now
            {
                late += rounds > 10 && screens[i].time_ms != service.number ? 1 : 0;
            }
            send_round(service);
        }
        pass(service);
        for (int i = 0; i < 4; i++)
        {
            events.clear();
            screen_tick(screens[i], ALL, events);
            for (ScreenEventKind event : events)
            {
                right = right && (event != ScreenEventKind::UPDATE || is_right(screens[i]));
            }
        }
        if (now >= slow_next) // a fifth of what is sent
        {
            slow_next = now + 50;
            events.clear();
            screen_tick(slow, slow.updates > 0 ? TROUBLE_TAGS : ALL, events);
            for (ScreenEventKind event : events)
            {
                if (event == ScreenEventKind::UPDATE)
                {
                    right = right && is_right(slow);
                    slow_rounds++;
                }
            }
        }
        if (frozen.updates < 2)
        {
            events.clear();
            screen_tick(frozen, ALL, events);
        }
        if (dropped_ms == 0 && feed_status(service.feed).dropped > 0)
        {
            dropped_ms = now - started;
        }
        net_sleep(1);
    }
    const FeedStatus& status = feed_status(service.feed);
    log_output("  %d rounds: the slow one got %d, the frozen one was dropped after %d ms; %lld "
               "skipped; longest pass %d us",
               rounds, slow_rounds, (int)dropped_ms, (long long)status.skipped,
               (int)service.longest_us);
    check(right, "what arrives is right, at the slow one too");
    check(late == 0, "the good ones get every round before the next");
    check(slow_rounds >= 5 && slow_rounds < rounds / 2, "the slow one gets what it can take");
    check(status.skipped > 0 && slow.live, "rounds are skipped for it, and it stays connected");
    check(dropped_ms >= 10000 && status.dropped == 1, "the frozen one is dropped, and only it");
    check(service.longest_us < SMOOTH_PASS_US, "and nobody holds up the loop");

    // It wakes up: hung up on, it connects again and is right.
    std::vector<ScreenData> woken(1);
    std::swap(woken[0], frozen);
    check(feed_until(service, woken, 2, 8000) || feed_until(service, woken, 2, 8000),
          "a frozen one that wakes up is right again");
    screen_close(woken[0]);
    for (ScreenData& screen : screens)
    {
        screen_close(screen);
    }
    stop(service);
}
