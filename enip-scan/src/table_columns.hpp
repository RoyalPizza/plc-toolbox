#pragma once

#include "probe.hpp"

#include <cstdint>
#include <vector>

// The three result tables' columns: their order, full names, help text (the header tooltips)
// and how each one sorts. Kept out of the GUI so the tests can check every column.

// Devices table columns, in order. The Connection Manager counters fill the run starting at
// COLUMN_COUNTERS, in probe.hpp's order.
enum DeviceColumn
{
    COLUMN_NAME,
    COLUMN_IP,
    COLUMN_RESULT,
    COLUMN_PRODUCT,
    COLUMN_REVISION,
    COLUMN_STATUS,
    COLUMN_RING,
    COLUMN_RING_STATUS,
    COLUMN_SUPERVISOR,
    COLUMN_WEB_CONNECTIONS, // hidden until Read Web Pages has read an adapter
    COLUMN_COUNTERS,
    COLUMN_PORT_ERRORS = COLUMN_COUNTERS + CONNECTION_COUNTER_COUNT,
    COLUMN_STANDARD_MODULES,
    COLUMN_SAFETY_MODULES,
    COLUMN_BAD_MODULES,
    COLUMN_SERIAL,
    COLUMN_FIRST_ERROR,
    DEVICE_COLUMN_COUNT,
};

enum class CounterSource
{
    INTERFACE,
    MEDIA,
};

// A Ports table counter column. Error counters come first and are red when not zero.
struct CounterColumn
{
    CounterSource source;
    int index; // InterfaceCounter or MediaCounter
    bool is_error;
};

constexpr CounterColumn PORT_COUNTER_COLUMNS[] = {
    { CounterSource::MEDIA, (int)MediaCounter::FCS_ERRORS, true },
    { CounterSource::MEDIA, (int)MediaCounter::ALIGNMENT_ERRORS, true },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_ERRORS, true },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_DISCARDS, true },
    { CounterSource::INTERFACE, (int)InterfaceCounter::OUT_ERRORS, true },
    { CounterSource::INTERFACE, (int)InterfaceCounter::OUT_DISCARDS, true },
    { CounterSource::MEDIA, (int)MediaCounter::LATE_COLLISIONS, true },
    { CounterSource::MEDIA, (int)MediaCounter::EXCESSIVE_COLLISIONS, true },
    { CounterSource::MEDIA, (int)MediaCounter::SINGLE_COLLISIONS, true },
    { CounterSource::MEDIA, (int)MediaCounter::MULTIPLE_COLLISIONS, true },
    { CounterSource::MEDIA, (int)MediaCounter::MAC_TRANSMIT_ERRORS, true },
    { CounterSource::MEDIA, (int)MediaCounter::MAC_RECEIVE_ERRORS, true },
    { CounterSource::MEDIA, (int)MediaCounter::CARRIER_SENSE_ERRORS, true },
    { CounterSource::MEDIA, (int)MediaCounter::FRAME_TOO_LONG, true },
    { CounterSource::MEDIA, (int)MediaCounter::SQE_TEST_ERRORS, true },
    { CounterSource::MEDIA, (int)MediaCounter::DEFERRED_TRANSMISSIONS, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_UNICAST, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_NON_UNICAST, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_UNKNOWN_PROTOCOLS, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::IN_OCTETS, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::OUT_UNICAST, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::OUT_NON_UNICAST, false },
    { CounterSource::INTERFACE, (int)InterfaceCounter::OUT_OCTETS, false },
};
constexpr int PORT_COUNTER_COLUMN_COUNT =
    (int)(sizeof(PORT_COUNTER_COLUMNS) / sizeof(PORT_COUNTER_COLUMNS[0]));

// Ports table columns, in order. The counters fill the run starting at PORT_COLUMN_COUNTERS,
// in PORT_COUNTER_COLUMNS order.
enum PortColumn
{
    PORT_COLUMN_NAME,
    PORT_COLUMN_IP,
    PORT_COLUMN_PORT,
    PORT_COLUMN_LINK,
    PORT_COLUMN_ERROR_TOTAL,
    PORT_COLUMN_COUNTERS,
    PORT_COLUMN_MAC = PORT_COLUMN_COUNTERS + PORT_COUNTER_COLUMN_COUNT,
    PORT_COLUMN_COUNT,
};

// Modules table columns, in order.
enum ModuleColumn
{
    MODULE_COLUMN_NAME,
    MODULE_COLUMN_IP,
    MODULE_COLUMN_SLOT,
    MODULE_COLUMN_PRODUCT,
    MODULE_COLUMN_REVISION,
    MODULE_COLUMN_STATUS,
    MODULE_COLUMN_SERIAL,
    MODULE_COLUMN_ERROR,
    MODULE_COLUMN_COUNT,
};

// One Ports table row.
struct PortRow
{
    const DeviceReport* report = nullptr;
    const EthernetPort* port = nullptr;
};

// One Modules table row.
struct ModuleRow
{
    const DeviceReport* report = nullptr;
    const ModuleSlot* module = nullptr;
};

// Full column names (Title Case) and the help shown when hovering a header. "" out of range.
const char* table_device_column_name(int column);
const char* table_device_column_help(int column);
const char* table_port_column_name(int column);
const char* table_port_column_help(int column);
const char* table_module_column_name(int column);
const char* table_module_column_help(int column);

// Short header labels: the full name is in the header tooltip. "" out of range.
const char* table_device_column_short_name(int column);
const char* table_port_column_short_name(int column);
const char* table_module_column_short_name(int column);

// Troubleshooting for a column that can show a problem, shown under the help in the header
// tooltip: what is normal, what usually causes a bad value, and how to tell the causes apart.
struct Troubleshooting
{
    const char* normal = nullptr;
    const char* causes = nullptr;
    const char* check = nullptr;
};

// The column's troubleshooting, or nullptr for a column that never shows a problem.
const Troubleshooting* table_device_column_troubleshooting(int column);
const Troubleshooting* table_port_column_troubleshooting(int column);
const Troubleshooting* table_module_column_troubleshooting(int column);

// The "is it still happening?" test for counter columns: reset and refresh for port counters,
// two refreshes apart for connection counters.
const char* table_climb_test(bool port_counter);

// Sort rows by column, smallest first or (descending) largest first. Text ignores case, IPs
// sort by number (10.0.0.9 before 10.0.0.10). Rows without a value for the column go last
// either way; equal values keep their order. A column out of range leaves rows as they are.
void table_sort_devices(std::vector<const DeviceReport*>& rows, int column, bool descending);
void table_sort_ports(std::vector<PortRow>& rows, int column, bool descending);
void table_sort_modules(std::vector<ModuleRow>& rows, int column, bool descending);

// Errors summed over every port of the device.
uint64_t table_device_port_errors(const DeviceReport& report);

// Rack modules that answered, safety ones or all the others. A slot that didn't answer is in
// neither: what is in it isn't known.
int table_device_modules(const DeviceReport& report, bool safety);

// Rack slots that didn't answer or report a fault.
int table_device_bad_modules(const DeviceReport& report);

// A counter column's value on a port; valid is false if the port didn't give that group.
ReadValue table_port_counter(const EthernetPort& port, int counter_column);
