// plcspeed-sim.exe: PLCs for trying plcspeed without a real one. Each has one tag, SpeedTest: an
// array of DINT in which every element holds its own index, so a value from the wrong place shows.
//
//     plcspeed-sim [seconds]      runs until Ctrl+C, or for that long
//
//     127.0.0.31  healthy
//     127.0.0.32  refuses a Large Forward Open, and a fourth connection
//     127.0.0.33  one element holds the wrong number
//     127.0.0.34  stops answering after 100 requests
//
// How fast it answers says nothing about a real PLC.

#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "vplc.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdlib.h>

constexpr int ELEMENTS = 12000;
constexpr int WRONG_ELEMENT = 700;
constexpr int QUIET_AFTER = 100;
constexpr int FEW_CONNECTIONS = 3;
constexpr int STAY_AWAKE_MS = 100; // after a request, so that answers come at once
constexpr const char* ADDRESSES[] = { "127.0.0.31", "127.0.0.32", "127.0.0.33", "127.0.0.34" };
constexpr int PLC_COUNT = 4;

static volatile LONG stopping = 0;

static BOOL WINAPI on_console_event(DWORD event);

int main(int argc, char** argv)
{
    int64_t end_ms = argc > 1 ? plc_monotonic_ms() + atoi(argv[1]) * 1000LL : INT64_MAX;
    SetConsoleCtrlHandler(on_console_event, TRUE);

    Vplc* plcs[PLC_COUNT];
    bool ready = true;
    for (int i = 0; i < PLC_COUNT; i++)
    {
        plcs[i] = vplc_create();
        int tag = vplc_add_tag(plcs[i], "SpeedTest", TAG_DINT, ELEMENTS);
        for (int k = 0; k < ELEMENTS; k++)
        {
            Value value = {};
            value.i = k;
            vplc_set(plcs[i], tag, k, value);
        }
        ready = ready && vplc_listen(plcs[i], ADDRESSES[i]) == 0;
    }
    if (!ready)
    {
        log_error("%s", plc_last_error());
    }
    vplc_set_refuse_large_open(plcs[1], true);
    vplc_set_connection_limit(plcs[1], FEW_CONNECTIONS);
    Value wrong = {};
    wrong.i = -1;
    vplc_set(plcs[2], 0, WRONG_ELEMENT, wrong);
    vplc_set_quiet_after(plcs[3], QUIET_AFTER);

    if (ready)
    {
        log_output("SpeedTest[%d] on 127.0.0.31 to 127.0.0.34. Ctrl+C to stop.", ELEMENTS);
    }
    int shown[PLC_COUNT] = {};
    int64_t requests = 0;
    int64_t busy_ms = 0;
    while (ready && !stopping && plc_monotonic_ms() < end_ms)
    {
        int64_t so_far = 0;
        for (int i = 0; i < PLC_COUNT; i++)
        {
            vplc_tick(plcs[i]);
            so_far += vplc_request_count(plcs[i]);
            int connections = vplc_connection_count(plcs[i]);
            if (connections != shown[i])
            {
                log_output("%s: %d connections", ADDRESSES[i], connections);
                shown[i] = connections;
            }
        }
        if (so_far != requests)
        {
            requests = so_far;
            busy_ms = plc_monotonic_ms();
        }
        if (plc_monotonic_ms() - busy_ms > STAY_AWAKE_MS)
        {
            net_sleep(1);
        }
    }
    for (Vplc* plc : plcs)
    {
        vplc_destroy(plc);
    }
    return ready ? 0 : 1;
}

static BOOL WINAPI on_console_event(DWORD)
{
    InterlockedExchange(&stopping, 1);
    return TRUE;
}
