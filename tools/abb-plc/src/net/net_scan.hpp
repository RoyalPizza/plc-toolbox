#pragma once

#include "net/frames.hpp"

#include <winsock2.h>
#include <windows.h>

#include <string>
#include <vector>

// Finds the PLC on the network the PC is plugged into. Only asks questions; changes nothing.
//
// With Npcap: PROFINET discovery and ARP, which find devices whatever address the PC has, then
// listening until stopped (a PLC announces its address when it powers up).
// Then, or without Npcap: tries the AC500's known ports on the PC's own subnet.

struct NetAdapter
{
    std::string name; // "Ethernet 2"
    std::string guid;
    MacAddress mac = {};
    uint32_t ip = 0; // the first IPv4 address, 0 if none
    uint32_t mask = 0;
    bool wireless = false;
    bool hardware = false; // false: made by software (VirtualBox, a VPN)
};

struct NetPort
{
    uint16_t port;
    const char* name;
};

struct NetDevice
{
    MacAddress mac = {};
    bool has_mac = false;
    uint32_t ip = 0;
    bool is_profinet = false;
    DcpDevice profinet;
    std::vector<uint16_t> open_ports;
};

struct NetScan
{
    HWND hwnd = nullptr; // told with message when anything changes
    UINT message = 0;
    HANDLE thread = nullptr;
    HANDLE stop = nullptr; // event

    // Shared with the thread, under the lock.
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<NetDevice> devices;
    std::string status;
    bool running = false;

    NetAdapter adapter; // a copy for the thread
};

// Every connected Ethernet and Wi-Fi adapter, real ones before virtual, wired before Wi-Fi.
void net_scan_list_adapters(std::vector<NetAdapter>& out);

// The simulator's adapter (ac500-sim.exe), on this PC's loopback addresses.
NetAdapter net_scan_simulator_adapter();

// Starts a scan in the background, or returns false if one is running or it can't start.
bool net_scan_start(NetScan& scan, const NetAdapter& adapter, HWND hwnd, UINT message);

// Asks the scan to end; it ends within a second or two.
void net_scan_stop(NetScan& scan);

// Stops and waits. Call before the program ends.
void net_scan_shutdown(NetScan& scan);

// A copy of the results so far, likely ABB devices first. Returns true while running.
bool net_scan_read(NetScan& scan, std::vector<NetDevice>& devices, std::string& status);

// What this device probably is, e.g. "AC500 CPU (likely)"; "" if nothing points to ABB.
std::string net_scan_guess(const NetDevice& device);

// "11740 programming, 502 Modbus".
std::string net_scan_ports_text(const NetDevice& device);

// The name of the CM589 rotary switch setting in a default station name ("cm589-pnio-01": "01"),
// or "".
std::string net_scan_switch_setting(const std::string& station_name);
