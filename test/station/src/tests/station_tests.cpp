// station-tests.exe: the station's flow against its simulated PLC, both in this process. Exit code
// 1 if any check failed.
//
//   station-tests.exe [<ip>]     another loopback address, to run several at once
#include "log.hpp"
#include "net.hpp"
#include "plc/station_plc.hpp"
#include "station.hpp"

#include <atomic>
#include <thread>

constexpr const char* TEST_IP = "127.0.0.26"; // not station-plc.exe's, which may be running

static int checks = 0;
static int failures = 0;
static Station station;
static StationPlc plc;
static bool plc_runs = true;
static std::atomic<bool> goodbye_over = false;

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s", what);
    }
}

static void pass()
{
    if (plc_runs)
    {
        station_plc_scan(plc);
    }
    station_tick(station);
    net_sleep(1);
}

static void run(int ms)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end_ms)
    {
        pass();
    }
}

static bool until_screen(StationScreen screen, int ms)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    while (station_view(station).screen != screen && plc_monotonic_ms() < end_ms)
    {
        pass();
    }
    return station_view(station).screen == screen;
}

static bool until_can_clear(int ms)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    while (!station_view(station).can_clear && plc_monotonic_ms() < end_ms)
    {
        pass();
    }
    return station_view(station).can_clear;
}

// The run before left the heartbeat on, so a first beat that is on changes nothing for the PLC,
// and it keeps turning Enabled off.
static void test_enabled_at_start()
{
    station_press_enable(station, true);
    run(3000);
    check(station_plc_get(plc, plc.enabled) == 1, "enabled before connecting reaches the PLC");
    check(station_view(station).enabled, "and stays on the screen");
    station_press_enable(station, false);
    run(500);
    check(station_plc_get(plc, plc.enabled) == 0, "and off again");
}

static void test_flow()
{
    check(until_screen(StationScreen::NUMBER, 3000), "a number shows while disabled");
    run(300);
    check(!station_view(station).can_clear, "but can't be cleared");
    station_press_clear(station);
    run(300);
    check(station_plc_get(plc, plc.clear) == 0, "not even by asking");

    station_press_enable(station, true);
    check(!station_view(station).can_clear, "nor before the PLC knows of the operator");
    check(until_can_clear(1000) && station_plc_get(plc, plc.enabled) == 1, "enabled");

    int number = station_view(station).number;
    station_press_clear(station);
    check(station_view(station).clearing && !station_view(station).can_clear, "one click only");
    check(until_screen(StationScreen::WAITING, 2000), "cleared, waiting on data");
    check(until_can_clear(3000) && station_view(station).number == number + 1, "the next one");
}

static void test_plc_decides()
{
    station_plc_set(plc, plc.enabled, 0);
    run(500);
    check(!station_view(station).enabled, "the PLC can turn the station off");
    station_press_enable(station, true);
    check(until_can_clear(1000), "and the operator back on");
}

static void test_unanswered_clear()
{
    plc.answers_clear = false;
    station_press_clear(station);
    run(4000);
    check(station_view(station).clearing, "still waiting for the PLC");
    run(1500);
    check(!station_view(station).clearing && !station_view(station).problem.empty(),
          "then it says so");
    check(!station_view(station).can_clear, "but a press would wait in the PLC for the next one");
    plc.cleared = 0;
    plc.answers_clear = true;
    run(500);
    check(station_view(station).problem.empty(), "the message goes when the PLC answers");
    check(until_can_clear(4000) && plc.cleared == 1, "one press cleared one number");
}

// A PLC with a queue: cleared and replaced within a scan.
static void test_instant_answer()
{
    plc.answer_clear_ms = 0;
    plc.next_number_ms = 0;
    check(until_can_clear(3000), "a number");
    plc.cleared = 0;
    int number = station_view(station).number;
    station_press_clear(station);
    for (int i = 0; i < 4; i++) // an impatient operator
    {
        run(200);
        station_press_clear(station);
    }
    check(plc.cleared == 1, "a double click clears one number");
    check(station_view(station).number == number + 1, "the next one shows");
    check(until_can_clear(2000), "and can be cleared after a moment");
    plc.answer_clear_ms = 300;
    plc.next_number_ms = 1000;
}

// The PLC moved on between the last poll and the press.
static void test_number_changed_under_press()
{
    check(until_can_clear(3000), "a number");
    plc.cleared = 0;
    int number = station_plc_get(plc, plc.number);
    station_plc_set(plc, plc.number, number + 500);
    station_press_clear(station);
    run(800);
    check(plc.cleared == 0 && station_plc_get(plc, plc.number) == number + 500,
          "a number the operator has not seen is not cleared");
    check(!station_view(station).clearing, "and the press is over");
}

// The connection drops with the clear still waiting in the PLC.
static void test_lost_while_clearing()
{
    check(until_can_clear(3000), "a number");
    plc.answers_clear = false;
    plc.cleared = 0;
    station_press_clear(station);
    run(400);
    check(station_plc_get(plc, plc.clear) == 1, "the clear is in the PLC");
    vplc_drop_clients(plc.vplc);
    check(until_screen(StationScreen::NOT_CONNECTED, 2000), "lost");
    check(until_screen(StationScreen::NUMBER, 9000), "back");
    run(2000);
    check(!station_view(station).can_clear, "no second clear on top of the first");
    station_press_clear(station);
    plc.answers_clear = true;
    check(until_can_clear(4000) && plc.cleared == 1, "one press cleared one number");
}

// The same number twice, with the zero between too short to be seen.
static void test_same_number()
{
    check(until_can_clear(3000), "a number");
    plc.answers_clear = false;
    plc.gives_numbers = false;
    station_press_clear(station);
    run(300);
    station_plc_set(plc, plc.clear, 0);
    plc.clear_ms = 0;
    run(500);
    check(!station_view(station).can_clear, "held back at first");
    run(1200);
    check(station_view(station).can_clear, "then it can be cleared");
    plc.answers_clear = true;
    plc.gives_numbers = true;
}

static void test_heartbeat()
{
    int changes = 0;
    bool last = station_plc_get(plc, plc.heartbeat) != 0;
    int64_t end_ms = plc_monotonic_ms() + 2600;
    while (plc_monotonic_ms() < end_ms)
    {
        pass();
        bool beat = station_plc_get(plc, plc.heartbeat) != 0;
        changes += beat != last ? 1 : 0;
        last = beat;
    }
    check(changes >= 4 && changes <= 6, "the heartbeat changes every half second");
    check(station_view(station).beating && plc.app_alive, "both sides know");
}

static void test_lost()
{
    plc_runs = false;
    check(until_screen(StationScreen::NOT_CONNECTED, 4000), "a PLC that stops is noticed");
    StationView view = station_view(station);
    check(view.number == 0 && !view.can_clear && !view.beating, "no stale number, no clear");
    check(!view.problem.empty(), "and it says why");
    plc_runs = true;
    check(until_can_clear(12000), "it comes back by itself, still enabled");
    check(station_plc_get(plc, plc.clear) == 0, "and clears nothing by itself");

    // Longer than the PLC waits for a heartbeat, so it turns Enabled off until it hears one.
    vplc_set_silent(plc.vplc, true);
    vplc_drop_clients(plc.vplc);
    run(11500);
    check(!plc.app_alive && station_plc_get(plc, plc.enabled) == 0, "the PLC gave the app up");
    vplc_set_silent(plc.vplc, false);
    check(until_can_clear(12000) && station_plc_get(plc, plc.enabled) == 1,
          "still enabled after a long outage");
}

static void keep_scanning()
{
    while (!goodbye_over)
    {
        station_plc_scan(plc);
        net_sleep(1);
    }
}

// station_close waits for the PLC, so here the PLC needs a thread of its own.
static void test_goodbye(const StationConfig& config)
{
    check(station_plc_get(plc, plc.enabled) == 1, "enabled until the end");
    std::thread scanning(keep_scanning);
    int64_t start_ms = plc_monotonic_ms();
    station_close(station);
    int took_ms = (int)(plc_monotonic_ms() - start_ms);
    goodbye_over = true;
    scanning.join();
    check(station_plc_get(plc, plc.enabled) == 0, "the PLC is told the operator is gone");
    check(took_ms < 300, "closing is quick");

    station_init(station, config);
    check(until_can_clear(3000) == false && station.live.plc.connected, "connect again, disabled");
    start_ms = plc_monotonic_ms();
    station_close(station); // nobody answers
    check(plc_monotonic_ms() - start_ms < 1200, "and not slow when the PLC is silent");
}

int main(int argc, char** argv)
{
    const char* ip = argc > 1 ? argv[1] : TEST_IP;
    if (!station_plc_start(plc, ip, "Station"))
    {
        log_error("%s", plc_last_error());
        return 1;
    }
    station_plc_set(plc, plc.heartbeat, 1);
    plc.last_beat = true;

    StationConfig config;
    config.address = ip;
    config.heartbeat_ms = 500;
    config.poll_ms = 50;
    station_init(station, config);

    check(station_view(station).screen == StationScreen::NOT_CONNECTED, "starts not connected");
    test_enabled_at_start();
    test_flow();
    test_plc_decides();
    test_unanswered_clear();
    test_instant_answer();
    test_number_changed_under_press();
    test_lost_while_clearing();
    test_same_number();
    test_heartbeat();
    test_lost();
    test_goodbye(config);
    station_plc_stop(plc);

    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}
