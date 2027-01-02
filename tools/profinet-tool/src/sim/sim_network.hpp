#pragma once

#include "raw_ethernet.hpp"

// A pretend PROFINET network, on this PC's loopback addresses only: frames come and go as UDP, and
// nothing can reach a real network. profinet-sim.exe runs it; the tests run it themselves.

struct SimNetwork;

// many: this many ordinary devices more. Returns nullptr when its addresses are in use.
SimNetwork* sim_network_create(int many);
void sim_network_destroy(SimNetwork* sim);

// Takes what came, sends what is due. Never waits.
void sim_network_tick(SimNetwork* sim);

// The adapter for profinet_open.
RawAdapter sim_network_adapter();

// For tests: how often a device was told to change something or to blink, and its name now.
int sim_network_set_count(const SimNetwork* sim);
int sim_network_blink_count(const SimNetwork* sim);
bool sim_network_last_was_permanent(const SimNetwork* sim);
