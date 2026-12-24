#include "report.hpp"

#include "enip.hpp"
#include "file.hpp"
#include "log.hpp"

#include <windows.h>

#include <cstdio>

constexpr const char* DEVICES_FILE = "devices.csv";
constexpr const char* PORTS_FILE = "ports.csv";
constexpr const char* MODULES_FILE = "modules.csv";
constexpr const char* UTF8_BOM = "\xEF\xBB\xBF"; // so Excel reads the files as UTF-8

static void add_text(std::string& row, const std::string& text);
static void add_number(std::string& row, uint64_t value);
static void add_value(std::string& row, const ReadValue& value);
static void add_hex(std::string& row, uint32_t value, int digits);
static void end_row(std::string& row, std::string& out);
static void add_device_columns(std::string& row, const DeviceReport& report);
static SYSTEMTIME local_time(uint64_t file_time);

bool report_save(const std::string& snapshots_folder, uint64_t refresh_time,
                 const std::vector<DeviceReport>& reports, std::string& folder_out)
{
    SYSTEMTIME time = local_time(refresh_time);
    char name[40];
    snprintf(name, sizeof(name), "%04d-%02d-%02d_%02d%02d%02d", time.wYear, time.wMonth,
             time.wDay, time.wHour, time.wMinute, time.wSecond);
    folder_out = snapshots_folder + name + "\\";
    if (!file_make_folder(folder_out))
    {
        log_error("can't create %s", folder_out.c_str());
        return false;
    }

    bool ok = file_write_all(folder_out + DEVICES_FILE, report_devices_csv(reports));
    ok = file_write_all(folder_out + PORTS_FILE, report_ports_csv(reports)) && ok;
    ok = file_write_all(folder_out + MODULES_FILE, report_modules_csv(reports)) && ok;
    if (ok)
    {
        log_info("saved %s", folder_out.c_str());
    }
    return ok;
}

std::string report_devices_csv(const std::vector<DeviceReport>& reports)
{
    std::string out = UTF8_BOM;
    std::string row;
    add_text(row, "Read At");
    add_text(row, "Name");
    add_text(row, "IP");
    add_text(row, "Result");
    add_text(row, "Problem");
    add_text(row, "First Error");
    add_text(row, "Product");
    add_text(row, "Revision");
    add_text(row, "Serial");
    add_text(row, "Vendor");
    add_text(row, "Product Code");
    add_text(row, "Status Word");
    add_text(row, "Status");
    add_text(row, "Ring Topology");
    add_text(row, "Ring Status");
    add_text(row, "Ring Role");
    add_text(row, "Ring Supervisor IP");
    add_text(row, "Ring Supervisor MAC");
    add_text(row, "Ring Faults");
    for (int i = 0; i < CONNECTION_COUNTER_COUNT; i++)
    {
        add_text(row, probe_connection_counter_name(i));
    }
    add_text(row, "CPU (Raw Value)");
    add_text(row, "Ports");
    add_text(row, "Port Errors");
    add_text(row, "Modules");
    add_text(row, "Standard Modules");
    add_text(row, "Safety Modules");
    add_text(row, "Modules Not Answering or Faulted");
    add_text(row, "Read Time (ms)");
    add_text(row, "Requests");
    add_text(row, "Failed Requests");
    add_text(row, "Port Counter Reset");
    add_text(row, "Connection Counter Reset");
    end_row(row, out);

    for (const DeviceReport& report : reports)
    {
        add_device_columns(row, report);
        add_text(row, probe_result_text(report.result));
        add_text(row, probe_has_problem(report) ? "yes" : "");
        add_text(row, report.error);

        const Identity& identity = report.identity;
        if (identity.valid)
        {
            char revision[16];
            snprintf(revision, sizeof(revision), "%u.%03u", identity.revision_major,
                     identity.revision_minor);
            add_text(row, identity.product_name);
            add_text(row, revision);
            add_hex(row, identity.serial, 8);
            add_number(row, identity.vendor);
            add_number(row, identity.product_code);
            add_hex(row, identity.status, 4);
            add_text(row, probe_identity_status_text(identity.status));
        }
        else
        {
            for (int i = 0; i < 7; i++)
            {
                add_text(row, "");
            }
        }

        const DlrState& dlr = report.dlr;
        add_text(row, dlr.topology.valid ? probe_dlr_topology_text(dlr.topology.value) : "");
        add_text(row, dlr.network_status.valid ? probe_dlr_status_text(dlr.network_status.value)
                                               : "");
        add_text(row, dlr.supervisor_status.valid
                          ? probe_dlr_role_text(dlr.supervisor_status.value)
                          : "");
        add_text(row, dlr.has_supervisor ? enip_ip_text(dlr.supervisor_ip) : "");
        add_text(row, dlr.has_supervisor ? probe_mac_text(dlr.supervisor_mac) : "");
        add_value(row, dlr.ring_faults);

        for (const ReadValue& counter : report.connections)
        {
            add_value(row, counter);
        }
        add_value(row, report.cpu);

        uint64_t port_errors = 0;
        for (const EthernetPort& port : report.ports)
        {
            port_errors += probe_port_error_total(port);
        }
        int bad_modules = 0;
        int safety_modules = 0;
        int answered_modules = 0;
        for (const ModuleSlot& module : report.modules)
        {
            if (!module.identity.valid || probe_identity_faulted(module.identity.status))
            {
                bad_modules++;
            }
            answered_modules += module.identity.valid ? 1 : 0;
            safety_modules += probe_is_safety_module(module.identity) ? 1 : 0;
        }
        add_number(row, report.ports.size());
        add_number(row, port_errors);
        add_number(row, report.modules.size());
        add_number(row, (uint64_t)(answered_modules - safety_modules));
        add_number(row, (uint64_t)safety_modules);
        add_number(row, (uint64_t)bad_modules);
        add_number(row, (uint64_t)report.read_ms);
        add_number(row, (uint64_t)report.requests);
        add_number(row, (uint64_t)report.failed_requests);
        add_text(row, report.counter_reset);
        add_text(row, report.connection_reset);
        end_row(row, out);
    }
    return out;
}

std::string report_ports_csv(const std::vector<DeviceReport>& reports)
{
    std::string out = UTF8_BOM;
    std::string row;
    add_text(row, "Read At");
    add_text(row, "Name");
    add_text(row, "IP");
    add_text(row, "Port");
    add_text(row, "Label");
    add_text(row, "Link");
    add_text(row, "Error Total");
    add_text(row, "MAC");
    add_text(row, "Flags");
    for (int i = 0; i < INTERFACE_COUNTER_COUNT; i++)
    {
        add_text(row, probe_interface_counter_name((InterfaceCounter)i));
    }
    for (int i = 0; i < MEDIA_COUNTER_COUNT; i++)
    {
        add_text(row, probe_media_counter_name((MediaCounter)i));
    }
    add_text(row, "Error");
    end_row(row, out);

    for (const DeviceReport& report : reports)
    {
        for (const EthernetPort& port : report.ports)
        {
            add_device_columns(row, report);
            add_number(row, (uint64_t)port.instance);
            add_text(row, port.label);
            add_text(row, probe_link_text(port));
            add_number(row, probe_port_error_total(port));
            add_text(row, port.has_mac ? probe_mac_text(port.mac) : "");
            if (port.flags.valid)
            {
                add_hex(row, port.flags.value, 8);
            }
            else
            {
                add_text(row, "");
            }
            for (uint32_t counter : port.interface_counters)
            {
                if (port.has_interface_counters)
                {
                    add_number(row, counter);
                }
                else
                {
                    add_text(row, "");
                }
            }
            for (uint32_t counter : port.media_counters)
            {
                if (port.has_media_counters)
                {
                    add_number(row, counter);
                }
                else
                {
                    add_text(row, "");
                }
            }
            add_text(row, port.error);
            end_row(row, out);
        }
    }
    return out;
}

std::string report_modules_csv(const std::vector<DeviceReport>& reports)
{
    std::string out = UTF8_BOM;
    std::string row;
    add_text(row, "Read At");
    add_text(row, "Name");
    add_text(row, "IP");
    add_text(row, "Slot");
    add_text(row, "Product");
    add_text(row, "Revision");
    add_text(row, "Serial");
    add_text(row, "Vendor");
    add_text(row, "Device Type");
    add_text(row, "Product Code");
    add_text(row, "Status Word");
    add_text(row, "Status");
    add_text(row, "Problem");
    add_text(row, "Error");
    end_row(row, out);

    for (const DeviceReport& report : reports)
    {
        for (const ModuleSlot& module : report.modules)
        {
            const Identity& identity = module.identity;
            add_device_columns(row, report);
            add_number(row, (uint64_t)module.slot);
            if (identity.valid)
            {
                char revision[16];
                snprintf(revision, sizeof(revision), "%u.%03u", identity.revision_major,
                         identity.revision_minor);
                add_text(row, identity.product_name);
                add_text(row, revision);
                add_hex(row, identity.serial, 8);
                add_number(row, identity.vendor);
                add_number(row, identity.device_type);
                add_number(row, identity.product_code);
                add_hex(row, identity.status, 4);
                add_text(row, probe_identity_status_text(identity.status));
                add_text(row, probe_identity_faulted(identity.status) ? "faulted" : "");
            }
            else
            {
                for (int i = 0; i < 8; i++)
                {
                    add_text(row, "");
                }
                add_text(row, "no answer");
            }
            add_text(row, module.error);
            end_row(row, out);
        }
    }
    return out;
}

std::string report_time_text(uint64_t file_time)
{
    SYSTEMTIME time = local_time(file_time);
    char text[32];
    snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d", time.wYear, time.wMonth,
             time.wDay, time.wHour, time.wMinute, time.wSecond);
    return text;
}

// Quoted when it holds a comma, quote or line break; quotes doubled.
static void add_text(std::string& row, const std::string& text)
{
    if (!row.empty())
    {
        row += ',';
    }
    if (text.find_first_of(",\"\r\n") == std::string::npos)
    {
        row += text;
        return;
    }
    row += '"';
    for (char c : text)
    {
        if (c == '"')
        {
            row += '"';
        }
        row += c;
    }
    row += '"';
}

static void add_number(std::string& row, uint64_t value)
{
    add_text(row, std::to_string(value));
}

static void add_value(std::string& row, const ReadValue& value)
{
    add_text(row, value.valid ? std::to_string(value.value) : "");
}

static void add_hex(std::string& row, uint32_t value, int digits)
{
    char text[16];
    snprintf(text, sizeof(text), "0x%0*X", digits, value);
    add_text(row, text);
}

static void end_row(std::string& row, std::string& out)
{
    out += row;
    out += "\r\n";
    row.clear();
}

static void add_device_columns(std::string& row, const DeviceReport& report)
{
    add_text(row, report_time_text(report.read_time));
    add_text(row, report.name);
    add_text(row, report.ip);
}

static SYSTEMTIME local_time(uint64_t file_time)
{
    FILETIME utc;
    utc.dwLowDateTime = (DWORD)(file_time & 0xFFFFFFFF);
    utc.dwHighDateTime = (DWORD)(file_time >> 32);
    FILETIME local;
    FileTimeToLocalFileTime(&utc, &local);
    SYSTEMTIME time = {};
    FileTimeToSystemTime(&local, &time);
    return time;
}
