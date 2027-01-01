// feed-bench.exe: measures a service with many screens. Runs on the computer under test.
//
//     feed-bench [--seconds s] [--screens n --values n [--network MB-a-second]]
//     feed-bench --remote <this computer's address> ...
//
// It starts feed-stand-in beside it and, without --remote, screen-sim too, both on 127.0.0.1. With
// --remote, screen-sim --wait <address> runs on another computer: start it there once. This
// computer's firewall must let in ports 47110 and 47111.

#include "bench_link.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <intrin.h>
#include <psapi.h>
#include <timeapi.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string>

constexpr int SCREEN_STEPS[] = { 5, 20, 50 };
constexpr int VALUE_STEPS[] = { 20000, 50000, 100000, 300000 };
constexpr int GIGABIT = 112; // MB a second that is left of it for data
constexpr int REMOTE_WAIT_MS = 600000;
constexpr int STOP_MS = 5000;

struct Started
{
    PROCESS_INFORMATION process = {};
    HANDLE input = nullptr; // closing it is how the stand-in is told to stop
    HANDLE output = nullptr;
};

struct Cost
{
    int64_t processor_us = 0;
    int64_t memory = 0;
    int64_t longest_us = 0;
    int64_t skipped = 0;
    int64_t dropped = 0;
    int update_bytes = 0;
    int list_bytes = 0;
    int64_t list_us = 0; // to pack it
};

static std::string folder;
static std::string service_address = "127.0.0.1";
static bool failed = false;
static double cycles_per_us = 1.0;

static int number_after(int argc, char** argv, const char* name, int otherwise);
static const char* text_after(int argc, char** argv, const char* name);
static bool start_program(const std::string& command, bool pipes, Started& started);
static bool start_service(int values, Started& started);
static Cost stop_service(Started& started);
static void end_program(Started& started);
static int64_t processor_us(HANDLE process);
static int accept_screens(int listener, int wait_ms);
static bool order(LinkPipe& pipe, const LinkRun& run, HANDLE service, int64_t& service_us,
                  LinkResult& result);
static void measure(LinkPipe& pipe, int screens, int values, int seconds, int slow, int frozen,
                    int network);
static void measure_restart(LinkPipe& pipe, int screens, int values);

int main(int argc, char** argv)
{
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    folder = std::string(path).substr(0, std::string(path).find_last_of('\\') + 1);
    const char* remote = text_after(argc, argv, "--remote");
    service_address = remote != nullptr ? remote : "127.0.0.1";
    int seconds = std::max(number_after(argc, argv, "--seconds", 6), 2);
    int only_screens = number_after(argc, argv, "--screens", 0);
    int only_values = number_after(argc, argv, "--values", 0);
    timeBeginPeriod(1);
    int64_t before_us = link_now_us();
    uint64_t before = __rdtsc();
    net_sleep(200);
    cycles_per_us = (double)(__rdtsc() - before) / (double)(link_now_us() - before_us);

    int listener = net_listen(service_address.c_str(), LINK_PORT);
    if (listener < 0)
    {
        log_error("%s", net_error());
        return 1;
    }
    Started screens;
    if (remote == nullptr &&
        !start_program("\"" + folder + "screen-sim.exe\" --wait 127.0.0.1 --once", false, screens))
    {
        log_error("can't start screen-sim.exe");
        return 1;
    }
    if (remote != nullptr)
    {
        log_output("On the other computer: screen-sim --wait %s", remote);
    }
    LinkPipe pipe;
    pipe.sock = accept_screens(listener, remote != nullptr ? REMOTE_WAIT_MS : 10000);
    if (pipe.sock < 0)
    {
        log_error("no screen-sim came");
        return 1;
    }

    log_output(
        "A tenth of the values changes every second. Service: processor in %% of one core.");
    log_output("%7s %7s | %6s %7s %8s %8s %7s | %8s %8s %8s | %8s %7s | %5s %5s", "screens",
               "values", "cpu %", "MB", "pass ms", "MB/s", "skipped", "delay ms", "99% ms",
               "worst", "begin ms", "list MB", "wrong", "lost");
    if (only_screens > 0 || only_values > 0)
    {
        measure(pipe, std::max(only_screens, 1), std::max(only_values, 10), seconds, 0, 0,
                number_after(argc, argv, "--network", 0));
    }
    else
    {
        for (int values : VALUE_STEPS)
        {
            for (int count : SCREEN_STEPS)
            {
                measure(pipe, count, values, seconds, 0, 0, 0);
            }
        }
        log_output("One slow and one frozen screen beside them, for 25 s:");
        measure(pipe, 20, 100000, 25, 1, 1, 0);
        log_output("All screens together over a pretend gigabit, %d MB a second:", GIGABIT);
        measure(pipe, 50, 100000, 15, 0, 0, GIGABIT);
        measure(pipe, 50, 300000, 15, 0, 0, GIGABIT);
        measure_restart(pipe, 20, 100000);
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
    return failed ? 1 : 0;
}

static int number_after(int argc, char** argv, const char* name, int otherwise)
{
    const char* text = text_after(argc, argv, name);
    return text != nullptr ? std::max(atoi(text), 0) : otherwise;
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

// ---------------------------------------------------------------------------
//  The programs beside this one. Each is ended by its own handle.
// ---------------------------------------------------------------------------

static bool start_program(const std::string& command, bool pipes, Started& started)
{
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    HANDLE their_input = nullptr;
    HANDLE their_output = nullptr;
    if (pipes)
    {
        SECURITY_ATTRIBUTES inherit = { sizeof(inherit), nullptr, TRUE };
        CreatePipe(&their_input, &started.input, &inherit, 0);
        CreatePipe(&started.output, &their_output, &inherit, 0);
        SetHandleInformation(started.input, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(started.output, HANDLE_FLAG_INHERIT, 0);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = their_input;
        startup.hStdOutput = their_output;
        startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    std::string line = command;
    BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, pipes ? TRUE : FALSE, 0,
                             nullptr, nullptr, &startup, &started.process);
    if (pipes)
    {
        CloseHandle(their_input);
        CloseHandle(their_output);
    }
    return ok != FALSE;
}

static bool start_service(int values, Started& started)
{
    std::string command = "\"" + folder + "feed-stand-in.exe\" --values " +
                          std::to_string(values) + " --address " + service_address;
    return start_program(command, true, started);
}

static Cost stop_service(Started& started)
{
    Cost cost;
    PROCESS_MEMORY_COUNTERS memory = {};
    GetProcessMemoryInfo(started.process.hProcess, &memory, sizeof(memory));
    cost.memory = (int64_t)memory.PeakWorkingSetSize;
    CloseHandle(started.input);
    started.input = nullptr;

    char text[1024] = {};
    DWORD size = 0;
    DWORD total = 0;
    while (total < sizeof(text) - 1 &&
           ReadFile(started.output, text + total, (DWORD)(sizeof(text) - 1 - total), &size,
                    nullptr) &&
           size > 0)
    {
        total += size;
    }
    long long longest = 0;
    long long skipped = 0;
    long long dropped = 0;
    long long ignored = 0;
    long long list_us = 0;
    if (sscanf(text,
               "longest_us %lld skipped %lld dropped %lld bytes %lld updates %lld sent %lld "
               "update_bytes %d list_bytes %d list_us %lld",
               &longest, &skipped, &dropped, &ignored, &ignored, &ignored, &cost.update_bytes,
               &cost.list_bytes, &list_us) != 9)
    {
        log_error("the service did not say what it cost");
        failed = true;
    }
    cost.longest_us = longest;
    cost.skipped = skipped;
    cost.dropped = dropped;
    cost.list_us = list_us;
    end_program(started);
    return cost;
}

static void end_program(Started& started)
{
    if (WaitForSingleObject(started.process.hProcess, STOP_MS) != WAIT_OBJECT_0)
    {
        TerminateProcess(started.process.hProcess, 1);
    }
    CloseHandle(started.process.hProcess);
    CloseHandle(started.process.hThread);
    if (started.input != nullptr)
    {
        CloseHandle(started.input);
    }
    if (started.output != nullptr)
    {
        CloseHandle(started.output);
    }
    started = Started();
}

// Counted in cycles: GetProcessTimes counts whole ticks of 16 ms, and misses what is shorter.
static int64_t processor_us(HANDLE process)
{
    ULONG64 cycles = 0;
    QueryProcessCycleTime(process, &cycles);
    return (int64_t)((double)cycles / cycles_per_us);
}

// ---------------------------------------------------------------------------
//  The tests.
// ---------------------------------------------------------------------------

static int accept_screens(int listener, int wait_ms)
{
    int64_t end_ms = plc_monotonic_ms() + wait_ms;
    int sock = -1;
    while (sock < 0 && plc_monotonic_ms() < end_ms)
    {
        net_wait(&listener, 1, 200);
        sock = net_accept(listener);
    }
    return sock;
}

// Gives the order, tells the time as often as it is asked, and waits for what comes back.
// service_us is the service's processor time a second, from a second after the start of it.
static bool order(LinkPipe& pipe, const LinkRun& run, HANDLE service, int64_t& service_us,
                  LinkResult& result)
{
    MessageBytes message;
    link_begin(message, LinkKind::RUN);
    link_put_run(message, run);
    message_end(message);
    net_send(pipe.sock, message.data(), (int)message.size());

    int64_t start_ms = plc_monotonic_ms();
    int64_t give_up_ms = start_ms + (run.seconds + 40) * 1000LL;
    int64_t from_ms = 0;
    int64_t from_us = 0;
    while (plc_monotonic_ms() < give_up_ms)
    {
        net_wait(&pipe.sock, 1, 50);
        if (from_ms == 0 && plc_monotonic_ms() - start_ms > 1500)
        {
            from_ms = plc_monotonic_ms();
            from_us = processor_us(service);
        }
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
        if (message[4] == (uint8_t)LinkKind::RESULT && link_take_result(reader, result))
        {
            int64_t passed_ms = plc_monotonic_ms() - from_ms;
            service_us = from_ms > 0 && passed_ms > 0
                             ? (processor_us(service) - from_us) * 1000 / passed_ms
                             : 0;
            return true;
        }
        break;
    }
    log_error("screen-sim did not answer");
    failed = true;
    return false;
}

static void measure(LinkPipe& pipe, int screens, int values, int seconds, int slow, int frozen,
                    int network)
{
    Started service;
    if (!start_service(values, service))
    {
        log_error("can't start feed-stand-in.exe");
        failed = true;
        return;
    }
    net_sleep(500);
    LinkRun run;
    run.port = FEED_PORT;
    run.screens = (uint32_t)screens;
    run.slow = (uint32_t)slow;
    run.frozen = (uint32_t)frozen;
    run.seconds = (uint32_t)seconds;
    run.network = (uint32_t)network;
    LinkResult result;
    int64_t service_us = 0;
    bool ok = order(pipe, run, service.process.hProcess, service_us, result);
    Cost cost = stop_service(service);
    if (!ok)
    {
        return;
    }
    log_output(
        "%7d %7d | %6.2f %7.1f %8.2f %8.1f %7lld | %8.2f %8.2f %8.2f | %8.0f %7.1f | %5lld %5lld",
        screens, values, service_us / 10000.0, cost.memory / 1048576.0, cost.longest_us / 1000.0,
        result.bytes / 1e6 / seconds, (long long)cost.skipped, result.delay_usual_us / 1000.0,
        result.delay_most_us / 1000.0, result.delay_worst_us / 1000.0, result.settled_us / 1000.0,
        cost.list_bytes / 1e6, (long long)result.wrong, (long long)result.lost);
    if (slow + frozen > 0)
    {
        log_output(
            "        the slow one got %lld updates, and frozen ones were dropped %lld times",
            (long long)result.slow_updates, (long long)cost.dropped);
    }
    if (service_address != "127.0.0.1")
    {
        log_output("        the clocks were compared to within %.2f ms",
                   result.clock_doubt_us / 1000.0);
    }
    failed = failed || result.wrong != 0 || result.lost != 0 || result.updates == 0;
}

// The time from the service's start until every screen is right. The first run brings screen-sim's
// screens, the second finds them trying to connect while the service is still away.
static void measure_restart(LinkPipe& pipe, int screens, int values)
{
    LinkRun run;
    run.port = FEED_PORT;
    run.screens = (uint32_t)screens;
    run.seconds = 2;
    Started service;
    MessageBytes message;
    link_begin(message, LinkKind::RUN);
    link_put_run(message, run);
    message_end(message);

    // The order first, the service 2 s later: the screens are there already and knock every
    // second.
    int64_t away_ms = 2000;
    net_send(pipe.sock, message.data(), (int)message.size());
    int64_t start_ms = plc_monotonic_ms();
    bool started = false;
    LinkResult result;
    bool ok = false;
    while (plc_monotonic_ms() - start_ms < 30000 && !ok)
    {
        if (!started && plc_monotonic_ms() - start_ms > away_ms)
        {
            away_ms = plc_monotonic_ms() - start_ms;
            started = start_service(values, service);
        }
        net_wait(&pipe.sock, 1, 20);
        int got = link_receive(pipe, message);
        if (got <= 0)
        {
            if (got < 0)
            {
                break;
            }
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
        }
        else
        {
            ok = link_take_result(reader, result);
        }
    }
    if (started)
    {
        stop_service(service);
    }
    if (!ok || result.wrong != 0)
    {
        log_error("the restart went wrong");
        failed = true;
        return;
    }
    log_output("A service that comes back: %d screens with %d values all right %.0f ms after it "
               "starts.",
               screens, values, result.settled_us / 1000.0 - (double)away_ms);
}
