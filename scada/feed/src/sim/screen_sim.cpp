// screen-sim.exe: pretend screens, to try a service with. Nothing is drawn.
//
//     screen-sim <address> [--port p] [--screens n] [--slow n] [--frozen n] [--seconds s]
//                [--network MB-a-second]
//     screen-sim --wait <address> [--link p]
//
// With --wait it connects to feed-bench on that computer, does the tests it is told, and sends
// back what it measured, until the bench is done or Ctrl+C. It then waits for the next bench. It
// takes only the orders in bench_link.hpp, and connects to no other computer than the one given.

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

constexpr int CLOCK_TRIES = 40;
constexpr int ANSWER_MS = 3000;
constexpr int RETRY_MS = 1000;

static volatile long stopping = 0;

static BOOL WINAPI on_console_event(DWORD event);
static int number_after(int argc, char** argv, const char* name, int otherwise);
static void wait_for_bench(const std::string& address, int port, bool once);
static void serve_bench(LinkPipe& pipe, const std::string& address);
static bool compare_clocks(LinkPipe& pipe, int64_t& ahead_us, int64_t& doubt_us);
static void print_result(const LinkResult& result);

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        log_output("screen-sim <address> [--port p] [--screens n] [--slow n] [--frozen n] "
                   "[--seconds s]");
        log_output("screen-sim --wait <address> [--link p]");
        return 1;
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    timeBeginPeriod(1);

    if (strcmp(argv[1], "--wait") == 0)
    {
        if (argc < 3)
        {
            log_error("--wait needs the address of the computer under test");
            return 1;
        }
        bool once = argc > 3 && strcmp(argv[argc - 1], "--once") == 0; // started by the bench
        wait_for_bench(argv[2], number_after(argc, argv, "--link", LINK_PORT), once);
        return 0;
    }

    LinkRun run;
    run.port = (uint32_t)number_after(argc, argv, "--port", FEED_PORT);
    run.screens = (uint32_t)number_after(argc, argv, "--screens", 1);
    run.slow = (uint32_t)number_after(argc, argv, "--slow", 0);
    run.frozen = (uint32_t)number_after(argc, argv, "--frozen", 0);
    run.seconds = (uint32_t)number_after(argc, argv, "--seconds", 10);
    run.network = (uint32_t)number_after(argc, argv, "--network", 0);
    if (run.screens + run.slow + run.frozen > LINK_MOST_SCREENS)
    {
        log_error("at most %d screens", (int)LINK_MOST_SCREENS);
        return 1;
    }
    LinkResult result = pretend_run(argv[1], run, 0, stopping);
    print_result(result);
    timeEndPeriod(1);
    return result.wrong == 0 && result.lost == 0 ? 0 : 1;
}

static BOOL WINAPI on_console_event(DWORD)
{
    InterlockedExchange(&stopping, 1);
    return TRUE;
}

static int number_after(int argc, char** argv, const char* name, int otherwise)
{
    for (int i = 1; i + 1 < argc; i++)
    {
        if (strcmp(argv[i], name) == 0)
        {
            return std::max(atoi(argv[i + 1]), 0);
        }
    }
    return otherwise;
}

static void wait_for_bench(const std::string& address, int port, bool once)
{
    bool said = false;
    while (!stopping)
    {
        LinkPipe pipe;
        pipe.sock = net_connect_begin(address.c_str(), port);
        if (pipe.sock < 0)
        {
            log_error("%s", net_error());
            return;
        }
        int64_t deadline_ms = plc_monotonic_ms() + ANSWER_MS;
        int result = 0;
        while (result == 0 && plc_monotonic_ms() < deadline_ms && !stopping)
        {
            result = net_connect_poll(pipe.sock);
            net_sleep(5);
        }
        if (result == 1)
        {
            log_output("connected to the bench at %s", address.c_str());
            serve_bench(pipe, address);
            said = false;
        }
        else if (!said)
        {
            log_output("waiting for feed-bench on %s", address.c_str());
            said = true;
        }
        net_close(pipe.sock);
        if (once && result == 1)
        {
            return;
        }
        for (int i = 0; i < RETRY_MS / 50 && !stopping; i++)
        {
            net_sleep(50);
        }
    }
}

static void serve_bench(LinkPipe& pipe, const std::string& address)
{
    MessageBytes message;
    while (!stopping)
    {
        int got = link_receive(pipe, message);
        if (got == 0)
        {
            net_wait(&pipe.sock, 1, 100);
            continue;
        }
        if (got < 0 || message[4] == (uint8_t)LinkKind::GOODBYE)
        {
            return;
        }

        MessageReader reader = { .data = message.data(),
                                 .size = message.size(),
                                 .at = MESSAGE_HEADER };
        LinkRun run;
        int64_t ahead_us = 0;
        int64_t doubt_us = 0;
        if (message[4] != (uint8_t)LinkKind::RUN || !link_take_run(reader, run))
        {
            log_error("the bench sent an order that is none of ours");
            return;
        }
        if (!compare_clocks(pipe, ahead_us, doubt_us))
        {
            return;
        }
        LinkResult result = pretend_run(address, run, ahead_us, stopping);
        result.clock_doubt_us = doubt_us;
        print_result(result);
        link_begin(message, LinkKind::RESULT);
        link_put_result(message, result);
        message_end(message);
        if (net_send(pipe.sock, message.data(), (int)message.size()) < 0)
        {
            return;
        }
    }
}

// Asks the bench for its time again and again. The quickest answer is the best one: its clock said
// that somewhere between our asking and our hearing it, so half of that is the most it can be
// wrong.
static bool compare_clocks(LinkPipe& pipe, int64_t& ahead_us, int64_t& doubt_us)
{
    doubt_us = INT64_MAX;
    for (int i = 0; i < CLOCK_TRIES; i++)
    {
        MessageBytes message;
        link_begin(message, LinkKind::CLOCK_ASK);
        message_put_u64(message, (uint64_t)link_now_us());
        message_end(message);
        if (net_send(pipe.sock, message.data(), (int)message.size()) < 0)
        {
            return false;
        }
        int got = 0;
        int64_t deadline_ms = plc_monotonic_ms() + ANSWER_MS;
        while (got == 0 && plc_monotonic_ms() < deadline_ms)
        {
            net_wait(&pipe.sock, 1, 100);
            got = link_receive(pipe, message);
        }
        int64_t heard_us = link_now_us();
        if (got != 1 || message[4] != (uint8_t)LinkKind::CLOCK_TELL)
        {
            log_error("the bench does not tell its time");
            return false;
        }
        MessageReader reader = { .data = message.data(),
                                 .size = message.size(),
                                 .at = MESSAGE_HEADER };
        int64_t asked_us = (int64_t)message_take_u64(reader);
        int64_t theirs_us = (int64_t)message_take_u64(reader);
        int64_t half_us = (heard_us - asked_us + 1) / 2;
        if (reader.ok && half_us >= 0 && half_us < doubt_us)
        {
            doubt_us = half_us;
            ahead_us = theirs_us - (asked_us + half_us);
        }
    }
    return true;
}

static void print_result(const LinkResult& result)
{
    log_output(
        "%lld updates, %lld wrong, %lld lost; delay %.1f ms usual, %.1f ms for 99%%, %.1f ms "
        "worst; all right after %.0f ms; %.1f MB; slow ones %lld, frozen dropped %lld",
        (long long)result.updates, (long long)result.wrong, (long long)result.lost,
        result.delay_usual_us / 1000.0, result.delay_most_us / 1000.0,
        result.delay_worst_us / 1000.0, result.settled_us / 1000.0, result.bytes / 1e6,
        (long long)result.slow_updates, (long long)result.frozen_lost);
}
