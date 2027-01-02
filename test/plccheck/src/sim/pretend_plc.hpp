#pragma once

// A virtual PLC with the test tags of the README in it, and a few others such as a real one has.
// Every name is made up.

#include "vplc.hpp"

#include <stdint.h>

struct PretendPlc
{
    Vplc* vplc = nullptr;
    int motor = -1; // types
    int pump = -1;
    int conveyor = -1;
    int valve = -1; // an Add-On Instruction
    int64_t next_count_ms = 0;
};

// Null with the reason in plc_last_error().
bool pretend_make(PretendPlc& plc, const char* ip);

// What its program does: LT_Count goes up every second.
void pretend_tick(PretendPlc& plc);

// The changed program of the README, in two steps with time between them: a new tag before the
// others, and a new member in the middle of LT_Motor.
void pretend_download_begin(PretendPlc& plc);
void pretend_download_end(PretendPlc& plc);

void pretend_destroy(PretendPlc& plc);
