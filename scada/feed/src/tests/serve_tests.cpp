// serve-tests.exe: the real programs, from simulated PLCs through the data logger to a screen on
// its port. The screen must get a round every second, with something of everything in it, and hold
// in the end what the logger's file says. Then the logger is killed, and started again.
//
// Run from scada\feed, with data-logger built. Takes a good minute, for the simulated PLCs to go
// through everything: one goes away, one gets another program.

#include "bench_link.hpp"
#include "bench_tools.hpp"
#include "bulk.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "screen.hpp"

#include "sqlite3.h"

#include <timeapi.h>

#include <algorithm>
#include <map>
#include <stdio.h>
#include <string>
#include <vector>

constexpr int PORT = 47130;
constexpr const char* FILE_NAME = "obj\\serve.datalog";
constexpr const char* TAG_LIST = "obj\\serve-tags.txt";
constexpr const char* LOGGER = "..\\data-logger\\bin\\datalogger.exe ";
constexpr int WATCH_MS = 46000; // the simulator repeats itself every 40 s
constexpr int BETWEEN_ROUNDS_MS = 300;
constexpr int OFF_MOST_MS = 5000;
constexpr int BACK_MOST_MS = 15000;

struct Seen
{
    int updates = 0;
    int lists = 0;
    int good = 0;
    int bad = 0;
    int alarms = 0;
    int down = 0;
    int64_t longest_ms = 0; // between two updates
};

static int checks = 0;
static int failures = 0;

static void check(bool ok, const char* what);
static bool logger(const std::string& arguments);
static bool make_file();
static void watch(ScreenData& screen, int ms, Seen& seen);
static int good_values(const ScreenData& screen);
static int compare_with_file(const ScreenData& screen, std::string& first);
static int64_t wait_until(ScreenData& screen, bool live, int most_ms);
static void stop(Started& started);

int main()
{
    timeBeginPeriod(1);
    Started sim;
    Started log;
    check(make_file(), "make a file");
    check(
        start_program("..\\data-logger\\bin\\data-logger-sim.exe --tags 500 --for 120", true, sim),
        "start the simulator");
    net_sleep(1000);
    std::string run = std::string(LOGGER) + "run " + FILE_NAME;
    check(start_program(run, true, log), "start the logger");

    ScreenData screen;
    screen_init(screen, "127.0.0.1", PORT);
    check(wait_until(screen, true, BACK_MOST_MS) >= 0, "the screen connects");
    Seen seen;
    int64_t from_ms = plc_monotonic_ms();
    watch(screen, WATCH_MS, seen);
    log_output("%d updates, %d lists, at most %lld ms apart; values good %d, not good %d; alarms "
               "%d; PLCs away %d",
               seen.updates, seen.lists, (long long)seen.longest_ms, seen.good, seen.bad,
               seen.alarms, seen.down);
    check(seen.updates >= WATCH_MS / 1000 - 3 && seen.longest_ms < 2500, "a round every second");
    check(seen.good > 0 && seen.bad > 0 && seen.alarms > 0 && seen.down > 0,
          "with something of everything");

    // The values that were good in the last round, against the file after a clean stop. Stopped
    // between two rounds: one that is read as the logger stops goes to the file and not to the
    // screens, and they are told that nothing is live.
    Seen last;
    while (last.updates == 0 && plc_monotonic_ms() - from_ms < WATCH_MS + 3000)
    {
        watch(screen, 5, last);
    }
    net_sleep(BETWEEN_ROUNDS_MS);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, log.process.dwProcessId);
    int64_t took_ms = wait_until(screen, false, OFF_MOST_MS);
    log_output("stopped: not live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "the logger stopped: nothing is live");
    stop(log);
    std::string first;
    int different = compare_with_file(screen, first);
    log_output("%d values differ from the file%s%s", different, different > 0 ? ": " : "",
               first.c_str());
    check(different >= 0 && different <= 5, "the screen and the file say the same");

    log = Started();
    check(start_program(run, true, log), "start the logger again");
    took_ms = wait_until(screen, true, BACK_MOST_MS);
    log_output("started again: live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "and the screen goes on by itself");
    net_sleep(1000);

    TerminateProcess(log.process.hProcess, 1);
    took_ms = wait_until(screen, false, OFF_MOST_MS);
    log_output("killed: not live %lld ms later", (long long)took_ms);
    check(took_ms >= 0, "the logger was killed: nothing is live");
    stop(log);

    screen_close(screen);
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
    fopen_s(&out, TAG_LIST, "wb");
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
    return ok && logger("add-tags " + file + " line all " + TAG_LIST) &&
           logger("add-alarm " + file +
                  " analog Temperature above 80 --title Hot --severity high") &&
           logger("add-alarm " + file + " analog Jammed true") &&
           logger("add-alarm " + file + " analog Faults[2].3 true") &&
           logger("serve " + file + " " + std::to_string(PORT));
}

static void watch(ScreenData& screen, int ms, Seen& seen)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    int64_t last_ms = plc_monotonic_ms();
    while (plc_monotonic_ms() < end_ms)
    {
        std::vector<ScreenEventKind> events;
        screen_tick(screen, 1 << 20, events);
        for (ScreenEventKind event : events)
        {
            seen.lists += event == ScreenEventKind::LIST ? 1 : 0;
            if (event != ScreenEventKind::UPDATE)
            {
                continue;
            }
            int64_t now_ms = plc_monotonic_ms();
            seen.updates++;
            seen.longest_ms = std::max(seen.longest_ms, now_ms - last_ms);
            last_ms = now_ms;
            int good = good_values(screen);
            seen.good += good;
            seen.bad += (int)screen.values.size() - good;
            seen.alarms += (int)screen.active.size();
            for (const FeedPlcState& plc : screen.plcs)
            {
                seen.down += plc.state != (uint8_t)BulkState::READING ? 1 : 0;
            }
        }
        net_sleep(1);
    }
}

// How many good values of the screen the file has otherwise, or -1 when it can't be read.
static int compare_with_file(const ScreenData& screen, std::string& first)
{
    std::map<std::string, std::string> file;
    sqlite3* db = nullptr;
    sqlite3_stmt* statement = nullptr;
    sqlite3_open(FILE_NAME, &db);
    sqlite3_prepare_v2(
        db,
        "SELECT c.name || ' ' || p.name, v.value FROM tag_values_live v JOIN points "
        "p ON p.id = v.point_id JOIN plcs c ON c.id = p.plc_id",
        -1, &statement, nullptr);
    while (sqlite3_step(statement) == SQLITE_ROW)
    {
        std::string& text = file[(const char*)sqlite3_column_text(statement, 0)];
        if (sqlite3_column_type(statement, 1) == SQLITE_FLOAT)
        {
            double number = sqlite3_column_double(statement, 1);
            int64_t bits = 0;
            memcpy(&bits, &number, sizeof(bits));
            text = std::to_string(bits);
        }
        else if (sqlite3_column_type(statement, 1) == SQLITE_INTEGER)
        {
            text = std::to_string(sqlite3_column_int64(statement, 1));
        }
        else if (sqlite3_column_type(statement, 1) == SQLITE_TEXT)
        {
            text = (const char*)sqlite3_column_text(statement, 1);
        }
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    if (file.size() < 500 || screen.values.size() < 500)
    {
        return -1;
    }

    int different = 0;
    for (size_t i = 0; i < screen.values.size(); i++)
    {
        const FeedTag& tag = screen.list.tags[i];
        if (screen.values[i].status != 1)
        {
            continue;
        }
        std::string name = screen.list.plcs[tag.plc] + " " + tag.name;
        std::string text = tag.type == FeedType::TEXT ? std::string(screen.texts[i])
                                                      : std::to_string(screen.values[i].bits);
        auto found = file.find(name);
        if (found == file.end() || found->second != text)
        {
            different++;
            first = first.empty() ? name + ": screen " + text + ", file " +
                                        (found == file.end() ? "nothing" : found->second)
                                  : first;
        }
    }
    return different;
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

// Until the screen shows values as live, or no longer does. How long that took, or -1.
static int64_t wait_until(ScreenData& screen, bool live, int most_ms)
{
    int64_t from_ms = plc_monotonic_ms();
    while (plc_monotonic_ms() - from_ms < most_ms)
    {
        std::vector<ScreenEventKind> events;
        screen_tick(screen, 1 << 20, events);
        if (screen.live == live && (!live || good_values(screen) > 0))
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
