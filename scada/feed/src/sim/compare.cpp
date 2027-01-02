// scada-compare.exe: the two ways to feed screens, measured with the real programs from simulated
// PLCs to pretend screens. docs/scada-service-design.md S5 to S7.
//
//     scada-compare [--design 1|2] [--values n] [--screens n] [--seconds s] [--times n]
//     scada-compare --trouble [--values n]
//     scada-compare --design 1 --save-live 3600 ...  without the live table, for the disk
//     scada-compare --remote <this computer's address> ...
//
// Design 1: the logger has the screens' port. Design 2: the relay reads the logger's file. Run it
// from scada\feed; it starts datalogger, relay, feed-plcs and screen-sim itself, and ends only
// those.

#include "bench_link.hpp"
#include "bench_tools.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "pretend.hpp"

#include "sqlite3.h"

#include <psapi.h>
#include <timeapi.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

constexpr int VALUES_A_PLC = 10000;
constexpr int SETTLE_MS =
    14000; // from the start to the measuring; 11 s of it after the first list
constexpr const char* FOLDER = "obj\\compare\\";

enum class Kill
{
    NOTHING,
    LOGGER,
    RELAY,
};

struct Setup
{
    int design = 1;
    int values = 100000;
    int screens = 5;
    int slow = 0;
    int frozen = 0;
    int seconds = 15;
    Kill kill = Kill::NOTHING;
};

// One program, over the measured time.
struct Spent
{
    int64_t processor_from_us = 0;
    double core_percent = 0.0;
    double memory_mb = 0.0;
};

struct Programs
{
    Started plcs;
    Started logger;
    Started relay;
};

struct Outcome
{
    bool ok = false;
    LinkResult screens;
    Spent plcs;
    Spent logger;
    Spent relay;
    double longest_logger_ms = 0.0;
    double longest_relay_ms = 0.0;
    int64_t skipped = 0;
    int64_t dropped = 0;
    double disk_gb_day = 0.0;
    double wal_mb = 0.0;
    int64_t logged = 0;          // changes in the file
    int64_t not_logged = 0;      // changes that should be there
    double logged_late_ms = 0.0; // the latest, from the change in the PLC to the time in the file
    int64_t killed_us = 0;
    int64_t back_us = 0;
};

static std::string folder;
static std::string address = "127.0.0.1";
static int save_seconds =
    0; // how often design 1 saves how things are now, 0 for what it does by itself
static LinkPipe pipe;

static const char* text_after(int argc, char** argv, const char* name);
static int number_after(int argc, char** argv, const char* name, int otherwise);
static bool run_logger(const std::string& arguments);
static std::string file_name(int design, int values);
static bool make_file(int design, int values);
static bool start_logger(const Setup& setup, Started& logger);
static bool start_relay(const Setup& setup, Started& relay);
static Outcome run(const Setup& setup);
static bool conduct(const Setup& setup, Programs& programs, Outcome& outcome, int64_t& from_us,
                    int64_t& to_us);
static void measure_begin(Programs& programs, Outcome& outcome, uint64_t& written);
static void measure_end(Programs& programs, Outcome& outcome, uint64_t written, int64_t us);
static uint64_t bytes_written(HANDLE process);
static void take_costs(const std::string& text, double& longest_ms, Outcome& outcome);
static void stop_programs(const Setup& setup, Programs& programs, Outcome& outcome);
static void check_logging(const Setup& setup, int64_t from_us, int64_t to_us, Outcome& outcome);
static void print_header();
static void print(const Setup& setup, const Outcome& outcome);
static void run_trouble(int values);

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    folder = std::string(path).substr(0, std::string(path).find_last_of('\\') + 1);
    const char* remote = text_after(argc, argv, "--remote");
    address = remote != nullptr ? remote : "127.0.0.1";
    timeBeginPeriod(1);
    tools_start();
    CreateDirectoryA("obj", nullptr);
    CreateDirectoryA(FOLDER, nullptr);

    int listener = net_listen(address.c_str(), LINK_PORT);
    Started screens;
    bool ok = listener >= 0;
    if (ok && remote == nullptr)
    {
        ok = start_program("\"" + folder + "screen-sim.exe\" --wait 127.0.0.1 --once", false,
                           screens);
    }
    if (ok && remote != nullptr)
    {
        log_output("On the other computer: screen-sim --wait %s", remote);
    }
    pipe.sock = ok ? accept_screens(listener, remote != nullptr ? 600000 : 10000) : -1;
    if (pipe.sock < 0)
    {
        log_error("no screens: %s", net_error());
        return 1;
    }

    bool trouble = argc > 1 && strcmp(argv[1], "--trouble") == 0;
    int only_design = number_after(argc, argv, "--design", 0);
    int only_values = number_after(argc, argv, "--values", 0);
    int only_screens = number_after(argc, argv, "--screens", 0);
    int seconds = number_after(argc, argv, "--seconds", 15);
    int times = number_after(argc, argv, "--times", 1);
    save_seconds = number_after(argc, argv, "--save-live", 0);
    if (trouble)
    {
        run_trouble(only_values > 0 ? only_values : 100000);
    }
    else
    {
        print_header();
        for (int values : { 20000, 50000, 100000, 300000 })
        {
            for (int count : { 5, 20, 50 })
            {
                for (int design = 1; design <= 2; design++)
                {
                    bool wanted = (only_design == 0 || design == only_design) &&
                                  (only_values == 0 || values == only_values) &&
                                  (only_screens == 0 || count == only_screens);
                    for (int i = 0; wanted && i < times; i++)
                    {
                        Setup setup;
                        setup.design = design;
                        setup.values = values;
                        setup.screens = count;
                        setup.seconds = seconds;
                        print(setup, run(setup));
                    }
                }
            }
        }
    }

    MessageBytes goodbye;
    link_begin(goodbye, LinkKind::GOODBYE);
    message_end(goodbye);
    net_send(pipe.sock, goodbye.data(), (int)goodbye.size());
    if (screens.process.hProcess != nullptr)
    {
        end_program(screens);
    }
    net_close(pipe.sock);
    net_close(listener);
    timeEndPeriod(1);
    return 0;
}

static const char* text_after(int argc, char** argv, const char* name)
{
    for (int i = 1; i + 1 < argc; i++)
    {
        if (strcmp(argv[i], name) == 0)
        {
            return argv[i + 1];
        }
    }
    return nullptr;
}

static int number_after(int argc, char** argv, const char* name, int otherwise)
{
    const char* text = text_after(argc, argv, name);
    return text != nullptr ? std::max(atoi(text), 0) : otherwise;
}

// ---------------------------------------------------------------------------
//  The logger's file and the programs.
// ---------------------------------------------------------------------------

static bool run_logger(const std::string& arguments)
{
    Started started;
    std::string command =
        "\"" + folder + "..\\..\\data-logger\\bin\\datalogger.exe\" " + arguments;
    if (!start_program(command, true, started))
    {
        log_error("can't start datalogger.exe");
        return false;
    }
    read_output(started);
    WaitForSingleObject(started.process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(started.process.hProcess, &code);
    end_program(started);
    return code == 0;
}

static std::string file_name(int design, int values)
{
    return std::string(FOLDER) + "design" + std::to_string(design) + "-" + std::to_string(values) +
           ".datalog";
}

static bool make_file(int design, int values)
{
    std::string file = file_name(design, values);
    for (const char* tail : { "", "-wal", "-shm", ".log", ".lock" })
    {
        DeleteFileA((file + tail).c_str());
    }
    int plcs = std::max(values / VALUES_A_PLC, 1);
    std::string list = std::string(FOLDER) + "tags.txt";
    FILE* out = nullptr;
    fopen_s(&out, list.c_str(), "wb");
    for (int i = 0; out != nullptr && i < values / plcs; i++)
    {
        fprintf(out, "%s%d\n", STAMP_NAME, i);
    }
    bool ok = out != nullptr && fclose(out) == 0 && run_logger("create " + file);
    for (int i = 1; ok && i <= plcs; i++)
    {
        std::string name = "p" + std::to_string(i);
        ok = run_logger("add-plc " + file + " " + name + " 127.0.10." + std::to_string(i)) &&
             run_logger("add-group " + file + " " + name + " n 1000") &&
             run_logger("add-tags " + file + " " + name + " n " + list);
    }
    if (design == 2)
    {
        return ok && run_logger("save-live " + file + " 1");
    }
    return ok &&
           run_logger("serve " + file + " " + std::to_string(FEED_PORT) + " --address " +
                      address) &&
           (save_seconds == 0 ||
            run_logger("save-live " + file + " " + std::to_string(save_seconds)));
}

static bool start_logger(const Setup& setup, Started& logger)
{
    return start_program("\"" + folder + "..\\..\\data-logger\\bin\\datalogger.exe\" run " +
                             file_name(setup.design, setup.values),
                         true, logger);
}

static bool start_relay(const Setup& setup, Started& relay)
{
    return start_program("\"" + folder + "..\\..\\relay\\bin\\relay.exe\" " +
                             file_name(setup.design, setup.values) + " --address " + address,
                         true, relay);
}

static Outcome run(const Setup& setup)
{
    Outcome outcome;
    Programs programs;
    int plcs = std::max(setup.values / VALUES_A_PLC, 1);
    if (!make_file(setup.design, setup.values) ||
        !start_program("\"" + folder + "feed-plcs.exe\" --plcs " + std::to_string(plcs) +
                           " --tags " + std::to_string(setup.values / plcs),
                       true, programs.plcs))
    {
        log_error("can't get ready");
        return outcome;
    }
    net_sleep(1000 + setup.values / 200); // it has to make its tags first
    bool started = start_logger(setup, programs.logger);
    net_sleep(1000);
    started = started && (setup.design == 1 || start_relay(setup, programs.relay));
    net_sleep(SETTLE_MS);

    int64_t from_us = 0;
    int64_t to_us = 0;
    outcome.ok = started && conduct(setup, programs, outcome, from_us, to_us);
    stop_programs(setup, programs, outcome);
    if (outcome.ok)
    {
        check_logging(setup, from_us, to_us, outcome);
    }
    return outcome;
}

// ---------------------------------------------------------------------------
//  One test.
// ---------------------------------------------------------------------------

// Gives the order and waits for the result, telling the time as often as it is asked. The costs
// are taken over the time that the screens measure, give or take their first update.
static bool conduct(const Setup& setup, Programs& programs, Outcome& outcome, int64_t& from_us,
                    int64_t& to_us)
{
    LinkRun order;
    order.port = FEED_PORT;
    order.screens = (uint32_t)setup.screens;
    order.slow = (uint32_t)setup.slow;
    order.frozen = (uint32_t)setup.frozen;
    order.seconds = (uint32_t)setup.seconds;
    MessageBytes message;
    link_begin(message, LinkKind::RUN);
    link_put_run(message, order);
    message_end(message);
    net_send(pipe.sock, message.data(), (int)message.size());

    uint64_t written = 0;
    int64_t give_up_ms = plc_monotonic_ms() + (setup.seconds + 40) * 1000LL;
    int64_t begin_ms = plc_monotonic_ms() + 1500; // the screens have connected by then
    int64_t end_ms = begin_ms + (setup.seconds - 2) * 1000LL;
    int64_t kill_ms = setup.kill != Kill::NOTHING ? begin_ms + 4000 : INT64_MAX;
    int64_t back_ms = INT64_MAX;
    while (plc_monotonic_ms() < give_up_ms)
    {
        int64_t now_ms = plc_monotonic_ms();
        if (from_us == 0 && now_ms >= begin_ms)
        {
            from_us = link_now_us();
            measure_begin(programs, outcome, written);
        }
        if (to_us == 0 && now_ms >= end_ms)
        {
            to_us = link_now_us();
            measure_end(programs, outcome, written, to_us - from_us);
        }
        Started& victim = setup.kill == Kill::RELAY ? programs.relay : programs.logger;
        if (now_ms >= kill_ms)
        {
            kill_ms = INT64_MAX;
            back_ms = now_ms + 8000;
            outcome.killed_us = link_now_us();
            TerminateProcess(victim.process.hProcess, 1);
            end_program(victim);
        }
        if (now_ms >= back_ms)
        {
            back_ms = INT64_MAX;
            outcome.back_us = link_now_us();
            bool ok = setup.kill == Kill::RELAY ? start_relay(setup, victim)
                                                : start_logger(setup, victim);
            if (!ok)
            {
                return false;
            }
        }

        net_wait(&pipe.sock, 1, 20);
        int got = link_receive(pipe, message);
        if (got < 0)
        {
            break;
        }
        if (got == 0)
        {
            continue;
        }
        MessageReader reader = { .data = message.data(),
                                 .size = message.size(),
                                 .at = MESSAGE_HEADER };
        if (message[4] == (uint8_t)LinkKind::CLOCK_ASK)
        {
            uint64_t asked = message_take_u64(reader);
            link_begin(message, LinkKind::CLOCK_TELL);
            message_put_u64(message, asked);
            message_put_u64(message, (uint64_t)link_now_us());
            message_end(message);
            net_send(pipe.sock, message.data(), (int)message.size());
            continue;
        }
        return link_take_result(reader, outcome.screens);
    }
    log_error("screen-sim did not answer");
    return false;
}

static void measure_begin(Programs& programs, Outcome& outcome, uint64_t& written)
{
    outcome.plcs.processor_from_us = processor_us(programs.plcs.process.hProcess);
    outcome.logger.processor_from_us = processor_us(programs.logger.process.hProcess);
    outcome.relay.processor_from_us = processor_us(programs.relay.process.hProcess);
    written = bytes_written(programs.logger.process.hProcess);
}

static void measure_end(Programs& programs, Outcome& outcome, uint64_t written, int64_t us)
{
    Started* started[] = { &programs.plcs, &programs.logger, &programs.relay };
    Spent* spent[] = { &outcome.plcs, &outcome.logger, &outcome.relay };
    for (int i = 0; i < 3; i++)
    {
        HANDLE process = started[i]->process.hProcess;
        PROCESS_MEMORY_COUNTERS memory = {};
        GetProcessMemoryInfo(process, &memory, sizeof(memory));
        spent[i]->memory_mb = (double)memory.PeakWorkingSetSize / 1048576.0;
        spent[i]->core_percent =
            (double)(processor_us(process) - spent[i]->processor_from_us) * 100.0 / (double)us;
    }
    uint64_t now = bytes_written(programs.logger.process.hProcess);
    outcome.disk_gb_day = (double)(now - written) * 86400e6 / (double)us / 1e9;
}

static uint64_t bytes_written(HANDLE process)
{
    IO_COUNTERS counters = {};
    GetProcessIoCounters(process, &counters);
    return counters.WriteTransferCount;
}

static void take_costs(const std::string& text, double& longest_ms, Outcome& outcome)
{
    size_t at = text.find("longest_us ");
    long long longest = 0;
    long long skipped = 0;
    long long dropped = 0;
    if (at != std::string::npos &&
        sscanf(text.c_str() + at, "longest_us %lld skipped %lld dropped %lld", &longest, &skipped,
               &dropped) == 3)
    {
        longest_ms = (double)longest / 1000.0;
        outcome.skipped += skipped;
        outcome.dropped += dropped;
    }
}

static void stop_programs(const Setup& setup, Programs& programs, Outcome& outcome)
{
    WIN32_FILE_ATTRIBUTE_DATA wal = {};
    GetFileAttributesExA((file_name(setup.design, setup.values) + "-wal").c_str(),
                         GetFileExInfoStandard, &wal);
    outcome.wal_mb = (double)wal.nFileSizeLow / 1048576.0;
    if (programs.relay.process.hProcess != nullptr)
    {
        CloseHandle(programs.relay.input);
        programs.relay.input = nullptr;
        take_costs(read_output(programs.relay), outcome.longest_relay_ms, outcome);
        end_program(programs.relay);
    }
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, programs.logger.process.dwProcessId);
    take_costs(read_output(programs.logger), outcome.longest_logger_ms, outcome);
    end_program(programs.logger);
    CloseHandle(programs.plcs.input);
    programs.plcs.input = nullptr;
    end_program(programs.plcs);
}

// Every value changes each ten seconds, so a longer step in the file is a change that is missing.
// What a kill left out is marked as a gap there, and does not count.
static void check_logging(const Setup& setup, int64_t from_us, int64_t to_us, Outcome& outcome)
{
    sqlite3* db = nullptr;
    sqlite3_open_v2(file_name(setup.design, setup.values).c_str(), &db, SQLITE_OPEN_READWRITE,
                    nullptr);
    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(
        db,
        "SELECT COUNT(*), SUM(was = 1 AND value - before > 15000000), "
        "MAX(CASE WHEN value BETWEEN ?1 AND ?2 AND was = 1 THEN t - value / 1000 END) FROM ("
        "SELECT t, value, status, LAG(value) OVER w AS before, LAG(status) OVER w AS was "
        "FROM tag_values WINDOW w AS (PARTITION BY point_id ORDER BY t)) WHERE status = 1",
        -1, &statement, nullptr);
    sqlite3_bind_int64(statement, 1, from_us);
    sqlite3_bind_int64(statement, 2, to_us);
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        outcome.logged = sqlite3_column_int64(statement, 0);
        outcome.not_logged = sqlite3_column_int64(statement, 1);
        outcome.logged_late_ms = sqlite3_column_double(statement, 2);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
}

// ---------------------------------------------------------------------------
//  Results.
// ---------------------------------------------------------------------------

static void print_header()
{
    log_output(
        "core in %% of one, memory in MB, times in ms. fresh: age of an update's newest value");
    log_output("d  values scr | logger: core  mem  pass | relay: core  mem  pass | fresh   99%% | "
               "delay   99%%  worst | skip wrong lost | unlogged  late | GB/day  wal | plcs  scr "
               "core pass");
}

static void print(const Setup& setup, const Outcome& outcome)
{
    if (!outcome.ok)
    {
        log_output("%d %7d %3d | failed", setup.design, setup.values, setup.screens);
        return;
    }
    const LinkResult& screens = outcome.screens;
    log_output("%d %7d %3d | %12.1f %4.0f %5.1f | %11.1f %4.0f %5.1f | %5.1f %5.1f | %5.0f %5.0f "
               "%6.0f | %4lld %5lld %4lld | %8lld %5.0f | %6.0f %4.0f | %4.1f %8.1f %4.0f",
               setup.design, setup.values, setup.screens, outcome.logger.core_percent,
               outcome.logger.memory_mb, outcome.longest_logger_ms, outcome.relay.core_percent,
               outcome.relay.memory_mb, outcome.longest_relay_ms, screens.fresh_usual_us / 1000.0,
               screens.fresh_most_us / 1000.0, screens.delay_usual_us / 1000.0,
               screens.delay_most_us / 1000.0, screens.delay_worst_us / 1000.0,
               (long long)outcome.skipped, (long long)screens.wrong, (long long)screens.lost,
               (long long)outcome.not_logged, outcome.logged_late_ms, outcome.disk_gb_day,
               outcome.wal_mb, outcome.plcs.core_percent,
               screens.processor_us / 10000.0 / setup.seconds, screens.longest_us / 1000.0);
}

static void run_trouble(int values)
{
    for (int design = 1; design <= 2; design++)
    {
        Setup setup;
        setup.design = design;
        setup.values = values;
        setup.screens = 20;
        setup.slow = 1;
        setup.frozen = 1;
        setup.seconds = 25;
        log_output("design %d, a slow and a frozen screen beside 20:", design);
        Outcome outcome = run(setup);
        print_header();
        print(setup, outcome);
        log_output("   the slow one got %lld updates, %lld screens were dropped",
                   (long long)outcome.screens.slow_updates, (long long)outcome.dropped);
    }
    const struct
    {
        int design;
        Kill kill;
        const char* what;
    } CASES[] = { { 1, Kill::LOGGER, "design 1, the logger killed" },
                  { 2, Kill::LOGGER, "design 2, the logger killed" },
                  { 2, Kill::RELAY, "design 2, the relay killed" } };
    for (const auto& one : CASES)
    {
        Setup setup;
        setup.design = one.design;
        setup.values = values;
        setup.screens = 20;
        setup.seconds = 30;
        setup.kill = one.kill;
        Outcome outcome = run(setup);
        const LinkResult& screens = outcome.screens;
        log_output("%s, and started again 8 s later: %s", one.what, outcome.ok ? "" : "FAILED");
        log_output("   changes missing in the history, gap of the kill aside: %lld of %lld",
                   (long long)outcome.not_logged, (long long)outcome.logged);
        log_output(
            "   longest without an update %.1f s, connections lost or silent %lld, wrong %lld, "
            "delay worst %.0f ms",
            screens.gap_us / 1e6, (long long)screens.lost, (long long)screens.wrong,
            screens.delay_worst_us / 1000.0);
        if (screens.off_from_us > 0)
        {
            log_output("   every value shown as not live %.1f s after the kill; good again %.1f s "
                       "after the start",
                       (screens.off_from_us - outcome.killed_us) / 1e6,
                       (screens.off_to_us - outcome.back_us) / 1e6);
        }
        else
        {
            log_output("   right again about %.1f s after the start",
                       screens.gap_us / 1e6 - (outcome.back_us - outcome.killed_us) / 1e6);
        }
    }
}
