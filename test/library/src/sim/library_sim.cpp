// library-sim.exe: the PLCs the library tests talk to, on the library's virtual PLC.
//
//     library-sim [seconds]      runs until Ctrl+C, or for that long
//     library-sim <seconds> <more tags>    .21 has a plant's worth besides, with UDTs and
//     programs,
//                 to try Suii's list of tags on. The library tests want it without
//
//     127.0.0.21  healthy: Counter (DINT), Temperature (REAL), Speed (INT) and Running (BOOL) move
//                 until a client writes them, Locked (DINT) refuses writes, and FILLER_TAGS more
//                 make browsing take several full-size replies
//     127.0.0.22  accepts the connection, then never answers
//     127.0.0.23  like .21, but refuses a Large Forward Open
//     127.0.0.24  like .21, but goes silent QUIET_AFTER requests into each client's stay, and
//     holds
//                 abandoned connections as a real processor does

#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "vplc.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#pragma comment(lib, "winmm.lib")

constexpr int FILLER_TAGS = 600;
constexpr int QUIET_AFTER = 20;
constexpr const char* ADDRESSES[] = { "127.0.0.21", "127.0.0.22", "127.0.0.23", "127.0.0.24" };
constexpr int PLC_COUNT = 4;

// The same tag as in library_tests.cpp.
constexpr const char* LONG_TAG =
    "Program:Structure_Member_With_A_Long_Name_000000.Structure_Member_With_A_Long_Name_000001."
    "Structure_Member_With_A_Long_Name_000002.Structure_Member_With_A_Long_Name_000003."
    "Structure_Member_With_A_Long_Name_000004";

enum
{
    COUNTER,
    TEMPERATURE,
    SPEED,
    RUNNING,
    MOVING_COUNT
};

constexpr const char* MOVING_NAMES[] = { "Counter", "Temperature", "Speed", "Running" };
constexpr int MOVING_TYPES[] = { TAG_DINT, TAG_REAL, TAG_INT, TAG_BOOL };

struct SimPlc
{
    Vplc* vplc;
    int tags[MOVING_COUNT];
    Value set[MOVING_COUNT]; // what the program last put there
};

static bool sim_plc_start(SimPlc& plc, const char* ip, int more);
static bool add_plant(Vplc* vplc, int more);
static void sim_plc_scan(SimPlc& plc, int64_t now_ms);

int main(int argc, char** argv)
{
    int64_t end_ms = argc > 1 ? plc_monotonic_ms() + atoi(argv[1]) * 1000LL : INT64_MAX;
    timeBeginPeriod(1); // so that the sleep below is one millisecond and not sixteen

    int more = argc > 2 ? atoi(argv[2]) : 0;
    SimPlc plcs[PLC_COUNT] = {};
    for (int i = 0; i < PLC_COUNT; i++)
    {
        if (!sim_plc_start(plcs[i], ADDRESSES[i], i == 0 ? more : 0))
        {
            log_error("%s", plc_last_error());
            return 1;
        }
    }
    vplc_set_silent(plcs[1].vplc, true);
    vplc_set_refuse_large_open(plcs[2].vplc, true);
    vplc_set_quiet_after(plcs[3].vplc, QUIET_AFTER);
    log_output("virtual PLCs on %s to %s", ADDRESSES[0], ADDRESSES[PLC_COUNT - 1]);
    fflush(stdout);

    while (plc_monotonic_ms() < end_ms)
    {
        for (SimPlc& plc : plcs)
        {
            vplc_tick(plc.vplc);
            sim_plc_scan(plc, plc_wall_ms());
        }
        net_sleep(1);
    }
    for (SimPlc& plc : plcs)
    {
        vplc_destroy(plc.vplc);
    }
    return 0;
}

// Made-up names, as long as real ones get.
static bool add_plant(Vplc* vplc, int more)
{
    int motor = vplc_add_type(vplc, "Motor");
    vplc_add_member(vplc, motor, "Running", TAG_BOOL, 1);
    vplc_add_member(vplc, motor, "Faulted", TAG_BOOL, 1);
    vplc_add_member(vplc, motor, "SpdAct", TAG_REAL, 1);
    vplc_add_member(vplc, motor, "SpdRef", TAG_REAL, 1);
    vplc_add_member(vplc, motor, "Starts", TAG_DINT, 1);
    int pump = vplc_add_type(vplc, "Pump");
    vplc_add_member(vplc, pump, "Mode", VPLC_SINT, 1);
    vplc_add_member(vplc, pump, "SpdAct", TAG_REAL, 1);
    vplc_add_member(vplc, pump, "Drive", motor, 1);
    vplc_add_member(vplc, pump, "Name", VPLC_STRING, 1);
    vplc_add_member(vplc, pump, "Temps", TAG_REAL, 4);
    vplc_add_member(vplc, pump, "Total", VPLC_LINT, 1);
    bool ok = true;
    char name[200];
    for (int i = 0; i < more; i++)
    {
        int line = i / 100 + 1;
        const char* formats[] = {
            "Line%d_Pump%02d", "Line%d_Conveyor%02d_PhotoEye_Blocked",
            "Line%d_Zone%02d_Temperature", "Program:Line%d.Step%02d",
            "Line%d_Conveyor%02d_Drive_Motor_Speed_Actual_Filtered_Average_Of_"
            "The_Last_Ten_Seconds_In_Metres_Per_Minute"
        };
        int types[] = { pump, TAG_BOOL, TAG_REAL, TAG_DINT, TAG_REAL };
        snprintf(name, sizeof(name), formats[i % 5], line, i % 100 / 5 + 1);
        ok = vplc_add_tag(vplc, name, types[i % 5], 1) >= 0 && ok;
    }
    return ok && vplc_add_tag(vplc, "Spare_Pumps", pump, 20) >= 0 &&
           vplc_add_tag(vplc, "Recipe", TAG_INT, 50) >= 0 &&
           vplc_add_tag(vplc, "Alarm_Bits", VPLC_DWORD, 4) >= 0 &&
           vplc_add_tag(vplc, "Operator", VPLC_STRING, 1) >= 0;
}

static bool sim_plc_start(SimPlc& plc, const char* ip, int more)
{
    plc.vplc = vplc_create();
    bool ok = more == 0 || add_plant(plc.vplc, more);
    for (int i = 0; i < MOVING_COUNT; i++)
    {
        plc.tags[i] = vplc_add_tag(plc.vplc, MOVING_NAMES[i], MOVING_TYPES[i], 1);
        plc.set[i] = vplc_get(plc.vplc, plc.tags[i], 0);
        ok = ok && plc.tags[i] >= 0;
    }

    Value value = {};
    value.i = 7;
    int locked = vplc_add_tag(plc.vplc, "Locked", TAG_DINT, 1);
    vplc_set(plc.vplc, locked, 0, value);
    vplc_set_read_only(plc.vplc, locked, true);
    value.i = 1234;
    int long_tag = vplc_add_tag(plc.vplc, LONG_TAG, TAG_DINT, 1);
    vplc_set(plc.vplc, long_tag, 0, value);
    ok = ok && locked >= 0 && long_tag >= 0;

    for (int i = 0; i < FILLER_TAGS; i++)
    {
        char name[64];
        snprintf(name, sizeof(name), "Filler_Tag_Number_%04d", i);
        ok = ok && vplc_add_tag(plc.vplc, name, TAG_DINT, 1) >= 0;
    }
    return ok && vplc_listen(plc.vplc, ip) == 0;
}

// A tag a client has written keeps what it was given: the tests read it back.
static void sim_plc_scan(SimPlc& plc, int64_t now_ms)
{
    double seconds = (double)now_ms / 1000.0;
    Value next[MOVING_COUNT] = {};
    next[COUNTER].i = (int32_t)(now_ms / 100 % 100000);
    next[TEMPERATURE].f = (float)(50.0 + 20.0 * sin(seconds));
    next[SPEED].i = (int32_t)(1000.0 + 500.0 * sin(seconds / 3.0));
    next[RUNNING].i = (int32_t)(now_ms / 1000 % 2);
    for (int i = 0; i < MOVING_COUNT; i++)
    {
        Value current = vplc_get(plc.vplc, plc.tags[i], 0);
        if (current.i != plc.set[i].i || current.f != plc.set[i].f)
        {
            continue;
        }
        vplc_set(plc.vplc, plc.tags[i], 0, next[i]);
        plc.set[i] = vplc_get(plc.vplc, plc.tags[i], 0);
    }
}
