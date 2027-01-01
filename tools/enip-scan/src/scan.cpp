#include "scan.hpp"

#include "enip.hpp"
#include "file.hpp"
#include "ini.hpp"
#include "log.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>

constexpr int MIN_TIMEOUT_MS = 100;
constexpr int MAX_TIMEOUT_MS = 30000;
constexpr int MAX_RANGE_ADDRESSES = 4096;
constexpr int MAX_PREFIX = 32;
constexpr int MIN_PREFIX = 20;

static DWORD WINAPI scan_thread(LPVOID parameter);
static int read_int(const IniFile& file, int section, const char* key, int fallback, int low,
                    int high, std::vector<std::string>& errors);
static bool read_yes_no(const IniFile& file, int section, const char* key, bool fallback,
                        std::vector<std::string>& errors);

bool scan_load_devices(const std::string& path, DeviceList& out, std::vector<std::string>& errors)
{
    out = DeviceList();
    errors.clear();
    std::string text;
    if (!file_read_all(path, text))
    {
        return false;
    }

    IniFile file;
    std::vector<int> bad_lines;
    ini_parse(text, file, bad_lines);
    for (int line : bad_lines)
    {
        char message[80];
        snprintf(message, sizeof(message), "line %d: not a [section] or key = value", line);
        errors.push_back(message);
    }

    int settings = ini_find_section(file, "settings");
    if (settings >= 0)
    {
        out.probe.timeout_ms = read_int(file, settings, "timeout_ms", out.probe.timeout_ms,
                                        MIN_TIMEOUT_MS, MAX_TIMEOUT_MS, errors);
        out.probe.slot_timeout_ms = read_int(file, settings, "slot_timeout_ms",
                                             out.probe.slot_timeout_ms, MIN_TIMEOUT_MS,
                                             MAX_TIMEOUT_MS, errors);
        out.threads = read_int(file, settings, "threads", out.threads, 1, MAX_SCAN_THREADS, errors);
        out.probe.read_modules =
            read_yes_no(file, settings, "read_modules", out.probe.read_modules, errors);
        out.probe.trace = read_yes_no(file, settings, "trace", out.probe.trace, errors);
        out.find_range = ini_get(file, settings, "find_range", "");
    }

    for (int section = 0; section < (int)file.sections.size(); section++)
    {
        if (!ini_same_text(file.sections[section], "device"))
        {
            continue;
        }
        DeviceEntry entry;
        entry.name = ini_get(file, section, "name", "");
        entry.ip = ini_get(file, section, "ip", "");
        entry.slots = read_int(file, section, "slots", 0, 0, MAX_SLOTS, errors);
        uint32_t address = 0;
        if (!enip_parse_ip(entry.ip, address))
        {
            char message[160];
            snprintf(message, sizeof(message), "line %d: [device] needs ip = a.b.c.d (got \"%s\")",
                     file.section_lines[section], entry.ip.c_str());
            errors.push_back(message);
            continue;
        }
        out.devices.push_back(entry);
    }
    return true;
}

bool scan_save_devices(const std::string& path, const DeviceList& list)
{
    std::string text = scan_default_devices_text();
    // The default text ends with the settings; replace their values with the list's.
    char settings[512];
    snprintf(settings, sizeof(settings),
             "timeout_ms = %d\nslot_timeout_ms = %d\nthreads = %d\nread_modules = %s\n"
             "trace = %s\nfind_range = %s\n",
             list.probe.timeout_ms, list.probe.slot_timeout_ms, list.threads,
             list.probe.read_modules ? "yes" : "no", list.probe.trace ? "yes" : "no",
             list.find_range.c_str());
    size_t at = text.find("[settings]\n");
    text.resize(at);
    text += "[settings]\n";
    text += settings;

    for (const DeviceEntry& entry : list.devices)
    {
        text += "\n[device]\nname = " + entry.name + "\nip = " + entry.ip + "\n";
        if (entry.slots > 0)
        {
            text += "slots = " + std::to_string(entry.slots) + "\n";
        }
    }
    return file_write_all(path, text);
}

std::string scan_default_devices_text()
{
    return "; enip-scan device list. One [device] section per adapter, drive or encoder.\n"
           ";\n"
           ";   [device]\n"
           ";   name = LINE1_RACK_A            ; your name for it (shown and saved in the CSV)\n"
           ";   ip = 10.1.1.20\n"
           ";   slots = 14                     ; optional: modules in the rack. Without it the\n"
           ";                                  ; rack is read until 3 empty slots in a row.\n"
           ";\n"
           "; Settings:\n"
           ";   timeout_ms       wait for each reply (100-30000)\n"
           ";   slot_timeout_ms  wait for each module through the backplane\n"
           ";   threads          devices read at the same time (1-32)\n"
           ";   read_modules     yes: read every slot of POINT racks\n"
           ";   trace            yes: write every request and reply to enip-scan.log, in hex\n"
           ";   find_range       the range Find devices last used\n"
           "\n"
           "[settings]\n"
           "timeout_ms = 1500\n"
           "slot_timeout_ms = 1000\n"
           "threads = 8\n"
           "read_modules = yes\n"
           "trace = yes\n"
           "find_range = \n";
}

bool scan_start(Scan& scan, const DeviceList& list, HWND notify, UINT message)
{
    scan.devices = list.devices;
    scan.reports.assign(list.devices.size(), DeviceReport());
    scan.finished.assign(list.devices.size(), 0);
    scan.next = 0;
    scan.done = 0;
    scan.probe = list.probe;
    scan.notify = notify;
    scan.notify_message = message;
    scan.thread_count = 0;
    scan.elapsed_ms = 0;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    scan.started_time = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    scan.started_tick = GetTickCount64();

    int wanted = list.threads;
    if (wanted > (int)list.devices.size())
    {
        wanted = (int)list.devices.size();
    }
    log_info("refresh: %d devices, %d threads", (int)list.devices.size(), wanted);
    if (wanted == 0)
    {
        scan.running = false;
        PostMessageW(notify, message, 0, 0);
        return true;
    }

    scan.running = true;
    for (int i = 0; i < wanted; i++)
    {
        HANDLE thread = CreateThread(nullptr, 0, scan_thread, &scan, 0, nullptr);
        if (thread == nullptr)
        {
            log_error("refresh: can't start thread %d (%lu)", i, GetLastError());
            continue;
        }
        scan.threads[scan.thread_count] = thread;
        scan.thread_count++;
    }
    if (scan.thread_count == 0)
    {
        scan.running = false;
        return false;
    }
    return true;
}

bool scan_check_finished(Scan& scan)
{
    if (!scan.running)
    {
        return false;
    }
    if (InterlockedCompareExchange(&scan.done, 0, 0) < (LONG)scan.devices.size())
    {
        return false;
    }
    scan_wait(scan);
    return true;
}

void scan_wait(Scan& scan)
{
    if (!scan.running)
    {
        return;
    }
    WaitForMultipleObjects((DWORD)scan.thread_count, scan.threads, TRUE, INFINITE);
    for (int i = 0; i < scan.thread_count; i++)
    {
        CloseHandle(scan.threads[i]);
        scan.threads[i] = nullptr;
    }
    scan.thread_count = 0;
    scan.running = false;
    scan.elapsed_ms = (int)(GetTickCount64() - scan.started_tick);
    log_info("refresh: done in %d ms", scan.elapsed_ms);
}

bool scan_expand_range(const std::string& text, std::vector<std::string>& out,
                       std::string& error)
{
    out.clear();
    std::string range = ini_trim(text);
    uint32_t first = 0;
    uint32_t last = 0;

    size_t slash = range.find('/');
    size_t dash = range.find('-');
    if (slash != std::string::npos)
    {
        uint32_t base = 0;
        int prefix = atoi(range.c_str() + slash + 1);
        if (!enip_parse_ip(range.substr(0, slash), base) || prefix < MIN_PREFIX ||
            prefix > MAX_PREFIX)
        {
            error = "use a.b.c.d/nn with nn from 20 to 32";
            return false;
        }
        uint32_t mask = prefix == 0 ? 0 : 0xFFFFFFFFu << (MAX_PREFIX - prefix);
        first = base & mask;
        last = first | ~mask;
    }
    else if (dash != std::string::npos)
    {
        std::string start = ini_trim(range.substr(0, dash));
        std::string end = ini_trim(range.substr(dash + 1));
        if (!enip_parse_ip(start, first))
        {
            error = "the start of the range isn't an address";
            return false;
        }
        if (end.find('.') == std::string::npos)
        {
            // "10.1.1.1-254": the last number only.
            int last_octet = atoi(end.c_str());
            if (end.empty() || last_octet < 0 || last_octet > 255)
            {
                error = "the end of the range isn't an address or a number up to 255";
                return false;
            }
            last = (first & 0xFFFFFF00u) | (uint32_t)last_octet;
        }
        else if (!enip_parse_ip(end, last))
        {
            error = "the end of the range isn't an address";
            return false;
        }
    }
    else if (enip_parse_ip(range, first))
    {
        last = first;
    }
    else
    {
        error = "use 10.1.1.1-10.1.1.254, 10.1.1.1-254 or 10.1.1.0/24";
        return false;
    }

    if (last < first)
    {
        error = "the range ends before it starts";
        return false;
    }
    if (last - first >= (uint32_t)MAX_RANGE_ADDRESSES)
    {
        error = "more than 4096 addresses";
        return false;
    }
    for (uint32_t address = first; address <= last; address++)
    {
        out.push_back(enip_ip_text(address));
        if (address == 0xFFFFFFFFu)
        {
            break;
        }
    }
    return true;
}

// Takes the next device until none are left.
static DWORD WINAPI scan_thread(LPVOID parameter)
{
    Scan* scan = (Scan*)parameter;
    for (;;)
    {
        LONG index = InterlockedIncrement(&scan->next) - 1;
        if (index >= (LONG)scan->devices.size())
        {
            break;
        }
        const DeviceEntry& device = scan->devices[index];
        ProbeSettings settings = scan->probe;
        settings.slots = device.slots;
        std::string reset;
        if (device.reset_counters)
        {
            probe_clear_port_counters(device.ip, settings, reset);
        }
        std::string connection_reset;
        if (device.reset_connections)
        {
            probe_clear_connection_counters(device.ip, settings, connection_reset);
        }
        probe_device(device.name, device.ip, settings, scan->reports[index]);
        scan->reports[index].connection_reset = connection_reset;
        scan->reports[index].counter_reset = reset;
        InterlockedExchange(&scan->finished[index], 1);
        InterlockedIncrement(&scan->done);
        PostMessageW(scan->notify, scan->notify_message, 0, 0);
    }
    return 0;
}

static int read_int(const IniFile& file, int section, const char* key, int fallback, int low,
                    int high, std::vector<std::string>& errors)
{
    std::string text = ini_get(file, section, key, "");
    if (text.empty())
    {
        return fallback;
    }
    char* end = nullptr;
    long value = strtol(text.c_str(), &end, 10);
    if (*end != '\0' || value < low || value > high)
    {
        char message[160];
        snprintf(message, sizeof(message), "%s = %s: use a whole number from %d to %d", key,
                 text.c_str(), low, high);
        errors.push_back(message);
        return fallback;
    }
    return (int)value;
}

static bool read_yes_no(const IniFile& file, int section, const char* key, bool fallback,
                        std::vector<std::string>& errors)
{
    std::string text = ini_get(file, section, key, "");
    if (text.empty())
    {
        return fallback;
    }
    if (ini_same_text(text, "yes") || ini_same_text(text, "true") || text == "1")
    {
        return true;
    }
    if (ini_same_text(text, "no") || ini_same_text(text, "false") || text == "0")
    {
        return false;
    }
    errors.push_back(std::string(key) + " = " + text + ": use yes or no");
    return fallback;
}
