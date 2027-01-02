#pragma once

// The PLC's side of the station, on the library's virtual PLC: what README.md's structured text
// does. Used by station-plc.exe and by the tests.

#include "vplc.hpp"

#include <string>

struct StationPlc
{
    Vplc* vplc = nullptr;
    std::string enabled; // the members' names
    std::string heartbeat;
    std::string number;
    std::string clear;

    // The tests change these. Both times at 0 is a PLC with a queue, that answers in one scan.
    bool answers_clear = true;
    bool gives_numbers = true;
    int answer_clear_ms = 300;
    int next_number_ms = 1000;

    int cleared = 0; // how many numbers

    int next_number = 1001;
    bool last_beat = false;
    int64_t beat_ms = 0; // when the heartbeat last changed
    bool app_alive = false;
    int64_t clear_ms = 0; // when Clear was seen, 0 when it is off
    int64_t empty_ms = 0; // since when there is no number
};

// Returns false, with the reason in plc_last_error(), if it can't listen there.
bool station_plc_start(StationPlc& plc, const char* ip, const char* tag);

// One scan: answers the network, then runs the program. Never waits.
void station_plc_scan(StationPlc& plc);

void station_plc_stop(StationPlc& plc);

int station_plc_get(const StationPlc& plc, const std::string& tag);
void station_plc_set(StationPlc& plc, const std::string& tag, int value);
