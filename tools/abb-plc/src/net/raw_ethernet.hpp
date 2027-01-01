#pragma once

#include <cstdint>
#include <string>

// Whole Ethernet frames, through Npcap (the driver Wireshark installs). Windows can't send
// PROFINET discovery without it. Loaded at run time: without it everything else still works.

struct RawEthernet; // one open network adapter

// The adapter GUID of the simulator's pretend cable: frames go to ac500-sim.exe, as UDP on
// 127.0.0.1, and never to a real network. Needs no Npcap.
constexpr const char* RAW_SIMULATOR_GUID = "simulator";
constexpr uint16_t RAW_SIMULATOR_PORT = 34999;

// Whether frames can be sent on this adapter. Loads Npcap; false if it isn't installed. Safe to
// call again.
bool raw_ethernet_available(const std::string& adapter_guid);

// Opens an adapter by its GUID ("{...}") for frames matching a capture filter. Returns nullptr
// and sets error if it can't. Pair with raw_ethernet_destroy.
RawEthernet* raw_ethernet_create(const std::string& adapter_guid, const char* filter,
                                 std::string& error);
void raw_ethernet_destroy(RawEthernet* raw);

// Copies a waiting frame into buffer. Returns its length, 0 if none is waiting, -1 on error.
int raw_ethernet_receive(RawEthernet* raw, uint8_t* buffer, int capacity);

// Sends one frame, starting at the destination address. Returns false on error.
bool raw_ethernet_send(RawEthernet* raw, const uint8_t* frame, int len);
