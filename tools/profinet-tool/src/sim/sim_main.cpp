// profinet-sim.exe: a pretend PROFINET network, for trying the tool without one. Start it, then
// profinet-tool.exe --simulator.
//
//     profinet-sim [--many <devices more>]
//
// Only on this PC's loopback addresses 127.0.0.51 to .70. What its devices are like is in
// sim_network.cpp: a few are good, the others each have something wrong with them.
#include "log.hpp"
#include "sim/sim_network.hpp"

#include <windows.h>

#include <cstdlib>
#include <cstring>

int main(int argc, char** argv)
{
    int many = argc == 3 && strcmp(argv[1], "--many") == 0 ? atoi(argv[2]) : 0;
    SimNetwork* sim = sim_network_create(many);
    if (sim == nullptr)
    {
        return 1;
    }
    log_output("pretend PROFINET network on this PC only. Ctrl+C stops it.");
    while (true)
    {
        sim_network_tick(sim);
        Sleep(5);
    }
}
