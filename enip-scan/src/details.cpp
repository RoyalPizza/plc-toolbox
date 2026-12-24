#include "details.hpp"

#include "cip.hpp"
#include "enip.hpp"
#include "log.hpp"

#include <windows.h>

#include <cstring>

// The fault causes, per 1734-UM013 Appendix B. Index = the code the module returns.
constexpr const char* SAFETY_INPUT_CAUSES[] = {
    "No error",
    "Configuration invalid",
    "External test signal error",
    "Internal input error",
    "Discrepancy error",
    "Error in the other dual channel input",
};

constexpr const char* TEST_OUTPUT_CAUSES[] = {
    "No error",
    "Configuration invalid",
    "Overload detected",
    "Cross circuit detected",
    "",
    "Output ON error",
    "Undercurrent detected for muting lamp",
};

constexpr const char* SAFETY_OUTPUT_CAUSES[] = {
    "No error",
    "Configuration invalid",
    "Over current detected",
    "Short circuit detected",
    "Output ON error",
    "Error in the other dual channel output",
    "",
    "",
    "Dual channel violation",
    "Short circuit detected at safety output",
};

// 1734-IE4S: 1 is no error (0 is reserved); 100 and up are module faults.
constexpr const char* ANALOG_INPUT_CAUSES[] = {
    "Reserved",
    "No error",
    "Signal overrange",
    "Signal underrange",
    "Signal test failure",
    "Dual-channel discrepancy",
    "Error in the other dual-channel input",
};
constexpr int ANALOG_MODULE_FAULTS_FROM = 100;

enum class CauseTable
{
    SAFETY_INPUT,
    TEST_OUTPUT,
    SAFETY_OUTPUT,
    ANALOG_INPUT,
};

// What to read from one kind of safety module: its diagnostic object, how many points, and
// which code means no error.
struct SafetyRead
{
    const char* catalog;    // as probe_safety_catalog gives it
    const char* kind;       // shown in the window
    bool test_output;       // the IB8S test outputs
    uint16_t class_id;
    int points;
    uint16_t attribute;
    int ok_code;
    CauseTable causes;
};

// 1734-UM013 Tables 25 to 29 (pp.125-126). An IB8S has two rows: inputs and test outputs.
constexpr SafetyRead SAFETY_READS[] = {
    { "1734-IB8S", "Safety input", false, 0x3D, 8, 0x6E, 0, CauseTable::SAFETY_INPUT },
    { "1734-IB8S", "Safety input", true, 0x09, 4, 0x76, 0, CauseTable::TEST_OUTPUT },
    { "1734-OB8S", "Safety output", false, 0x3B, 8, 0x6E, 0, CauseTable::SAFETY_OUTPUT },
    { "1734-OBV2S", "Safety output", false, 0x3B, 4, 0x6E, 0, CauseTable::SAFETY_OUTPUT },
    { "1734-IE4S", "Safety analog input", false, 0x49, 4, 0x06, 1, CauseTable::ANALOG_INPUT },
};

static void read_safety_module(EnipSession& session, const ModuleSlot& module,
                               const ProbeSettings& settings, volatile LONG* cancel, bool& lost,
                               SafetyModuleDetails& out);
static bool cancelled(volatile LONG* cancel);
static DWORD WINAPI details_thread(LPVOID parameter);

void details_read(const DeviceReport& report, const ProbeSettings& settings,
                  DeviceDetails& details, volatile LONG* cancel)
{
    details = DeviceDetails();
    details.ip = report.ip;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    details.read_time = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    ULONGLONG started = GetTickCount64();

    if (!details_has_product_data(report))
    {
        return;
    }
    EnipSession session;
    if (!probe_open_session(session, report.ip, settings))
    {
        details.error = session.error;
        details.read_ms = (int)(GetTickCount64() - started);
        return;
    }
    bool lost = false;
    for (const ModuleSlot& module : report.modules)
    {
        if (cancelled(cancel))
        {
            details.error = "stopped (another Details read was asked for)";
            break;
        }
        if (details_safety_kind(probe_safety_catalog(module.identity))[0] == 0)
        {
            continue;
        }
        SafetyModuleDetails safety;
        safety.slot = module.slot;
        safety.product = module.identity.product_name;
        read_safety_module(session, module, settings, cancel, lost, safety);
        details.safety_modules.push_back(safety);
    }
    enip_close(session);
    details.read_ms = (int)(GetTickCount64() - started);
    log_info("%s: details read in %d ms, %d safety modules", report.ip.c_str(), details.read_ms,
             (int)details.safety_modules.size());
}

bool details_start(DetailsJob& job, const DeviceReport& report, const ProbeSettings& settings,
                   HWND notify, UINT message)
{
    if (job.running)
    {
        return false;
    }
    job.report = report;
    job.settings = settings;
    job.details = DeviceDetails();
    job.notify = notify;
    job.notify_message = message;
    job.finished = 0;
    job.cancel = 0;
    job.thread = CreateThread(nullptr, 0, details_thread, &job, 0, nullptr);
    if (job.thread == nullptr)
    {
        log_error("details: can't start a thread (%lu)", GetLastError());
        return false;
    }
    job.running = true;
    return true;
}

bool details_check_finished(DetailsJob& job)
{
    if (!job.running || InterlockedCompareExchange(&job.finished, 0, 0) == 0)
    {
        return false;
    }
    details_wait(job);
    return true;
}

void details_cancel(DetailsJob& job)
{
    if (!job.running)
    {
        return;
    }
    InterlockedExchange(&job.cancel, 1);
    details_wait(job);
}

void details_wait(DetailsJob& job)
{
    if (!job.running)
    {
        return;
    }
    WaitForSingleObject(job.thread, INFINITE);
    CloseHandle(job.thread);
    job.thread = nullptr;
    job.running = false;
}

bool details_has_product_data(const DeviceReport& report)
{
    for (const ModuleSlot& module : report.modules)
    {
        if (details_safety_kind(probe_safety_catalog(module.identity))[0] != 0)
        {
            return true;
        }
    }
    return false;
}

const char* details_safety_kind(const std::string& catalog)
{
    for (const SafetyRead& read : SAFETY_READS)
    {
        if (catalog == read.catalog)
        {
            return read.kind;
        }
    }
    return "";
}

std::string details_fault_text(const std::string& catalog, bool test_output, int code)
{
    for (const SafetyRead& read : SAFETY_READS)
    {
        if (catalog != read.catalog || read.test_output != test_output)
        {
            continue;
        }
        const char* const* names = nullptr;
        int count = 0;
        switch (read.causes)
        {
            case CauseTable::SAFETY_INPUT:
                names = SAFETY_INPUT_CAUSES;
                count = (int)(sizeof(SAFETY_INPUT_CAUSES) / sizeof(SAFETY_INPUT_CAUSES[0]));
                break;
            case CauseTable::TEST_OUTPUT:
                names = TEST_OUTPUT_CAUSES;
                count = (int)(sizeof(TEST_OUTPUT_CAUSES) / sizeof(TEST_OUTPUT_CAUSES[0]));
                break;
            case CauseTable::SAFETY_OUTPUT:
                names = SAFETY_OUTPUT_CAUSES;
                count = (int)(sizeof(SAFETY_OUTPUT_CAUSES) / sizeof(SAFETY_OUTPUT_CAUSES[0]));
                break;
            case CauseTable::ANALOG_INPUT:
                names = ANALOG_INPUT_CAUSES;
                count = (int)(sizeof(ANALOG_INPUT_CAUSES) / sizeof(ANALOG_INPUT_CAUSES[0]));
                if (code >= ANALOG_MODULE_FAULTS_FROM)
                {
                    return "Module fault " + std::to_string(code) + " (see 1734-UM013 Table 29)";
                }
                break;
        }
        if (code >= 0 && code < count && names[code][0] != 0)
        {
            return names[code];
        }
        return "Code " + std::to_string(code);
    }
    return "Code " + std::to_string(code);
}

// Every point of one module: Get_Attribute_Single on its diagnostic object, instance point+1,
// routed through the adapter's backplane to its slot.
static void read_safety_module(EnipSession& session, const ModuleSlot& module,
                               const ProbeSettings& settings, volatile LONG* cancel, bool& lost,
                               SafetyModuleDetails& out)
{
    std::string catalog = probe_safety_catalog(module.identity);
    for (const SafetyRead& read : SAFETY_READS)
    {
        if (catalog != read.catalog)
        {
            continue;
        }
        for (int point = 0; point < read.points; point++)
        {
            PointFault fault;
            fault.point = point;
            fault.test_output = read.test_output;

            std::vector<uint8_t> embedded;
            cip_build_get_attribute(read.class_id, (uint32_t)(point + 1), read.attribute,
                                    embedded);
            std::vector<uint8_t> message;
            cip_build_unconnected_send(embedded, CIP_PORT_BACKPLANE, (uint8_t)module.slot,
                                       settings.slot_timeout_ms, message);
            CipReply reply;
            if (lost || cancelled(cancel))
            {
                fault.text = lost ? "Not read: the device stopped answering" : "Not read: stopped";
            }
            else if (!enip_request(session, message, reply))
            {
                // The connection can't be trusted after this (a late reply would answer the
                // next request), so the rest of the points aren't asked.
                fault.text = "No reply: " + session.error;
                lost = true;
            }
            else if (reply.general_status != CIP_STATUS_SUCCESS)
            {
                fault.text = "Not read: " + cip_status_text(reply);
            }
            else
            {
                CipReader bytes = cip_reader(reply.data);
                fault.code = cip_read_u8(bytes);
                fault.valid = bytes.ok;
                fault.text = fault.valid
                                 ? details_fault_text(catalog, read.test_output, fault.code)
                                 : "Not read: short reply";
                // Report "no error" as 0 for every kind (the IE4S uses 1 for it, and its 0 means
                // reserved, which is not fine).
                if (fault.valid && read.ok_code != 0)
                {
                    fault.code = fault.code == read.ok_code ? 0 : (fault.code == 0 ? -1 : fault.code);
                }
            }
            out.points.push_back(fault);
        }
    }
}

static bool cancelled(volatile LONG* cancel)
{
    return cancel != nullptr && InterlockedCompareExchange(cancel, 0, 0) != 0;
}

static DWORD WINAPI details_thread(LPVOID parameter)
{
    DetailsJob* job = (DetailsJob*)parameter;
    details_read(job->report, job->settings, job->details, &job->cancel);
    InterlockedExchange(&job->finished, 1);
    PostMessageW(job->notify, job->notify_message, 0, 0);
    return 0;
}
