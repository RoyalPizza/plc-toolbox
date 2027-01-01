#pragma once

// What the two benches share: programs beside them, and what those cost.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdint.h>

#include <string>

struct Started
{
    PROCESS_INFORMATION process = {};
    HANDLE input = nullptr; // closing it is how the stand-in is told to stop
    HANDLE output = nullptr;
};

// Once, before the rest.
void tools_start();

// With pipes its input and output are ours. In a group of its own, so that it can be sent
// Ctrl+Break.
bool start_program(const std::string& command, bool pipes, Started& started);

// Waits a few seconds for it to end by itself, then ends it, by its own handle.
void end_program(Started& started);

// What it printed, up to its end.
std::string read_output(Started& started);

// Its processor time, counted in cycles: GetProcessTimes counts whole ticks of 16 ms, and misses
// what is shorter.
int64_t processor_us(HANDLE process);

int accept_screens(int listener, int wait_ms);
