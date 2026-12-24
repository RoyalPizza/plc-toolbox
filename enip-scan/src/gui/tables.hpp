#pragma once

#include "probe.hpp"

#include <string>
#include <vector>

// The three result tables. Each draws into the space left in the current window.

struct TableFilter
{
    bool only_problems = false;
    std::string text; // matched against name and IP, case ignored
};

// One row per device: identity, ring, connection counters, totals.
void tables_draw_devices(const std::vector<const DeviceReport*>& reports,
                         const TableFilter& filter);

// One row per Ethernet port, with every counter.
void tables_draw_ports(const std::vector<const DeviceReport*>& reports, const TableFilter& filter);

// One row per rack slot.
void tables_draw_modules(const std::vector<const DeviceReport*>& reports,
                         const TableFilter& filter);

enum class TableKind
{
    DEVICES,
    PORTS,
    MODULES,
};

// Sorts a table by column (0 = Name, left to right), as if its header were clicked. -1 for
// the original order. Every table sorts by a header click; hovering a header shows its help.
void tables_set_sort(TableKind kind, int column, bool descending);

// Right-clicking a row opens a menu with Reset Port Counters (AENTR adapters and 843ES
// encoders only). Returns
// true once per pick, with the device's IP.
bool tables_take_reset_request(std::string& ip);

// The same for the row menu's Reset Connection Counters... (Rockwell devices only). The caller
// asks before doing it.
bool tables_take_connection_reset_request(std::string& ip);

// Right-click Details... or a double-click on a row asks for that device's Details window.
// Returns true once per ask, with the device's IP.
bool tables_take_details_request(std::string& ip);

// --log-tooltips: log each time a header tooltip starts showing (for checking the timing).
void tables_set_log_tooltips(bool on);

// While a refresh runs, the row menu's actions are greyed out.
void tables_set_busy(bool busy);

// True if the device passes the filter's text.
bool tables_text_matches(const DeviceReport& report, const TableFilter& filter);
