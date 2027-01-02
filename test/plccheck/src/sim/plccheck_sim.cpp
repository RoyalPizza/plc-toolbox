// plccheck-sim.exe: PLCs for trying plccheck without a real one. They have the tags of the README.
//
//     plccheck-sim [seconds]      runs until Ctrl+C, or for that long
//
//     127.0.0.41  healthy. For the guided steps: p puts it in PROG, r in RUN, d downloads the
//                 changed program, c pulls the cable and puts it back after ten seconds
//     127.0.0.42  reads LT_Dint and LT_W_Dint under each other's number, and gives a wrong
//                 definition of Belt: plccheck must say so
//     127.0.0.43  firmware 20, without numbers and change markers
//     127.0.0.44  refuses the change markers, a Large Forward Open, and the definition of Belt
//
// How fast it answers says nothing about a real PLC.

#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "pretend_plc.hpp"

#include <conio.h>
#include <stdlib.h>

constexpr int PLC_COUNT = 4;
constexpr const char* ADDRESSES[PLC_COUNT] = { "127.0.0.41", "127.0.0.42", "127.0.0.43",
                                               "127.0.0.44" };
constexpr int DOWNLOAD_MS = 4000;
constexpr int UNPLUGGED_MS = 10000;
constexpr int STAY_AWAKE_MS = 100; // after a request, so that answers come at once

int main(int argc, char** argv)
{
    int64_t end_ms = argc > 1 ? plc_monotonic_ms() + atoi(argv[1]) * 1000LL : INT64_MAX;
    PretendPlc plcs[PLC_COUNT];
    for (int i = 0; i < PLC_COUNT; i++)
    {
        if (!pretend_make(plcs[i], ADDRESSES[i]))
        {
            log_error("%s", plc_last_error());
            return 1;
        }
    }
    vplc_set_crossed_tags(plcs[1].vplc, 3, 16); // in the order of pretend_make
    vplc_set_wrong_definition(plcs[1].vplc, plcs[1].conveyor, true);
    vplc_set_old_firmware(plcs[2].vplc, true);
    vplc_set_no_change_markers(plcs[2].vplc, true);
    vplc_set_no_change_markers(plcs[3].vplc, true);
    vplc_set_refuse_large_open(plcs[3].vplc, true);
    vplc_set_no_definition(plcs[3].vplc, plcs[3].conveyor, true);

    log_output("127.0.0.41 to 127.0.0.44. On the first: p PROG, r RUN, d download, c cable. "
               "Ctrl+C to stop.");
    PretendPlc& first = plcs[0];
    int64_t download_ends_ms = 0;
    int64_t plugged_ms = 0;
    int64_t requests = 0;
    int64_t busy_ms = 0;
    while (plc_monotonic_ms() < end_ms)
    {
        int64_t now_ms = plc_monotonic_ms();
        int key = _kbhit() ? _getch() : 0;
        if (key == 3)
        {
            break;
        }
        if (key == 'p' || key == 'r')
        {
            vplc_set_mode(first.vplc, key == 'p' ? VplcMode::PROGRAM : VplcMode::RUN);
            log_output(key == 'p' ? "PROG" : "RUN");
        }
        if (key == 'd' && download_ends_ms == 0)
        {
            pretend_download_begin(first);
            download_ends_ms = now_ms + DOWNLOAD_MS;
            log_output("downloading");
        }
        if (download_ends_ms > 0 && now_ms >= download_ends_ms)
        {
            pretend_download_end(first);
            download_ends_ms = INT64_MAX; // once: the members are added only once
            log_output("downloaded");
        }
        if (key == 'c')
        {
            vplc_drop_clients(first.vplc);
            vplc_set_silent(first.vplc, true);
            plugged_ms = now_ms + UNPLUGGED_MS;
            log_output("cable out");
        }
        if (plugged_ms > 0 && now_ms >= plugged_ms)
        {
            vplc_drop_clients(first.vplc);
            vplc_set_silent(first.vplc, false);
            plugged_ms = 0;
            log_output("cable in");
        }

        int64_t so_far = 0;
        for (PretendPlc& plc : plcs)
        {
            pretend_tick(plc);
            so_far += vplc_request_count(plc.vplc);
        }
        busy_ms = so_far != requests ? now_ms : busy_ms;
        requests = so_far;
        if (now_ms - busy_ms > STAY_AWAKE_MS)
        {
            net_sleep(1);
        }
    }
    for (PretendPlc& plc : plcs)
    {
        pretend_destroy(plc);
    }
    return 0;
}
