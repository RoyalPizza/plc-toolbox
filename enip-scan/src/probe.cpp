#include "probe.hpp"

#include "cip.hpp"
#include "enip.hpp"
#include "log.hpp"

#include <windows.h>

#include <cstdio>

// Ethernet Link attributes (docs/cip/opener/cipethernetlink.h, wireshark packet-enip.c).
constexpr uint16_t LINK_SPEED = 1;
constexpr uint16_t LINK_FLAGS = 2;
constexpr uint16_t LINK_MAC = 3;
constexpr uint16_t LINK_INTERFACE_COUNTERS = 4;
constexpr uint16_t LINK_MEDIA_COUNTERS = 5;
constexpr uint16_t LINK_LABEL = 10;
constexpr uint16_t CLASS_MAX_INSTANCE = 2;
constexpr uint32_t MAX_LINK_INSTANCES = 8;
constexpr uint32_t FLAG_LINK_UP = 0x01;
constexpr uint32_t FLAG_FULL_DUPLEX = 0x02;

// DLR attributes (wireshark packet-enip.c, enip_attribute_vals).
constexpr uint16_t DLR_TOPOLOGY = 1;
constexpr uint16_t DLR_STATUS = 2;
constexpr uint16_t DLR_SUPERVISOR_STATUS = 3;
constexpr uint16_t DLR_RING_FAULTS = 5;
constexpr uint16_t DLR_LAST_ACTIVE_PORT_1 = 6;
constexpr uint16_t DLR_LAST_ACTIVE_PORT_2 = 7;
constexpr uint16_t DLR_ACTIVE_SUPERVISOR = 10;
constexpr uint16_t DLR_CAPABILITY = 12;

constexpr uint16_t CONNECTION_CPU = 11;

// The POINT Guard safety modules by the numbers in their Identity (1734-UM013 p.98).
struct SafetyModule
{
    const char* catalog;
    uint16_t device_type;
    uint16_t product_code;
};

constexpr uint16_t DEVICE_TYPE_SAFETY_DISCRETE = 35;
constexpr uint16_t DEVICE_TYPE_SAFETY_ANALOG = 42;
constexpr SafetyModule SAFETY_MODULES[] = {
    { "1734-IB8S", DEVICE_TYPE_SAFETY_DISCRETE, 15 },
    { "1734-OB8S", DEVICE_TYPE_SAFETY_DISCRETE, 16 },
    { "1734-OBV2S", DEVICE_TYPE_SAFETY_DISCRETE, 32 },
    { "1734-IE4S", DEVICE_TYPE_SAFETY_ANALOG, 1 },
};

// Products by the numbers they report in their Identity (what electronic keying checks), from
// a real site's devices.csv.
struct ProductId
{
    uint16_t vendor;
    uint16_t product_code;
};
constexpr uint16_t VENDOR_ROCKWELL = 1;
constexpr ProductId COUNTER_RESET_PRODUCTS[] = {
    { VENDOR_ROCKWELL, 196 }, // 1734-AENTR/C Ethernet Adapter
    { VENDOR_ROCKWELL, 20 },  // 843ES Safety Encoder
};
constexpr int EMPTY_SLOTS_TO_STOP = 3;
constexpr DWORD RETRY_WAIT_MS = 300; // before the second try at a device that didn't answer

// Identity status word bits (docs/cip/protocol-ethernet-ip.md 13.1).
constexpr uint16_t STATUS_OWNED = 0x0001;
constexpr uint16_t STATUS_CONFIGURED = 0x0004;
constexpr uint16_t STATUS_EXTENDED_MASK = 0x00F0;
constexpr int STATUS_EXTENDED_SHIFT = 4;
constexpr uint16_t STATUS_MINOR_RECOVERABLE = 0x0100;
constexpr uint16_t STATUS_MINOR_UNRECOVERABLE = 0x0200;
constexpr uint16_t STATUS_MAJOR_RECOVERABLE = 0x0400;
constexpr uint16_t STATUS_MAJOR_UNRECOVERABLE = 0x0800;
constexpr uint16_t STATUS_FAULT_BITS = 0x0F00;
constexpr uint32_t EXTENDED_FAULTED_CONNECTION = 2;

// Connection Manager counters that count failures: format, resource and other rejects, and
// timeouts (attributes 2, 3, 4 and 8).
constexpr int CONNECTION_FAILURE_COUNTERS[] = { 1, 2, 3, 7 };

constexpr const char* INTERFACE_COUNTER_NAMES[INTERFACE_COUNTER_COUNT] = {
    "In Octets",       "In Unicast Packets",  "In Non-Unicast Packets", "In Discards",
    "In Errors",       "In Unknown Protocols", "Out Octets",           "Out Unicast Packets",
    "Out Non-Unicast Packets", "Out Discards", "Out Errors",
};

constexpr const char* MEDIA_COUNTER_NAMES[MEDIA_COUNTER_COUNT] = {
    "Alignment Errors",    "FCS Errors",           "Single Collisions",  "Multiple Collisions",
    "SQE Test Errors",     "Deferred Transmissions", "Late Collisions",  "Excessive Collisions",
    "MAC Transmit Errors", "Carrier Sense Errors", "Frame Too Long",     "MAC Receive Errors",
};

constexpr const char* CONNECTION_COUNTER_NAMES[CONNECTION_COUNTER_COUNT] = {
    "Open Requests",  "Open Format Rejects",  "Open Resource Rejects", "Open Other Rejects",
    "Close Requests", "Close Format Rejects", "Close Other Rejects",   "Connection Timeouts",
};

constexpr const char* DLR_STATUS_NAMES[] = {
    "Normal", "Ring fault", "Unexpected loop", "Partial network fault", "Rapid fault/restore",
};

constexpr const char* DLR_ROLE_NAMES[] = {
    "Backup supervisor", "Active supervisor", "Ring node", "Non-DLR topology",
    "Can't support parameters",
};

constexpr const char* EXTENDED_STATUS_NAMES[] = {
    "self-test or unknown",
    "firmware update",
    "a faulted I/O connection",
    "no I/O connections",
    "bad configuration",
    "major fault",
    "I/O connection in run",
    "I/O connections idle",
};

// One device's session and the counts that go in its report.
struct Reader
{
    EnipSession session;
    DeviceReport* report = nullptr;
    bool lost = false; // the session broke; skip the rest
};

static bool request(Reader& reader, const std::vector<uint8_t>& message, CipReply& reply,
                    const char* what);
static bool get_attribute(Reader& reader, uint16_t class_id, uint32_t instance,
                          uint16_t attribute, CipReply& reply, const char* what);
static bool is_not_supported(const CipReply& reply);
static ReadValue read_number(Reader& reader, uint16_t class_id, uint32_t instance,
                             uint16_t attribute, int size, const char* what);
static bool parse_identity(const std::vector<uint8_t>& data, Identity& out);
static void read_identity(Reader& reader);
static void read_ports(Reader& reader);
static void read_port(Reader& reader, uint32_t instance, EthernetPort& port);
static void read_dlr(Reader& reader);
static void read_connections(Reader& reader);
static void read_modules(Reader& reader, const ProbeSettings& settings);
static void note_failure(Reader& reader, const char* what, const CipReply* reply);
static bool clear_counters(EnipSession& session, uint32_t instance, uint16_t attribute,
                           int count, std::string& result);

void probe_device(const std::string& name, const std::string& ip, const ProbeSettings& settings,
                  DeviceReport& report)
{
    report = DeviceReport();
    report.name = name;
    report.ip = ip;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    report.read_time = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    ULONGLONG started = GetTickCount64();

    Reader reader;
    reader.report = &report;
    if (!probe_open_session(reader.session, ip, settings))
    {
        report.result = ProbeResult::NO_ANSWER;
        report.error = reader.session.error;
        report.read_ms = (int)(GetTickCount64() - started);
        log_warning("%s %s: no answer after 2 tries: %s", ip.c_str(), name.c_str(),
                    report.error.c_str());
        return;
    }

    read_identity(reader);
    read_ports(reader);
    read_dlr(reader);
    read_connections(reader);
    if (settings.read_modules)
    {
        read_modules(reader, settings);
    }
    enip_close(reader.session);

    report.result = report.failed_requests == 0 ? ProbeResult::OK : ProbeResult::PARTIAL;
    report.read_ms = (int)(GetTickCount64() - started);
    log_info("%s %s: read in %d ms, %d requests, %d failed", ip.c_str(), name.c_str(),
             report.read_ms, report.requests, report.failed_requests);
}

bool probe_open_session(EnipSession& session, const std::string& ip,
                        const ProbeSettings& settings)
{
    if (enip_open(session, ip, settings.timeout_ms, settings.trace))
    {
        return true;
    }
    // The first contact with an address can be slow (the PC has to find it on the network
    // first, ARP), most of all when many devices are asked at once: one more try.
    log_warning("%s: first try: %s; trying again", ip.c_str(), session.error.c_str());
    Sleep(RETRY_WAIT_MS);
    if (enip_open(session, ip, settings.timeout_ms, settings.trace))
    {
        log_info("%s: answered on the second try", ip.c_str());
        return true;
    }
    return false;
}

bool probe_clear_port_counters(const std::string& ip, const ProbeSettings& settings,
                               std::string& result)
{
    EnipSession session;
    if (!probe_open_session(session, ip, settings))
    {
        result = "Not reset: " + session.error;
        log_warning("%s: port counter reset: %s", ip.c_str(), session.error.c_str());
        return false;
    }

    // How many ports: the class's max instance, as when reading.
    std::vector<uint8_t> message;
    cip_build_get_attribute(CIP_CLASS_ETHERNET_LINK, 0, CLASS_MAX_INSTANCE, message);
    CipReply reply;
    uint32_t ports = 0;
    if (enip_request(session, message, reply) && reply.general_status == CIP_STATUS_SUCCESS)
    {
        CipReader bytes = cip_reader(reply.data);
        ports = cip_read_u16(bytes);
    }
    if (ports < 1 || ports > MAX_LINK_INSTANCES)
    {
        enip_close(session);
        result = "Not reset: the device didn't say how many ports it has";
        log_warning("%s: port counter reset: no port count", ip.c_str());
        return false;
    }

    bool all = true;
    for (uint32_t instance = 1; instance <= ports && all; instance++)
    {
        all = clear_counters(session, instance, LINK_INTERFACE_COUNTERS, INTERFACE_COUNTER_COUNT,
                             result) &&
              clear_counters(session, instance, LINK_MEDIA_COUNTERS, MEDIA_COUNTER_COUNT, result);
    }
    enip_close(session);
    if (all)
    {
        result = "Cleared " + std::to_string(ports) + (ports == 1 ? " port" : " ports");
        log_info("%s: port counters cleared on %u ports", ip.c_str(), ports);
    }
    return all;
}

bool probe_clear_connection_counters(const std::string& ip, const ProbeSettings& settings,
                                     std::string& result)
{
    EnipSession session;
    if (!probe_open_session(session, ip, settings))
    {
        result = "Not reset: " + session.error;
        log_warning("%s: connection counter reset: %s", ip.c_str(), session.error.c_str());
        return false;
    }

    int cleared = 0;
    std::string refused;
    for (int i = 0; i < CONNECTION_COUNTER_COUNT; i++)
    {
        std::vector<uint8_t> message;
        CipReply reply;
        uint16_t attribute = (uint16_t)(i + 1);
        cip_build_get_attribute(CIP_CLASS_CONNECTION_MANAGER, 1, attribute, message);
        bool answered = enip_request(session, message, reply);
        if (answered && reply.general_status != CIP_STATUS_SUCCESS)
        {
            continue; // the device doesn't have this counter
        }
        CipReader bytes = cip_reader(reply.data);
        uint32_t before = cip_read_u16(bytes);

        std::string reason;
        if (answered)
        {
            cip_build_zero_counter(CIP_CLASS_CONNECTION_MANAGER, 1, attribute, message);
            answered = enip_request(session, message, reply);
        }
        if (answered && reply.general_status != CIP_STATUS_SUCCESS)
        {
            reason = cip_status_text(reply);
            log_info("%s: %s: writing zero refused: %s; trying Get_And_Clear", ip.c_str(),
                     probe_connection_counter_name(i), reason.c_str());
            cip_build_get_and_clear(CIP_CLASS_CONNECTION_MANAGER, 1, attribute, message);
            answered = enip_request(session, message, reply);
        }
        if (!answered)
        {
            enip_close(session);
            result = "Not reset: " + session.error;
            log_warning("%s: connection counter reset stopped at %s: %s", ip.c_str(),
                        probe_connection_counter_name(i), session.error.c_str());
            return false;
        }
        if (reply.general_status != CIP_STATUS_SUCCESS)
        {
            log_warning("%s: %s reset refused: %s", ip.c_str(), probe_connection_counter_name(i),
                        cip_status_text(reply).c_str());
            refused = refused.empty() ? reason : refused;
            continue;
        }
        cleared++;
        log_info("%s: %s was %u before the reset", ip.c_str(), probe_connection_counter_name(i),
                 before);
    }
    enip_close(session);

    if (!refused.empty())
    {
        result = "Refused: " + refused;
        if (cleared > 0)
        {
            result += " (" + std::to_string(cleared) + " counters were cleared)";
        }
        return false;
    }
    if (cleared == 0)
    {
        result = "Not reset: the device has no connection counters";
        return false;
    }
    result = "Cleared " + std::to_string(cleared) + " counters";
    return true;
}

bool probe_can_reset_connections(const DeviceReport& report)
{
    if (!report.identity.valid || report.identity.vendor != VENDOR_ROCKWELL)
    {
        return false;
    }
    for (const ReadValue& counter : report.connections)
    {
        if (counter.valid)
        {
            return true;
        }
    }
    return false;
}

bool probe_can_reset_counters(const Identity& identity)
{
    if (!identity.valid)
    {
        return false;
    }
    for (const ProductId& product : COUNTER_RESET_PRODUCTS)
    {
        if (identity.vendor == product.vendor && identity.product_code == product.product_code)
        {
            return true;
        }
    }
    // Other series of the adapter report other product codes: their catalog name still says.
    return probe_is_point_adapter(identity);
}

bool probe_is_safety_module(const Identity& identity)
{
    return identity.valid && identity.vendor == VENDOR_ROCKWELL &&
           (identity.device_type == DEVICE_TYPE_SAFETY_DISCRETE ||
            identity.device_type == DEVICE_TYPE_SAFETY_ANALOG ||
            probe_safety_catalog(identity)[0] != 0);
}

const char* probe_safety_catalog(const Identity& identity)
{
    if (!identity.valid || identity.vendor != VENDOR_ROCKWELL)
    {
        return "";
    }
    for (const SafetyModule& module : SAFETY_MODULES)
    {
        bool numbers = identity.device_type == module.device_type &&
                       identity.product_code == module.product_code;
        if (numbers || identity.product_name.find(module.catalog) != std::string::npos)
        {
            return module.catalog;
        }
    }
    return "";
}

bool probe_is_point_adapter(const Identity& identity)
{
    return identity.valid && identity.vendor == VENDOR_ROCKWELL &&
           identity.product_name.rfind("1734-AENT", 0) == 0;
}

const char* probe_interface_counter_name(InterfaceCounter counter)
{
    return INTERFACE_COUNTER_NAMES[(int)counter];
}

const char* probe_media_counter_name(MediaCounter counter)
{
    return MEDIA_COUNTER_NAMES[(int)counter];
}

const char* probe_connection_counter_name(int index)
{
    if (index < 0 || index >= CONNECTION_COUNTER_COUNT)
    {
        return "";
    }
    return CONNECTION_COUNTER_NAMES[index];
}

const char* probe_dlr_topology_text(uint32_t value)
{
    switch (value)
    {
        case 0:
            return "Linear";
        case 1:
            return "Ring";
    }
    return "Unknown";
}

const char* probe_dlr_status_text(uint32_t value)
{
    if (value >= sizeof(DLR_STATUS_NAMES) / sizeof(DLR_STATUS_NAMES[0]))
    {
        return "Unknown";
    }
    return DLR_STATUS_NAMES[value];
}

const char* probe_dlr_role_text(uint32_t value)
{
    if (value >= sizeof(DLR_ROLE_NAMES) / sizeof(DLR_ROLE_NAMES[0]))
    {
        return "Unknown";
    }
    return DLR_ROLE_NAMES[value];
}

const char* probe_result_text(ProbeResult result)
{
    switch (result)
    {
        case ProbeResult::NOT_READ:
            return "Not read";
        case ProbeResult::OK:
            return "OK";
        case ProbeResult::PARTIAL:
            return "Partial";
        case ProbeResult::NO_ANSWER:
            return "No answer";
    }
    return "";
}

std::string probe_identity_status_text(uint16_t status)
{
    std::string text;
    text += (status & STATUS_OWNED) != 0 ? "owned" : "not owned";
    if ((status & STATUS_CONFIGURED) != 0)
    {
        text += ", configured";
    }
    uint32_t extended = (uint32_t)((status & STATUS_EXTENDED_MASK) >> STATUS_EXTENDED_SHIFT);
    if (extended < sizeof(EXTENDED_STATUS_NAMES) / sizeof(EXTENDED_STATUS_NAMES[0]))
    {
        text += ", ";
        text += EXTENDED_STATUS_NAMES[extended];
    }
    if ((status & STATUS_MINOR_RECOVERABLE) != 0)
    {
        text += ", MINOR FAULT (recoverable)";
    }
    if ((status & STATUS_MINOR_UNRECOVERABLE) != 0)
    {
        text += ", MINOR FAULT (unrecoverable)";
    }
    if ((status & STATUS_MAJOR_RECOVERABLE) != 0)
    {
        text += ", MAJOR FAULT (recoverable)";
    }
    if ((status & STATUS_MAJOR_UNRECOVERABLE) != 0)
    {
        text += ", MAJOR FAULT (unrecoverable)";
    }
    return text;
}

bool probe_identity_faulted(uint16_t status)
{
    uint32_t extended = (uint32_t)((status & STATUS_EXTENDED_MASK) >> STATUS_EXTENDED_SHIFT);
    return (status & STATUS_FAULT_BITS) != 0 || extended == EXTENDED_FAULTED_CONNECTION;
}

std::string probe_mac_text(const std::array<uint8_t, MAC_SIZE>& mac)
{
    char text[24];
    snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    return text;
}

std::string probe_link_text(const EthernetPort& port)
{
    if (!port.flags.valid)
    {
        return "?";
    }
    if ((port.flags.value & FLAG_LINK_UP) == 0)
    {
        return "link down";
    }
    char text[40];
    snprintf(text, sizeof(text), "%uM %s", port.speed.valid ? port.speed.value : 0,
             (port.flags.value & FLAG_FULL_DUPLEX) != 0 ? "full" : "HALF");
    return text;
}

uint64_t probe_port_error_total(const EthernetPort& port)
{
    uint64_t total = 0;
    if (port.has_interface_counters)
    {
        total += port.interface_counters[(int)InterfaceCounter::IN_DISCARDS];
        total += port.interface_counters[(int)InterfaceCounter::IN_ERRORS];
        total += port.interface_counters[(int)InterfaceCounter::OUT_DISCARDS];
        total += port.interface_counters[(int)InterfaceCounter::OUT_ERRORS];
    }
    if (port.has_media_counters)
    {
        for (int i = 0; i < MEDIA_COUNTER_COUNT; i++)
        {
            // Deferred transmissions are normal on a busy half-duplex link, not errors.
            if (i != (int)MediaCounter::DEFERRED_TRANSMISSIONS)
            {
                total += port.media_counters[i];
            }
        }
    }
    return total;
}

bool probe_has_problem(const DeviceReport& report)
{
    if (report.result != ProbeResult::OK)
    {
        return true;
    }
    if (report.identity.valid && probe_identity_faulted(report.identity.status))
    {
        return true;
    }
    if (report.dlr.network_status.valid && report.dlr.network_status.value != 0)
    {
        return true;
    }
    for (const EthernetPort& port : report.ports)
    {
        if (probe_port_error_total(port) > 0)
        {
            return true;
        }
        if (port.flags.valid && (port.flags.value & FLAG_LINK_UP) != 0 &&
            (port.flags.value & FLAG_FULL_DUPLEX) == 0)
        {
            return true;
        }
    }
    for (int index : CONNECTION_FAILURE_COUNTERS)
    {
        if (report.connections[index].valid && report.connections[index].value > 0)
        {
            return true;
        }
    }
    for (const ModuleSlot& module : report.modules)
    {
        if (!module.identity.valid || probe_identity_faulted(module.identity.status))
        {
            return true;
        }
    }
    return false;
}

// Sends one request. False if the session failed (then the rest of the device is skipped) or
// the device answered with an error; reply holds the status either way.
static bool request(Reader& reader, const std::vector<uint8_t>& message, CipReply& reply,
                    const char* what)
{
    if (reader.lost)
    {
        return false;
    }
    reader.report->requests++;
    if (!enip_request(reader.session, message, reply))
    {
        reader.lost = true;
        note_failure(reader, what, nullptr);
        return false;
    }
    if (reply.general_status != CIP_STATUS_SUCCESS)
    {
        if (!is_not_supported(reply))
        {
            note_failure(reader, what, &reply);
        }
        return false;
    }
    return true;
}

static bool get_attribute(Reader& reader, uint16_t class_id, uint32_t instance,
                          uint16_t attribute, CipReply& reply, const char* what)
{
    std::vector<uint8_t> message;
    cip_build_get_attribute(class_id, instance, attribute, message);
    return request(reader, message, reply, what);
}

// The device doesn't have this object or attribute: expected, not a failure.
static bool is_not_supported(const CipReply& reply)
{
    switch (reply.general_status)
    {
        case CIP_STATUS_PATH_DESTINATION_UNKNOWN:
        case CIP_STATUS_SERVICE_NOT_SUPPORTED:
        case CIP_STATUS_ATTRIBUTE_NOT_SUPPORTED:
        case CIP_STATUS_OBJECT_DOES_NOT_EXIST:
            return true;
    }
    return false;
}

// A 1, 2 or 4 byte unsigned attribute.
static ReadValue read_number(Reader& reader, uint16_t class_id, uint32_t instance,
                             uint16_t attribute, int size, const char* what)
{
    ReadValue result;
    CipReply reply;
    if (!get_attribute(reader, class_id, instance, attribute, reply, what))
    {
        return result;
    }
    CipReader bytes = cip_reader(reply.data);
    switch (size)
    {
        case 1:
            result.value = cip_read_u8(bytes);
            break;
        case 2:
            result.value = cip_read_u16(bytes);
            break;
        default:
            result.value = cip_read_u32(bytes);
            break;
    }
    result.valid = bytes.ok;
    return result;
}

// Get_Attributes_All on Identity: attributes 1 to 7 in order.
static bool parse_identity(const std::vector<uint8_t>& data, Identity& out)
{
    out = Identity();
    CipReader bytes = cip_reader(data);
    out.vendor = cip_read_u16(bytes);
    out.device_type = cip_read_u16(bytes);
    out.product_code = cip_read_u16(bytes);
    out.revision_major = cip_read_u8(bytes);
    out.revision_minor = cip_read_u8(bytes);
    out.status = cip_read_u16(bytes);
    out.serial = cip_read_u32(bytes);
    out.product_name = cip_read_short_string(bytes);
    out.valid = bytes.ok;
    return out.valid;
}

static void read_identity(Reader& reader)
{
    std::vector<uint8_t> message;
    cip_build_get_all(CIP_CLASS_IDENTITY, 1, message);
    CipReply reply;
    if (request(reader, message, reply, "identity") &&
        !parse_identity(reply.data, reader.report->identity))
    {
        note_failure(reader, "identity (short reply)", nullptr);
    }
}

// The number of ports comes from the class's max instance; if the device won't say, instances
// are tried until one doesn't exist.
static void read_ports(Reader& reader)
{
    ReadValue max_instance =
        read_number(reader, CIP_CLASS_ETHERNET_LINK, 0, CLASS_MAX_INSTANCE, 2, "port count");
    uint32_t last = MAX_LINK_INSTANCES;
    if (max_instance.valid && max_instance.value >= 1 && max_instance.value <= MAX_LINK_INSTANCES)
    {
        last = max_instance.value;
    }

    for (uint32_t instance = 1; instance <= last && !reader.lost; instance++)
    {
        EthernetPort port;
        port.instance = (int)instance;
        read_port(reader, instance, port);
        if (!port.speed.valid && !port.flags.valid && !port.has_mac)
        {
            break; // no such instance
        }
        reader.report->ports.push_back(port);
    }
}

static void read_port(Reader& reader, uint32_t instance, EthernetPort& port)
{
    port.speed = read_number(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_SPEED, 4, "speed");
    port.flags = read_number(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_FLAGS, 4, "flags");
    if (!port.speed.valid && !port.flags.valid)
    {
        return;
    }

    CipReply reply;
    if (get_attribute(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_MAC, reply, "MAC"))
    {
        CipReader bytes = cip_reader(reply.data);
        cip_read_bytes(bytes, port.mac.data(), MAC_SIZE);
        port.has_mac = bytes.ok;
    }
    if (get_attribute(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_INTERFACE_COUNTERS, reply,
                      "interface counters"))
    {
        CipReader bytes = cip_reader(reply.data);
        for (uint32_t& counter : port.interface_counters)
        {
            counter = cip_read_u32(bytes);
        }
        port.has_interface_counters = bytes.ok;
    }
    if (get_attribute(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_MEDIA_COUNTERS, reply,
                      "media counters"))
    {
        CipReader bytes = cip_reader(reply.data);
        for (uint32_t& counter : port.media_counters)
        {
            counter = cip_read_u32(bytes);
        }
        port.has_media_counters = bytes.ok;
    }
    if (get_attribute(reader, CIP_CLASS_ETHERNET_LINK, instance, LINK_LABEL, reply, "label"))
    {
        CipReader bytes = cip_reader(reply.data);
        port.label = cip_read_short_string(bytes);
    }
}

static void read_dlr(Reader& reader)
{
    DlrState& dlr = reader.report->dlr;
    dlr.topology = read_number(reader, CIP_CLASS_DLR, 1, DLR_TOPOLOGY, 1, "ring topology");
    if (!dlr.topology.valid)
    {
        return; // no DLR object
    }
    dlr.network_status = read_number(reader, CIP_CLASS_DLR, 1, DLR_STATUS, 1, "ring status");
    dlr.supervisor_status =
        read_number(reader, CIP_CLASS_DLR, 1, DLR_SUPERVISOR_STATUS, 1, "ring role");
    dlr.ring_faults = read_number(reader, CIP_CLASS_DLR, 1, DLR_RING_FAULTS, 2, "ring faults");
    dlr.capability = read_number(reader, CIP_CLASS_DLR, 1, DLR_CAPABILITY, 4, "ring capability");

    CipReply reply;
    if (get_attribute(reader, CIP_CLASS_DLR, 1, DLR_ACTIVE_SUPERVISOR, reply, "ring supervisor"))
    {
        CipReader bytes = cip_reader(reply.data);
        dlr.supervisor_ip = cip_read_u32(bytes);
        cip_read_bytes(bytes, dlr.supervisor_mac.data(), MAC_SIZE);
        dlr.has_supervisor = bytes.ok;
    }

    const uint16_t last_active[2] = { DLR_LAST_ACTIVE_PORT_1, DLR_LAST_ACTIVE_PORT_2 };
    bool all = true;
    for (int side = 0; side < 2; side++)
    {
        if (!get_attribute(reader, CIP_CLASS_DLR, 1, last_active[side], reply, "last active"))
        {
            all = false;
            continue;
        }
        CipReader bytes = cip_reader(reply.data);
        dlr.last_active_ip[side] = cip_read_u32(bytes);
        cip_read_bytes(bytes, dlr.last_active_mac[side].data(), MAC_SIZE);
        all = all && bytes.ok;
    }
    dlr.has_last_active = all;
}

static void read_connections(Reader& reader)
{
    for (int i = 0; i < CONNECTION_COUNTER_COUNT; i++)
    {
        reader.report->connections[i] =
            read_number(reader, CIP_CLASS_CONNECTION_MANAGER, 1, (uint16_t)(i + 1), 2,
                        CONNECTION_COUNTER_NAMES[i]);
        if (i == 0 && !reader.report->connections[0].valid)
        {
            return; // no counters on this device
        }
    }
    reader.report->cpu =
        read_number(reader, CIP_CLASS_CONNECTION_MANAGER, 1, CONNECTION_CPU, 2, "CPU");
}

// Each slot's Identity, routed through the adapter's backplane. A slot that doesn't answer is
// kept (its error says why) unless it is part of the empty run at the end of the rack.
static void read_modules(Reader& reader, const ProbeSettings& settings)
{
    std::vector<ModuleSlot>& modules = reader.report->modules;
    int last_slot = settings.slots > 0 ? settings.slots : MAX_SLOTS;
    int empty_run = 0;
    std::vector<uint8_t> embedded;
    cip_build_get_all(CIP_CLASS_IDENTITY, 1, embedded);

    for (int slot = 1; slot <= last_slot && !reader.lost; slot++)
    {
        std::vector<uint8_t> message;
        cip_build_unconnected_send(embedded, CIP_PORT_BACKPLANE, (uint8_t)slot,
                                   settings.slot_timeout_ms, message);
        ModuleSlot module;
        module.slot = slot;

        CipReply reply;
        reader.report->requests++;
        if (!enip_request(reader.session, message, reply))
        {
            reader.lost = true;
            note_failure(reader, "module", nullptr);
            break;
        }
        if (reply.general_status == CIP_STATUS_SUCCESS && parse_identity(reply.data, module.identity))
        {
            empty_run = 0;
        }
        else
        {
            module.error = cip_status_text(reply);
            empty_run++;
        }
        modules.push_back(module);

        if (settings.slots == 0 && empty_run >= EMPTY_SLOTS_TO_STOP)
        {
            break;
        }
    }

    // With no slot count given, the empty run that ended the scan is the end of the rack.
    if (settings.slots == 0)
    {
        while (!modules.empty() && !modules.back().identity.valid)
        {
            modules.pop_back();
        }
    }
}

// One Get_And_Clear. The counts it returns are what the counters held just before: logged, so
// a reset never loses them.
static bool clear_counters(EnipSession& session, uint32_t instance, uint16_t attribute,
                           int count, std::string& result)
{
    std::vector<uint8_t> message;
    cip_build_get_and_clear(CIP_CLASS_ETHERNET_LINK, instance, attribute, message);
    CipReply reply;
    const char* what = attribute == LINK_INTERFACE_COUNTERS ? "interface" : "media";
    if (!enip_request(session, message, reply))
    {
        result = "Not reset: " + session.error;
        log_warning("%s: port %u %s counter reset: %s", session.ip.c_str(), instance, what,
                    session.error.c_str());
        return false;
    }
    if (reply.general_status != CIP_STATUS_SUCCESS)
    {
        result = "Refused: " + cip_status_text(reply);
        log_warning("%s: port %u %s counter reset refused: %s", session.ip.c_str(), instance,
                    what, cip_status_text(reply).c_str());
        return false;
    }

    std::string counts;
    CipReader bytes = cip_reader(reply.data);
    for (int i = 0; i < count; i++)
    {
        counts += " " + std::to_string(cip_read_u32(bytes));
    }
    log_info("%s: port %u %s counters before reset:%s", session.ip.c_str(), instance, what,
             counts.c_str());
    return true;
}

static void note_failure(Reader& reader, const char* what, const CipReply* reply)
{
    reader.report->failed_requests++;
    std::string reason = reply != nullptr ? cip_status_text(*reply) : reader.session.error;
    if (reader.report->error.empty())
    {
        reader.report->error = std::string(what) + ": " + reason;
    }
    log_warning("%s: %s: %s", reader.session.ip.c_str(), what, reason.c_str());
}
