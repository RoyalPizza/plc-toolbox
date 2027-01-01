#pragma once

#include "probe.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Saves one refresh as CSV files Excel opens directly: devices.csv (one row per device),
// ports.csv (one row per Ethernet port) and modules.csv (one row per rack slot).

// Writes the three files into a new folder under snapshots_folder named for the refresh time
// (2026-12-20_140305). folder_out gets that folder. Logs and returns false on failure.
bool report_save(const std::string& snapshots_folder, uint64_t refresh_time,
                 const std::vector<DeviceReport>& reports, std::string& folder_out);

// The three files' text, for the tests.
std::string report_devices_csv(const std::vector<DeviceReport>& reports);
std::string report_ports_csv(const std::vector<DeviceReport>& reports);
std::string report_modules_csv(const std::vector<DeviceReport>& reports);

// Local time of a FILETIME as "2026-12-20 14:03:05".
std::string report_time_text(uint64_t file_time);
