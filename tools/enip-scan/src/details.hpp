#pragma once

#include "probe.hpp"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

// Product-specific data for one device, read when its Details window opens (not on Refresh).
// So far: the fault cause of every point of the POINT Guard safety modules in an AENTR's rack
// (1734-UM013 Appendix B, pp.124-126), read through the adapter's backplane.

// One point (channel) of a safety module and its fault cause.
struct PointFault
{
    int point = 0;  // 0-based, as Studio 5000 numbers them
    bool test_output = false; // an IB8S test output rather than an input
    bool valid = false;       // the module answered for this point
    int code = 0;             // 0 = no error, anything else a fault
    std::string text;         // the cause, or the CIP error if it didn't answer
};

// One safety module in the rack.
struct SafetyModuleDetails
{
    int slot = 0;
    std::string product;
    std::vector<PointFault> points;
};

struct DeviceDetails
{
    std::string ip;
    uint64_t read_time = 0; // FILETIME
    int read_ms = 0;
    std::string error;      // why the read failed as a whole, "" if it worked
    std::vector<SafetyModuleDetails> safety_modules;
};

// A details read running on its own thread, so the window stays responsive.
struct DetailsJob
{
    DeviceReport report; // the device as the last refresh saw it (which slots hold what)
    ProbeSettings settings;
    DeviceDetails details;
    HANDLE thread = nullptr;
    HWND notify = nullptr;
    UINT notify_message = 0;
    volatile LONG finished = 0;
    volatile LONG cancel = 0; // set to stop a running read early (between requests)
    bool running = false;
};

// Reads the product-specific data of a device the last refresh read. Never fails outright:
// what went wrong is in details.error or per point. Stops early if *cancel becomes non-zero,
// or once the device stops answering (the remaining points say so without asking).
void details_read(const DeviceReport& report, const ProbeSettings& settings,
                  DeviceDetails& details, volatile LONG* cancel = nullptr);

// Starts details_read on a thread; notify gets message when it is done. Returns false if the
// thread couldn't start (or one is still running).
bool details_start(DetailsJob& job, const DeviceReport& report, const ProbeSettings& settings,
                   HWND notify, UINT message);

// True once (joining the thread) when a started read has finished.
bool details_check_finished(DetailsJob& job);

// Waits for a running read (closing the program).
void details_wait(DetailsJob& job);

// Asks a running read to stop and waits for it: at most one request's timeout.
void details_cancel(DetailsJob& job);

// True if this device has product-specific data to show (an AENTR with safety modules).
bool details_has_product_data(const DeviceReport& report);

// The safety module kind for a catalog number (probe_safety_catalog), or "" if it isn't one we
// know how to read.
const char* details_safety_kind(const std::string& catalog);

// The fault cause text for a safety module point's code, per 1734-UM013 Tables 25-29.
std::string details_fault_text(const std::string& catalog, bool test_output, int code);
