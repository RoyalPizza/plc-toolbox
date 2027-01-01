// feed-plcs.exe: PLCs for comparing the two ways to feed screens. Every value is the time at which
// it last changed, in microseconds UTC, so that whoever has it can tell how late it is.
//
//     feed-plcs --plcs <n> --tags <of each>
//
// 127.0.10.1 and on, each with LINTs Changed_us_0 to Changed_us_<tags - 1>. Each changes every ten
// seconds, a tenth of them in every second, evenly spread over it. Until Ctrl+C, or until its
// input is closed.

#include "bench_link.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "pretend.hpp"
#include "vplc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <stdlib.h>
#include <string>
#include <vector>

constexpr int STEP_MS = 20;
constexpr int STEPS = 10000 / STEP_MS; // until every one has had its turn
constexpr int AWAKE_MS = 3;            // after a request, as the next one follows at once

static volatile long stopping = 0;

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

int main(int argc, char** argv)
{
    int plc_count = 1;
    int tags = 10000;
    for (int i = 1; i + 1 < argc; i += 2)
    {
        plc_count = strcmp(argv[i], "--plcs") == 0 ? atoi(argv[i + 1]) : plc_count;
        tags = strcmp(argv[i], "--tags") == 0 ? atoi(argv[i + 1]) : tags;
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    timeBeginPeriod(1);

    std::vector<Vplc*> plcs;
    std::vector<std::string> names;
    for (int i = 0; i < tags; i++)
    {
        names.push_back(STAMP_NAME + std::to_string(i));
    }
    for (int p = 0; p < plc_count; p++)
    {
        Vplc* plc = vplc_create();
        int64_t now_us = link_now_us();
        for (const std::string& name : names)
        {
            vplc_add_tag(plc, name.c_str(), VPLC_LINT, 1);
            vplc_set_integer(plc, name.c_str(), now_us);
        }
        std::string address = "127.0.10." + std::to_string(p + 1);
        if (vplc_listen(plc, address.c_str()) < 0)
        {
            log_error("%s", plc_last_error());
            return 1;
        }
        plcs.push_back(plc);
    }
    log_output("%d PLCs with %d tags each", plc_count, tags);

    int64_t start_ms = plc_monotonic_ms();
    int64_t step = 0;
    int64_t requests = 0;
    int64_t awake_ms = 0;
    while (!stopping)
    {
        int64_t so_far = 0;
        for (Vplc* plc : plcs)
        {
            vplc_tick(plc);
            so_far += vplc_request_count(plc);
        }
        int64_t now_ms = plc_monotonic_ms();
        if (now_ms - start_ms >= (step + 1) * STEP_MS)
        {
            step++;
            int64_t now_us = link_now_us();
            for (int i = (int)(step % STEPS); i < tags; i += STEPS)
            {
                for (Vplc* plc : plcs)
                {
                    vplc_set_integer(plc, names[(size_t)i].c_str(), now_us);
                }
            }
            if (step % 50 == 0 && input_closed())
            {
                break;
            }
        }
        if (so_far != requests)
        {
            requests = so_far;
            awake_ms = now_ms;
        }
        if (now_ms - awake_ms > AWAKE_MS)
        {
            net_sleep(1);
        }
    }
    timeEndPeriod(1);
    for (Vplc* plc : plcs)
    {
        vplc_destroy(plc);
    }
    return 0;
}
