#pragma once

#include "probe.hpp"

#include <windows.h>

#include <string>
#include <vector>

// The device list (devices.ini) and one Refresh: every device read once, several at a time on
// worker threads, while the window stays responsive.

constexpr int MAX_SCAN_THREADS = 32;

struct DeviceEntry
{
    std::string name;
    std::string ip;
    int slots = 0; // 0: find the end of the rack by itself
    bool reset_connections = false; // the same for its connection counters
    bool reset_counters = false; // zero its port counters just before reading it (never saved)
};

struct DeviceList
{
    std::vector<DeviceEntry> devices;
    ProbeSettings probe;
    int threads = 8;
    std::string find_range; // last range used by Find devices, e.g. 10.1.1.1-10.1.1.254
};

// A refresh in progress or finished. reports[i] belongs to devices[i] and may be read once
// finished[i] is nonzero.
struct Scan
{
    std::vector<DeviceEntry> devices;
    std::vector<DeviceReport> reports;
    std::vector<LONG> finished; // read and written with Interlocked calls
    volatile LONG next = 0;
    volatile LONG done = 0;
    ProbeSettings probe;
    HWND notify = nullptr; // gets notify_message after each device
    UINT notify_message = 0;
    HANDLE threads[MAX_SCAN_THREADS] = {};
    int thread_count = 0;
    bool running = false;
    uint64_t started_time = 0; // FILETIME
    ULONGLONG started_tick = 0;
    int elapsed_ms = 0;
};

// Reads devices.ini. A missing file gives an empty list (and false). Problems are listed in
// errors, one line each.
bool scan_load_devices(const std::string& path, DeviceList& out, std::vector<std::string>& errors);

// Writes the list back (after Find devices), keeping the settings.
bool scan_save_devices(const std::string& path, const DeviceList& list);

// Text for a new devices.ini, with comments explaining each key.
std::string scan_default_devices_text();

// Starts reading every device in list. notify gets message after each device finishes.
// Returns false if no thread could be started.
bool scan_start(Scan& scan, const DeviceList& list, HWND notify, UINT message);

// Call when notified: once every device is done, joins the threads and returns true (once).
bool scan_check_finished(Scan& scan);

// Waits for a running scan to finish (closing the program mid-refresh).
void scan_wait(Scan& scan);

// Expands "10.1.1.1-10.1.1.254", "10.1.1.1-254" or "10.1.1.0/24" into addresses. Returns
// false (and why) if the text isn't a range or covers more than 4096 addresses.
bool scan_expand_range(const std::string& text, std::vector<std::string>& out,
                       std::string& error);
