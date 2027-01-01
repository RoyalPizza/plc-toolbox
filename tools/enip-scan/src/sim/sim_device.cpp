#include "sim/sim_device.hpp"

#include "log.hpp"

#include <cstdio>

constexpr int SUCCESS = 0x00;
constexpr int CONNECTION_FAILURE = 0x01;
constexpr int PATH_SEGMENT_ERROR = 0x04;
constexpr int PATH_DESTINATION_UNKNOWN = 0x05;
constexpr int SERVICE_NOT_SUPPORTED = 0x08;
constexpr int INVALID_ATTRIBUTE_VALUE = 0x09;
constexpr int ATTRIBUTE_NOT_SETTABLE = 0x0E;
constexpr int ATTRIBUTE_NOT_SUPPORTED = 0x14;
constexpr int OBJECT_DOES_NOT_EXIST = 0x16;

constexpr int GET_ATTRIBUTES_ALL = 0x01;
constexpr int GET_ATTRIBUTE_SINGLE = 0x0E;
constexpr int SET_ATTRIBUTE_SINGLE = 0x10;
constexpr int GET_AND_CLEAR = 0x4C;
constexpr int UNCONNECTED_SEND = 0x52;

constexpr int CLASS_IDENTITY = 0x01;
constexpr int CLASS_CONNECTION_MANAGER = 0x06;
constexpr int CLASS_RING = 0x47;
constexpr int CLASS_ETHERNET_LINK = 0xF6;

constexpr uint32_t BAD_PORT = 0x0311;       // extended status: invalid port in the route
constexpr uint32_t NO_SLOT_ANSWER = 0x0204; // extended status: unconnected request timed out

constexpr uint32_t ENIP_PORT = 44818;
constexpr uint32_t ADDRESS_FAMILY_INET = 2;
constexpr uint8_t STATE_OPERATIONAL = 3;
constexpr uint16_t STATUS_OWNED_RUN = 0x0065;
constexpr uint32_t RING_CAPABILITY = 0x82;
// A switch as ring supervisor may report no IP: only this made-up MAC.
constexpr uint8_t SUPERVISOR[] = { 0, 0, 0, 0, 0x02, 0x00, 0x00, 0xAA, 0x00, 0x01 };

constexpr int CODE_IB8S = 15; // 1734-UM013 p.98
constexpr int CODE_OB8S = 16;
constexpr int DEVICE_TYPE_SAFETY = 35;
constexpr int DEVICE_TYPE_POINT_IO = 7;
constexpr const char* ADAPTER_NAME = "1734-AENTR/C Ethernet Adapter";

// POINT Guard diagnostic objects (1734-UM013 Tables 25-27).
struct SafetyObject
{
    int product_code;
    int class_id;
    int attribute;
    int points;
};
constexpr SafetyObject SAFETY_OBJECTS[] = {
    { CODE_IB8S, 0x3D, 0x6E, 8 },
    { CODE_IB8S, 0x09, 0x76, 4 },
    { CODE_OB8S, 0x3B, 0x6E, 8 },
};

// A request path's logical segments; -1 for those not in it.
struct Path
{
    int class_id = -1;
    int instance = -1;
    int attribute = -1;
};

static std::string make_identity(int vendor, int device_type, int product_code, int major,
                                 int minor, int status, uint32_t serial, const char* name);
static SimModule make_module(const char* name, int code, uint32_t serial, int device_type);
static SimModule make_safety_module(int code, uint32_t serial);
static std::vector<SimModule> make_rack();
static SimPort make_port(uint32_t maker, uint32_t number, const char* label);
static SimDevice make_adapter(const char* ip, uint32_t serial, uint32_t mac_number, uint16_t cpu);
static void put_short_string(std::string& out, const std::string& text);
static std::string make_reply(int service, int status, const std::string& data);
static std::string make_route_error(uint32_t extended);
static bool parse_path(const std::string& data, size_t at, size_t size, Path& out);
static int attribute_value(const SimDevice& device, const Path& path, std::string& out);
static int port_value(const SimDevice& device, const Path& path, std::string& out);
static int ring_value(const SimDevice& device, const Path& path, std::string& out);
static int connection_value(const SimDevice& device, const Path& path, std::string& out);
static int safety_point(const SimModule& slot, const Path& path, std::string& out);
static bool answer_through_backplane(const SimDevice& device, const std::string& request,
                                     size_t body, std::string& reply);
static bool reset_connection_counter(SimDevice& device, int service, const Path& path,
                                     const std::string& body, std::string& reply);

void sim_put_u8(std::string& out, uint32_t value)
{
    out.push_back((char)(value & 0xFF));
}

void sim_put_u16(std::string& out, uint32_t value)
{
    sim_put_u8(out, value);
    sim_put_u8(out, value >> 8);
}

void sim_put_u32(std::string& out, uint32_t value)
{
    sim_put_u16(out, value);
    sim_put_u16(out, value >> 16);
}

uint16_t sim_get_u16(const std::string& data, size_t at)
{
    return (uint16_t)((uint8_t)data[at] | ((uint8_t)data[at + 1] << 8));
}

SimDevice sim_make_healthy(const std::string& ip, uint32_t serial)
{
    SimDevice device = make_adapter(ip.c_str(), serial, 0x160AA002, 431);
    device.ports[0].interface_counters = {
        9100000, 42671, 0, 0, 0, 114, 15200000, 112854, 1, 0, 0
    };
    device.ports[1].interface_counters = {
        8800000, 40100, 12, 0, 0, 0, 14900000, 110000, 3, 0, 0
    };
    device.connections = { 38, 0, 0, 0, 18, 0, 0, 0 };
    device.slots = make_rack();
    return device;
}

void sim_make_devices(std::vector<SimDevice>& out)
{
    out.push_back(sim_make_healthy("127.0.0.2", 0xC0FFEE02));

    // A rejected connection storm, slot 5 missing, and three safety faults: slot 4 test output 1
    // overloaded, slot 6 Pt02 discrepancy, slot 9 Pt00 short circuit.
    SimDevice bad_card = make_adapter("127.0.0.3", 0xC0FFEE03, 0x160AB002, 406);
    bad_card.identity = make_identity(1, 12, 196, 7, 14, 0x0025, 0xC0FFEE03, ADAPTER_NAME);
    bad_card.connections = { 12000, 0, 0, 11950, 12, 0, 0, 0 };
    bad_card.slots = make_rack();
    bad_card.slots[4].answers = false;
    bad_card.slots[3].faults.push_back({ 0x09, 2, 2 });
    bad_card.slots[5].faults.push_back({ 0x3D, 3, 4 });
    bad_card.slots[8].faults.push_back({ 0x3B, 1, 3 });
    out.push_back(bad_card);

    // Half duplex on port 1, alignment and FCS errors on port 2, ring fault.
    SimDevice bad_cable = make_adapter("127.0.0.4", 0xC0FFEE04, 0x160AC002, 388);
    bad_cable.ports[0].flags = 0x0D;
    bad_cable.ports[1].media_counters = { 17, 1532, 0, 0, 0, 0, 2, 0, 0, 0, 0, 4 };
    bad_cable.ring_status = 1;
    bad_cable.connections = { 52, 0, 0, 0, 40, 0, 0, 9 };
    bad_cable.slots = make_rack();
    bad_cable.slots.resize(4);
    bad_cable.only_get_and_clear = true;
    out.push_back(bad_cable);

    SimDevice drive;
    drive.ip = "127.0.0.6";
    drive.identity = make_identity(46, 2, 701, 1, 48, 0x0064, 0xAB000006, "ACS880");
    drive.ports.push_back(make_port(0x0003, 0x4B000006, ""));
    out.push_back(drive);

    SimDevice encoder = make_adapter("127.0.0.7", 0, 0x160AD002, 0);
    encoder.identity =
        make_identity(1, 0x22, 20, 1, 1, STATUS_OWNED_RUN, 0xD011C388, "Safety Encoder 843ES");
    encoder.ports[1].media_counters = { 3, 241 };
    encoder.connections = { 2 };
    encoder.has_cpu = false;
    encoder.has_backplane = false;
    out.push_back(encoder);

    SimDevice slow_first = sim_make_healthy("127.0.0.8", 0xC0FFEE08);
    slow_first.ignore_sessions = 1;
    slow_first.refuse_clear = true;
    out.push_back(slow_first);
}

void sim_print_devices()
{
    struct Entry
    {
        const char* ip;
        const char* name;
        int slots;
    };
    constexpr Entry ENTRIES[] = {
        { "127.0.0.2", "FAKE_RACK_HEALTHY", 14 },
        { "127.0.0.3", "FAKE_RACK_BAD_CARD", 14 },
        { "127.0.0.4", "FAKE_RACK_BAD_CABLE", 0 },
        { "127.0.0.5", "FAKE_RACK_OFF", 0 },
        { "127.0.0.6", "FAKE_DRIVE", 0 },
        { "127.0.0.7", "FAKE_ENCODER", 0 },
        { "127.0.0.8", "FAKE_RACK_SLOW_FIRST", 14 },
    };

    log_output("[settings]\ntimeout_ms = 800\nslot_timeout_ms = 500\nthreads = 4\n"
               "read_modules = yes\ntrace = no\nfind_range = 127.0.0.1-8");
    for (const Entry& entry : ENTRIES)
    {
        log_output("\n[device]\nname = %s\nip = %s", entry.name, entry.ip);
        if (entry.slots > 0)
        {
            log_output("slots = %d", entry.slots);
        }
    }
}

bool sim_answer(SimDevice& device, const std::string& request, std::string& reply)
{
    if (request.size() < 2)
    {
        return false;
    }
    int service = (uint8_t)request[0];
    size_t path_size = (size_t)(uint8_t)request[1] * 2;
    size_t body_at = 2 + path_size;
    Path path;
    if (body_at > request.size())
    {
        return false;
    }
    if (!parse_path(request, 2, path_size, path))
    {
        reply = make_reply(service, PATH_SEGMENT_ERROR, "");
        return true;
    }

    if (service == UNCONNECTED_SEND && path.class_id == CLASS_CONNECTION_MANAGER)
    {
        return answer_through_backplane(device, request, body_at, reply);
    }
    if (service == GET_ATTRIBUTES_ALL)
    {
        bool known = path.class_id == CLASS_IDENTITY && path.instance == 1;
        reply = known ? make_reply(service, SUCCESS, device.identity)
                      : make_reply(service, SERVICE_NOT_SUPPORTED, "");
        return true;
    }
    if (service == GET_AND_CLEAR && device.refuse_clear)
    {
        reply = make_reply(service, SERVICE_NOT_SUPPORTED, "");
        return true;
    }
    if (reset_connection_counter(device, service, path, request.substr(body_at), reply))
    {
        return true;
    }

    bool clears = service == GET_AND_CLEAR && path.class_id == CLASS_ETHERNET_LINK &&
                  (path.attribute == 4 || path.attribute == 5);
    if (!clears && service != GET_ATTRIBUTE_SINGLE)
    {
        reply = make_reply(service, SERVICE_NOT_SUPPORTED, "");
        return true;
    }

    std::string value;
    int status = attribute_value(device, path, value);
    reply = make_reply(service, status, value);
    if (clears && status == SUCCESS)
    {
        SimPort& port = device.ports[(size_t)path.instance - 1];
        if (path.attribute == 4)
        {
            port.interface_counters.fill(0);
        }
        else
        {
            port.media_counters.fill(0);
        }
    }
    return true;
}

std::string sim_list_identity(const SimDevice& device)
{
    unsigned a = 0;
    unsigned b = 0;
    unsigned c = 0;
    unsigned d = 0;
    (void)sscanf(device.ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);

    std::string item;
    sim_put_u16(item, 1);
    // The socket address is the one big-endian part.
    for (uint32_t byte : { 0u, ADDRESS_FAMILY_INET, ENIP_PORT >> 8, ENIP_PORT, a, b, c, d })
    {
        sim_put_u8(item, byte);
    }
    item.append(8, '\0');
    item += device.identity;
    sim_put_u8(item, STATE_OPERATIONAL);

    std::string out;
    sim_put_u16(out, 1);
    sim_put_u16(out, 0x000C);
    sim_put_u16(out, (uint32_t)item.size());
    return out + item;
}

static std::string make_identity(int vendor, int device_type, int product_code, int major,
                                 int minor, int status, uint32_t serial, const char* name)
{
    std::string out;
    sim_put_u16(out, (uint32_t)vendor);
    sim_put_u16(out, (uint32_t)device_type);
    sim_put_u16(out, (uint32_t)product_code);
    sim_put_u8(out, (uint32_t)major);
    sim_put_u8(out, (uint32_t)minor);
    sim_put_u16(out, (uint32_t)status);
    sim_put_u32(out, serial);
    put_short_string(out, name);
    return out;
}

static SimModule make_module(const char* name, int code, uint32_t serial, int device_type)
{
    SimModule slot;
    slot.identity = make_identity(1, device_type, code, 3, 11, STATUS_OWNED_RUN, serial, name);
    return slot;
}

// The IB8S name is what a real one reports; the OB8S has no catalog number, to test finding it by
// type and code.
static SimModule make_safety_module(int code, uint32_t serial)
{
    const char* name = code == CODE_IB8S ? "A-B 1734-IB8S 8 In" : "8 Point Safety Output";
    SimModule slot = make_module(name, code, serial, DEVICE_TYPE_SAFETY);
    slot.safety_code = code;
    return slot;
}

// 14 modules: 2 x IB8, OB8E, 3 x IB8S, 8 x OB8S.
static std::vector<SimModule> make_rack()
{
    std::vector<SimModule> slots;
    for (uint32_t i = 0; i < 2; i++)
    {
        slots.push_back(
            make_module("1734-IB8 8 PT 24VDC SINK IN", 0x0A, 0x100 + i, DEVICE_TYPE_POINT_IO));
    }
    slots.push_back(
        make_module("1734-OB8E 8 PT 24VDC SOURCE OUT", 0x0B, 0x200, DEVICE_TYPE_POINT_IO));
    for (uint32_t i = 0; i < 3; i++)
    {
        slots.push_back(make_safety_module(CODE_IB8S, 0x300 + i));
    }
    for (uint32_t i = 0; i < 8; i++)
    {
        slots.push_back(make_safety_module(CODE_OB8S, 0x400 + i));
    }
    return slots;
}

// The MAC is maker (two bytes) then number (four).
static SimPort make_port(uint32_t maker, uint32_t number, const char* label)
{
    SimPort port;
    port.mac = { (uint8_t)(maker >> 8),   (uint8_t)maker,         (uint8_t)(number >> 24),
                 (uint8_t)(number >> 16), (uint8_t)(number >> 8), (uint8_t)number };
    port.label = label;
    return port;
}

static SimDevice make_adapter(const char* ip, uint32_t serial, uint32_t mac_number, uint16_t cpu)
{
    SimDevice device;
    device.ip = ip;
    device.identity = make_identity(1, 12, 196, 7, 14, STATUS_OWNED_RUN, serial, ADAPTER_NAME);
    device.ports.push_back(make_port(0x5C88, mac_number, "Port 1"));
    device.ports.push_back(make_port(0x5C88, mac_number + 1, "Port 2"));
    device.has_ring = true;
    device.has_connections = true;
    device.has_cpu = true;
    device.cpu = cpu;
    device.has_backplane = true;
    return device;
}

static void put_short_string(std::string& out, const std::string& text)
{
    sim_put_u8(out, (uint32_t)text.size());
    out += text;
}

static std::string make_reply(int service, int status, const std::string& data)
{
    std::string out;
    sim_put_u8(out, (uint32_t)service | 0x80);
    sim_put_u8(out, 0);
    sim_put_u8(out, (uint32_t)status);
    sim_put_u8(out, 0); // no extended status
    return status == SUCCESS ? out + data : out;
}

static std::string make_route_error(uint32_t extended)
{
    std::string out = make_reply(UNCONNECTED_SEND, CONNECTION_FAILURE, "");
    out[3] = 1;
    sim_put_u16(out, extended);
    return out;
}

static bool parse_path(const std::string& data, size_t at, size_t size, Path& out)
{
    size_t end = at + size;
    while (at < end)
    {
        int segment = (uint8_t)data[at];
        int format = segment & 0x03;
        size_t length = format == 0 ? 2 : format == 1 ? 4 : 6;
        if ((segment & 0xE0) != 0x20 || format == 3 || at + length > end)
        {
            return false;
        }

        int value = format == 0 ? (uint8_t)data[at + 1] : sim_get_u16(data, at + 2);
        if (format == 2 && sim_get_u16(data, at + 4) != 0)
        {
            return false; // nothing here is numbered that high
        }
        switch ((segment >> 2) & 0x07)
        {
            case 0:
                out.class_id = value;
                break;
            case 1:
                out.instance = value;
                break;
            case 4:
                out.attribute = value;
                break;
            default:
                return false;
        }
        at += length;
    }
    return true;
}

// Each of these fills out and returns SUCCESS, or returns the CIP status to refuse with.
static int attribute_value(const SimDevice& device, const Path& path, std::string& out)
{
    switch (path.class_id)
    {
        case CLASS_ETHERNET_LINK:
            return port_value(device, path, out);
        case CLASS_RING:
            return ring_value(device, path, out);
        case CLASS_CONNECTION_MANAGER:
            return connection_value(device, path, out);
        default:
            return PATH_DESTINATION_UNKNOWN;
    }
}

static int port_value(const SimDevice& device, const Path& path, std::string& out)
{
    if (path.instance == 0)
    {
        if (path.attribute != 2 && path.attribute != 3)
        {
            return ATTRIBUTE_NOT_SUPPORTED;
        }
        sim_put_u16(out, (uint32_t)device.ports.size());
        return SUCCESS;
    }
    if (path.instance < 0 || path.instance > (int)device.ports.size())
    {
        return OBJECT_DOES_NOT_EXIST;
    }

    const SimPort& port = device.ports[(size_t)path.instance - 1];
    switch (path.attribute)
    {
        case 1:
            sim_put_u32(out, port.speed);
            return SUCCESS;
        case 2:
            sim_put_u32(out, port.flags);
            return SUCCESS;
        case 3:
            out.append((const char*)port.mac.data(), port.mac.size());
            return SUCCESS;
        case 4:
            for (uint32_t counter : port.interface_counters)
            {
                sim_put_u32(out, counter);
            }
            return SUCCESS;
        case 5:
            for (uint32_t counter : port.media_counters)
            {
                sim_put_u32(out, counter);
            }
            return SUCCESS;
        case 10:
            if (port.label.empty())
            {
                return ATTRIBUTE_NOT_SUPPORTED;
            }
            put_short_string(out, port.label);
            return SUCCESS;
        default:
            return ATTRIBUTE_NOT_SUPPORTED;
    }
}

// A ring node: no fault count and no last active nodes.
static int ring_value(const SimDevice& device, const Path& path, std::string& out)
{
    if (!device.has_ring)
    {
        return PATH_DESTINATION_UNKNOWN;
    }
    if (path.instance != 1)
    {
        return OBJECT_DOES_NOT_EXIST;
    }
    switch (path.attribute)
    {
        case 1: // topology: ring
            sim_put_u8(out, 1);
            return SUCCESS;
        case 2:
            sim_put_u8(out, device.ring_status);
            return SUCCESS;
        case 3: // supervisor status: an ordinary node
            sim_put_u8(out, 2);
            return SUCCESS;
        case 10:
            out.append((const char*)SUPERVISOR, sizeof(SUPERVISOR));
            return SUCCESS;
        case 12:
            sim_put_u32(out, RING_CAPABILITY);
            return SUCCESS;
        default:
            return ATTRIBUTE_NOT_SUPPORTED;
    }
}

static int connection_value(const SimDevice& device, const Path& path, std::string& out)
{
    if (!device.has_connections)
    {
        return SERVICE_NOT_SUPPORTED;
    }
    if (path.instance != 1)
    {
        return OBJECT_DOES_NOT_EXIST;
    }
    if (path.attribute >= 1 && path.attribute <= SIM_CONNECTION_COUNTERS)
    {
        sim_put_u16(out, device.connections[(size_t)path.attribute - 1]);
        return SUCCESS;
    }
    if (path.attribute == 11 && device.has_cpu)
    {
        sim_put_u16(out, device.cpu);
        return SUCCESS;
    }
    return ATTRIBUTE_NOT_SUPPORTED;
}

// One safety point's fault cause byte.
static int safety_point(const SimModule& slot, const Path& path, std::string& out)
{
    for (const SafetyObject& object : SAFETY_OBJECTS)
    {
        if (object.product_code != slot.safety_code || object.class_id != path.class_id)
        {
            continue;
        }
        if (path.attribute != object.attribute)
        {
            return ATTRIBUTE_NOT_SUPPORTED;
        }
        if (path.instance < 1 || path.instance > object.points)
        {
            return OBJECT_DOES_NOT_EXIST;
        }

        uint8_t cause = 0;
        for (const SimPointFault& fault : slot.faults)
        {
            if (fault.class_id == path.class_id && fault.instance == path.instance)
            {
                cause = fault.cause;
            }
        }
        sim_put_u8(out, cause);
        return SUCCESS;
    }
    return PATH_DESTINATION_UNKNOWN;
}

// Unconnected Send: an embedded request and the route to the slot it is for.
static bool answer_through_backplane(const SimDevice& device, const std::string& request,
                                     size_t body, std::string& reply)
{
    if (body + 4 > request.size())
    {
        return false;
    }
    size_t size = sim_get_u16(request, body + 2);
    size_t route = body + 4 + size + size % 2;
    if (size < 2 || route + 4 > request.size())
    {
        return false;
    }
    std::string embedded = request.substr(body + 4, size);
    int route_words = (uint8_t)request[route];
    int port_segment = (uint8_t)request[route + 2];
    int slot = (uint8_t)request[route + 3];

    if (route_words != 1 || port_segment != 1 || !device.has_backplane)
    {
        reply = make_route_error(BAD_PORT);
        return true;
    }
    if (slot < 1 || slot > (int)device.slots.size() || !device.slots[(size_t)slot - 1].answers)
    {
        reply = make_route_error(NO_SLOT_ANSWER);
        return true;
    }

    const SimModule& target = device.slots[(size_t)slot - 1];
    int service = (uint8_t)embedded[0];
    if (service == GET_ATTRIBUTES_ALL)
    {
        reply = make_reply(service, SUCCESS, target.identity);
        return true;
    }
    if (service != GET_ATTRIBUTE_SINGLE)
    {
        reply = make_reply(service, SERVICE_NOT_SUPPORTED, "");
        return true;
    }

    size_t path_size = (size_t)(uint8_t)embedded[1] * 2;
    Path path;
    if (2 + path_size > embedded.size() || !parse_path(embedded, 2, path_size, path))
    {
        reply = make_reply(service, PATH_SEGMENT_ERROR, "");
        return true;
    }
    std::string value;
    int status = safety_point(target, path, value);
    reply = make_reply(service, status, value);
    return true;
}

// Most devices take a zero; 127.0.0.4 takes only Get_And_Clear, 127.0.0.8 neither. Returns false
// if the request is something else.
static bool reset_connection_counter(SimDevice& device, int service, const Path& path,
                                     const std::string& body, std::string& reply)
{
    if (path.class_id != CLASS_CONNECTION_MANAGER || !device.has_connections ||
        path.attribute < 1 || path.attribute > SIM_CONNECTION_COUNTERS)
    {
        return false;
    }

    uint16_t& counter = device.connections[(size_t)path.attribute - 1];
    if (service == SET_ATTRIBUTE_SINGLE)
    {
        int status = SUCCESS;
        if (device.only_get_and_clear || device.refuse_clear)
        {
            status = ATTRIBUTE_NOT_SETTABLE;
        }
        else if (body != std::string(2, '\0'))
        {
            status = INVALID_ATTRIBUTE_VALUE;
        }
        else
        {
            counter = 0;
        }
        reply = make_reply(service, status, "");
        return true;
    }
    if (service == GET_AND_CLEAR && device.only_get_and_clear)
    {
        std::string value;
        sim_put_u16(value, counter);
        counter = 0;
        reply = make_reply(service, SUCCESS, value);
        return true;
    }
    return false;
}
