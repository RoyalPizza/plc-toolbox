#pragma once

#include "net/net_scan.hpp"

#include <string>
#include <vector>

// The Network page: pick the PC's network port, find the PLC, see what answered.
struct NetworkView
{
    NetScan scan;
    HWND hwnd = nullptr;
    UINT message = 0;
    std::vector<NetAdapter> adapters;
    int selected = 0;
    bool has_npcap = false;
    bool simulator = false; // set before network_view_init: ac500-sim.exe instead of a network
    // Copies from the scan, refreshed by network_view_update.
    std::vector<NetDevice> devices;
    std::string status;
    bool running = false;
};

// hwnd gets message whenever the scan has news; answer it with network_view_update.
void network_view_init(NetworkView& view, HWND hwnd, UINT message);
void network_view_shutdown(NetworkView& view);
void network_view_update(NetworkView& view);

void network_view_scan(NetworkView& view);
void network_view_stop(NetworkView& view);
void network_view_draw(NetworkView& view, float dpi_scale);

// What was found, as plain text for the report; "" if nothing was scanned.
std::string network_view_text(const NetworkView& view);
