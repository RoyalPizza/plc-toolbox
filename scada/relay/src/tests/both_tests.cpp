// relay-tests.exe: the real programs, with both ways to feed screens at once on one logger. A
// screen on the logger's own port and one on the relay's must be told the same, round for round:
// every value, status, text, alarm and PLC. Then the logger is stopped, and killed, and nothing
// may stay live.
//
// Run from scada\relay, with data-logger built. Takes a good minute, for the simulated PLCs to go
// through everything: one goes away, one gets another program.

#include "bench_link.hpp"
#include "bench_tools.hpp"
#include "bulk.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "screen.hpp"

#include <timeapi.h>

#include <algorithm>
#include <map>
#include <stdio.h>
#include <string>
#include <vector>

constexpr int DIRECT_PORT = 47130;
constexpr int RELAY_PORT = 47131;
constexpr const char* FILE_NAME = "obj\\both.datalog";
constexpr const char* LOGGER = "..\\data-logger\\bin\\datalogger.exe ";
constexpr int TOGETHER_MS = 46000; // the simulator repeats itself every 40 s
constexpr int OFF_MOST_MS = 5000;
constexpr int SAME_ROUND_MS = 700;

struct Seen
{
    int compared = 0;
    int different = 0;
    int good = 0;
    int bad = 0;
    int alarms = 0;
    int down = 0;
    int lists = 0;
    std::string first;
};

static int checks = 0;
static int failures = 0;

static void check(bool ok, const char* what);
static bool logger(const std::string& arguments);
static bool make_file();
static std::map<std::string, std::string> told(const ScreenData& screen);
static void compare(const ScreenData& direct, const ScreenData& relay, Seen& seen);
static int good_values(const ScreenData& screen);
static int64_t wait_until(ScreenData& screen, bool good, int most_ms);
static void stop(Started& started);

int main()
{
    timeBeginPeriod(1);
    Started sim;
    Started log;
    Started relay;
    check(make_file(), "make a file");
    check(
        start_program("..\\data-logger\\bin\\data-logger-sim.exe --tags 500 --for 90", true, sim),
        "start the simulator");
    net_sleep(1000);
    std::string run = std::string(LOGGER) + "run " + FILE_NAME;
    check(start_program(run, true, log), "start the logger");
    net_sleep(500);
    check(start_program("bin\\relay.exe " + std::string(FILE_NAME) + " --port " +
                            std::to_string(RELAY_PORT),
                        true, relay),
          "start the relay");

    ScreenData screens[2];
    screen_init(screens[0], "127.0.0.1", DIRECT_PORT);
    screen_init(screens[1], "127.0.0.1", RELAY_PORT);
    Seen seen;
    int64_t end_ms = plc_monotonic_ms() + TOGETHER_MS;
    int64_t direct_ms = 0;
    while (plc_monotonic_ms() < end_ms)
    {
        std::vector<ScreenEventKind> events;
        screen_tick(screens[0], 1 << 20, events);
        for (ScreenEventKind event : events)
        {
            direct_ms = event == ScreenEventKind::UPDATE ? plc_monotonic_ms() : direct_ms;
            seen.lists += event == ScreenEventKind::LIST ? 1 : 0;
        }
        events.clear();
        screen_tick(screens[1], 1 << 20, events);
        bool same_round = plc_monotonic_ms() - direct_ms < SAME_ROUND_MS;
        if (same_round &&
            std::find(events.begin(), events.end(), ScreenEventKind::UPDATE) != events.end())
        {
            compare(screens[0], screens[1], seen);
        }
        net_sleep(1);
    }
    log_output(
        "%d rounds compared, %d lists; values good %d, not good %d; alarms %d; PLCs away %d",
        seen.compared, seen.lists, seen.good, seen.bad, seen.alarms, seen.down);
    if (seen.different > 0)
    {
        log_error("%d rounds differ: %s", seen.different, seen.first.c_str());
    }
    check(seen.compared > 30, "most rounds reached both");
    check(seen.different == 0, "both screens are told the same");
    check(seen.good > 0 && seen.bad > 0 && seen.alarms > 0 && seen.down > 0,
          "and there was something of everything");

    std::map<std::string, std::string> before = told(screens[1]);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, log.process.dwProcessId);
    int64_t took_ms = wait_until(screens[1], false, OFF_MOST_MS);
    log_output("stopped: nothing is live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "the logger stopped: the relay says that nothing is live");
    check(screens[1].live && !before.empty() && screens[1].values.size() > 500,
          "but it is still there, with the values");
    stop(log);

    log = Started();
    check(start_program(run, true, log), "start the logger again");
    took_ms = wait_until(screens[1], true, OFF_MOST_MS);
    log_output("started again: live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "and the relay goes on by itself");
    net_sleep(1000);

    TerminateProcess(log.process.hProcess, 1);
    took_ms = wait_until(screens[1], false, OFF_MOST_MS);
    log_output("killed: nothing is live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "the logger was killed: the relay says that nothing is live");
    stop(log);

    screen_close(screens[0]);
    screen_close(screens[1]);
    stop(relay);
    TerminateProcess(sim.process.hProcess, 0);
    stop(sim);
    timeEndPeriod(1);
    log_output("%d checks, %d failed", checks, failures);
    return failures == 0 ? 0 : 1;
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

static bool logger(const std::string& arguments)
{
    Started started;
    DWORD code = 1;
    if (start_program(LOGGER + arguments, true, started))
    {
        read_output(started);
        WaitForSingleObject(started.process.hProcess, INFINITE);
        GetExitCodeProcess(started.process.hProcess, &code);
        end_program(started);
    }
    return code == 0;
}

static bool make_file()
{
    std::string file = FILE_NAME;
    for (const char* tail : { "", "-wal", "-shm", ".log" })
    {
        DeleteFileA((file + tail).c_str());
    }
    FILE* out = nullptr;
    fopen_s(&out, "obj\\both-tags.txt", "wb");
    for (int i = 0; out != nullptr && i < 500; i++)
    {
        fprintf(out, "Tag_%05d\n", i);
    }
    bool ok = out != nullptr && fclose(out) == 0 && logger("create " + file);
    const char* plcs[] = { "line", "pumps", "texts", "analog", "away", "download" };
    for (int i = 0; i < 6; i++)
    {
        std::string plc = plcs[i];
        ok = ok && logger("add-plc " + file + " " + plc + " 127.0.8." + std::to_string(i + 1)) &&
             logger("add-group " + file + " " + plc + " all 1000");
    }
    const char* tags[] = { "pumps all Pump1",     "pumps all Pumps",   "texts all Operator",
                           "texts all Long",      "texts all Never",   "analog all Temperature",
                           "analog all Jammed",   "analog all Drift",  "analog all Faults",
                           "analog all NotThere", "away all Counter",  "download all A",
                           "download all B",      "download all Spare" };
    for (const char* tag : tags)
    {
        ok = ok && logger("add-tag " + file + " " + tag);
    }
    return ok && logger("add-tags " + file + " line all obj\\both-tags.txt") &&
           logger("add-alarm " + file +
                  " analog Temperature above 80 --title Hot --severity high") &&
           logger("add-alarm " + file + " analog Jammed true") &&
           logger("add-alarm " + file + " analog Faults[2].3 true") &&
           logger("serve " + file + " " + std::to_string(DIRECT_PORT)) &&
           logger("save-live " + file + " 1");
}

// Everything that a screen was told, by name, as the two lists need not have the same order.
static std::map<std::string, std::string> told(const ScreenData& screen)
{
    std::map<std::string, std::string> all;
    const FeedList& list = screen.list;
    for (size_t i = 0; i < screen.values.size(); i++)
    {
        const FeedTag& tag = list.tags[i];
        const ScreenValue& value = screen.values[i];
        std::string text = std::to_string((int)tag.type) + " " + std::to_string(value.status);
        // What held before is kept by both, but is only promised while it is good.
        if (value.status == 1)
        {
            text +=
                " " + (tag.type == FeedType::TEXT ? screen.texts[i] : std::to_string(value.bits));
        }
        all[list.plcs[tag.plc] + " " + tag.name] = text;
    }
    for (const FeedActive& active : screen.active)
    {
        const FeedAlarm& alarm = list.alarms[active.alarm];
        all["alarm " + list.plcs[alarm.plc] + " " + alarm.name] =
            alarm.title + "/" + list.severities[alarm.severity].name + "/" +
            std::to_string(active.began_ms);
    }
    for (size_t i = 0; i < screen.plcs.size(); i++)
    {
        const FeedPlcState& plc = screen.plcs[i];
        all["plc " + list.plcs[i]] = std::to_string(plc.state) + " " + std::to_string(plc.mode);
    }
    return all;
}

static void compare(const ScreenData& direct, const ScreenData& relay, Seen& seen)
{
    std::map<std::string, std::string> a = told(direct);
    std::map<std::string, std::string> b = told(relay);
    seen.compared++;
    seen.alarms += (int)relay.active.size();
    int good = good_values(relay);
    seen.good += good;
    seen.bad += (int)relay.values.size() - good;
    for (const FeedPlcState& plc : relay.plcs)
    {
        seen.down += plc.state != (uint8_t)BulkState::READING ? 1 : 0;
    }
    if (a == b)
    {
        return;
    }
    seen.different++;
    for (const auto& [name, text] : a)
    {
        auto other = b.find(name);
        if (seen.first.empty() && (other == b.end() || other->second != text))
        {
            seen.first = "round " + std::to_string(seen.compared) + ", " + name + ": direct '" +
                         text + "', relay '" + (other == b.end() ? "nothing" : other->second) +
                         "'";
        }
    }
    if (seen.first.empty())
    {
        seen.first = "the relay has more";
    }
}

static int good_values(const ScreenData& screen)
{
    int good = 0;
    for (const ScreenValue& value : screen.values)
    {
        good += value.status == 1 ? 1 : 0;
    }
    return good;
}

// Until values are good, or none is. How long that took, or -1.
static int64_t wait_until(ScreenData& screen, bool good, int most_ms)
{
    int64_t from_ms = plc_monotonic_ms();
    while (plc_monotonic_ms() - from_ms < most_ms)
    {
        std::vector<ScreenEventKind> events;
        screen_tick(screen, 1 << 20, events);
        if (screen.live && !screen.values.empty() && (good_values(screen) > 0) == good)
        {
            return plc_monotonic_ms() - from_ms;
        }
        net_sleep(1);
    }
    return -1;
}

static void stop(Started& started)
{
    CloseHandle(started.input);
    started.input = nullptr;
    read_output(started);
    end_program(started);
}
