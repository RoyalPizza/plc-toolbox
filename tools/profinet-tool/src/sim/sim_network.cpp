#include "sim/sim_network.hpp"

#include "log.hpp"
#include "profinet_frames.hpp"

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

constexpr const char* WIRE_GUID = "simulator:127.0.0.51:34998";
constexpr uint32_t PC_IP = 0x7F000033; // 127.0.0.51
constexpr uint16_t WIRE_PORT = 34998;
constexpr uint16_t RPC_PORT = 34964;
constexpr uint32_t COMPUTER_IP = 0x7F000046; // 127.0.0.70, no PROFINET: answers ARP
constexpr uint32_t MASK = 0xFFFFFF00;
constexpr int DAMAGED_CUT = 9;
constexpr MacAddress COMPUTER_MAC = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x46 };

enum class Habit
{
    GOOD,
    IN_USE,       // refuses to be changed: error 6
    SWITCHES,     // its name is set by switches: error 5
    KNOWS_NO_SET, // service type 5
    SLOW,         // finds and sets late
    LIAR,         // says yes, and keeps what it has
    SILENT,       // does it, and doesn't say so
    NO_RECORDS,   // doesn't answer on UDP
};

struct SimPeer
{
    const char* port;
    const char* station;
};

struct SimDevice
{
    MacAddress mac = {};
    std::string name;
    std::string type;
    uint16_t vendor_id = 0;
    uint16_t device_id = 0;
    uint32_t ip = 0;
    uint8_t role = 1;
    Habit habit = Habit::GOOD;
    std::vector<SimPeer> ports; // an empty station: nothing plugged in
    uint32_t errors = 0;
    bool vlan = false;
    bool other_port = false; // answers UDP from another port, as some do
    bool little_endian = false;
    bool joined_names = false; // "port-001.name" in one
};

struct SimLater
{
    ULONGLONG at;
    sockaddr_in to;
    std::vector<uint8_t> frame;
};

struct SimRpc
{
    uint32_t ip;
    SOCKET socket;
    SOCKET other; // the same address, another port
};

struct SimNetwork
{
    SOCKET wire = INVALID_SOCKET;
    std::vector<SimDevice> devices;
    std::vector<SimRpc> rpc;
    std::deque<SimLater> later;
    int sets = 0;
    int blinks = 0;
    bool permanent = false; // the last thing set
};

static void add_devices(SimNetwork* sim, int many);
static bool open_rpc(SimNetwork* sim, uint32_t ip);
static SOCKET open_udp(uint32_t ip, uint16_t port);
static void take_frame(SimNetwork* sim, const sockaddr_in& from, const uint8_t* frame, int len);
static void answer_identify(SimNetwork* sim, const sockaddr_in& to, const uint8_t* request);
static void answer_get(SimNetwork* sim, SimDevice& device, const sockaddr_in& to,
                       const uint8_t* request, int len);
static void answer_set(SimNetwork* sim, SimDevice& device, const sockaddr_in& to,
                       const uint8_t* request, int len);
static std::vector<uint8_t> dcp_frame(const SimDevice& device, const uint8_t* request,
                                      uint16_t frame_id, uint8_t service, uint8_t type,
                                      const std::vector<uint8_t>& blocks);
static void add_block(std::vector<uint8_t>& blocks, uint8_t option, uint8_t suboption,
                      const std::vector<uint8_t>& value);
static std::vector<uint8_t> name_value(const SimDevice& device);
static std::vector<uint8_t> ip_value(const SimDevice& device);
static void send_later(SimNetwork* sim, const sockaddr_in& to, std::vector<uint8_t> frame,
                       DWORD delay_ms);
static void send_frame(SimNetwork* sim, const sockaddr_in& to, std::vector<uint8_t> frame);
static void take_rpc(SimNetwork* sim, const SimRpc& rpc);
static std::vector<uint8_t> record_of(const SimDevice& device, uint16_t subslot, uint16_t index);
static void begin_block(std::vector<uint8_t>& out, uint16_t type);
static void end_block(std::vector<uint8_t>& out);
static void add_padded(std::vector<uint8_t>& out, const std::string& text, size_t size);
static void add_counted(std::vector<uint8_t>& out, const std::string& text);
static void align4(std::vector<uint8_t>& out);
static void add16(std::vector<uint8_t>& out, uint16_t value);
static void add32(std::vector<uint8_t>& out, uint32_t value);
static void add_ordered32(std::vector<uint8_t>& out, uint32_t value, bool little);
static uint16_t get16(const uint8_t* at);
static uint32_t get32(const uint8_t* at);

SimNetwork* sim_network_create(int many)
{
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    SimNetwork* sim = new SimNetwork;
    add_devices(sim, many);
    sim->wire = open_udp(PC_IP, WIRE_PORT);
    bool ok = sim->wire != INVALID_SOCKET;
    for (const SimDevice& device : sim->devices)
    {
        ok = ok && open_rpc(sim, device.ip);
    }
    if (!ok)
    {
        log_error("the simulator's addresses are in use. Is another one running?");
        sim_network_destroy(sim);
        return nullptr;
    }
    return sim;
}

void sim_network_destroy(SimNetwork* sim)
{
    if (sim == nullptr)
    {
        return;
    }
    closesocket(sim->wire);
    for (const SimRpc& rpc : sim->rpc)
    {
        closesocket(rpc.socket);
        closesocket(rpc.other);
    }
    delete sim;
    WSACleanup();
}

void sim_network_tick(SimNetwork* sim)
{
    uint8_t frame[2048];
    while (true)
    {
        sockaddr_in from = {};
        int from_len = sizeof(from);
        int got = recvfrom(sim->wire, (char*)frame, sizeof(frame), 0, (sockaddr*)&from, &from_len);
        if (got < 0 && WSAGetLastError() == WSAECONNRESET)
        {
            continue;
        }
        if (got <= 0)
        {
            break;
        }
        take_frame(sim, from, frame, got);
    }
    for (const SimRpc& rpc : sim->rpc)
    {
        take_rpc(sim, rpc);
    }
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < sim->later.size();)
    {
        if (sim->later[i].at > now)
        {
            i++;
            continue;
        }
        send_frame(sim, sim->later[i].to, sim->later[i].frame);
        sim->later.erase(sim->later.begin() + (ptrdiff_t)i);
    }
}

// Once for each address of this PC's that a device has. True also for the others.
static bool open_rpc(SimNetwork* sim, uint32_t ip)
{
    bool there = std::any_of(sim->rpc.begin(), sim->rpc.end(),
                             [&](const SimRpc& rpc) { return rpc.ip == ip; });
    if ((ip & MASK) != (PC_IP & MASK) || there)
    {
        return true;
    }
    SimRpc rpc = { ip, open_udp(ip, RPC_PORT), open_udp(ip, 0) };
    sim->rpc.push_back(rpc);
    return rpc.socket != INVALID_SOCKET && rpc.other != INVALID_SOCKET;
}

RawAdapter sim_network_adapter()
{
    RawAdapter adapter;
    adapter.name = "Simulator";
    adapter.guid = WIRE_GUID;
    adapter.mac = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x33 };
    adapter.ip = PC_IP;
    adapter.mask = MASK;
    return adapter;
}

int sim_network_set_count(const SimNetwork* sim)
{
    return sim->sets;
}

int sim_network_blink_count(const SimNetwork* sim)
{
    return sim->blinks;
}

bool sim_network_last_was_permanent(const SimNetwork* sim)
{
    return sim->permanent;
}

// Addresses are 127.0.0.52 and on. Every name is made up.
static void add_devices(SimNetwork* sim, int many)
{
    SimDevice list[] = {
        { .name = "plc-main",
          .type = "S7-1500",
          .vendor_id = 42,
          .device_id = 0x010E,
          .ip = PC_IP + 1,
          .role = 2,
          .ports = { { "port-001", "io-rack-1" }, { "", "" } } },
        { .name = "io-rack-1",
          .type = "ET 200SP",
          .vendor_id = 42,
          .device_id = 0x0313,
          .ip = PC_IP + 2,
          .ports = { { "port-001", "plc-main" }, { "port-001", "drive-7" } } },
        { .name = "drive-7",
          .type = "MOVIDRIVE",
          .vendor_id = 266,
          .device_id = 3,
          .ip = PC_IP + 3,
          .ports = { { "port-002", "io-rack-1" }, { "port-002", "valve-island" } },
          .other_port = true },
        { .name = "valve-island",
          .type = "CPX-AP",
          .vendor_id = 333,
          .device_id = 0x12,
          .ip = PC_IP + 4,
          .ports = { { "port-001", "scanner-3" }, { "port-001", "scanner-3" } },
          .errors = 4711,
          .little_endian = true,
          .joined_names = true },
        // As it comes out of its box: no name, no address.
        { .name = "", .type = "CM589-PNIO", .vendor_id = 26, .device_id = 0x24 },
        { .name = "mixer",
          .type = "IO-Link Master",
          .vendor_id = 310,
          .device_id = 5,
          .ip = PC_IP + 5 },
        { .name = "mixer",
          .type = "IO-Link Master",
          .vendor_id = 310,
          .device_id = 5,
          .ip = PC_IP + 6 },
        { .name = "pump-a",
          .type = "VLT FC 302",
          .vendor_id = 128,
          .device_id = 9,
          .ip = PC_IP + 7 },
        { .name = "pump-b",
          .type = "VLT FC 302",
          .vendor_id = 128,
          .device_id = 9,
          .ip = PC_IP + 7 },
        { .name = "Old_Robot 1",
          .type = "Robot",
          .vendor_id = 411,
          .device_id = 2,
          .ip = PC_IP + 8,
          .habit = Habit::IN_USE },
        { .name = "scale-2",
          .type = "Scale",
          .vendor_id = 0x1234,
          .device_id = 1,
          .ip = PC_IP + 9,
          .habit = Habit::KNOWS_NO_SET },
        { .name = "late-gate",
          .type = "Light curtain",
          .vendor_id = 257,
          .device_id = 7,
          .ip = PC_IP + 10,
          .habit = Habit::SLOW },
        { .name = "liar",
          .type = "Gripper",
          .vendor_id = 888,
          .device_id = 6,
          .ip = PC_IP + 11,
          .habit = Habit::LIAR },
        { .name = "silent",
          .type = "Encoder",
          .vendor_id = 93,
          .device_id = 8,
          .ip = PC_IP + 12,
          .habit = Habit::SILENT },
        { .name = "packaging-hall-2.line-14.infeed-conveyor-section-3.left-hand-side."
                  "motor-starter-cabinet-with-a-very-long-name-indeed.slot-4",
          .type = "Motor starter 3RW",
          .vendor_id = 42,
          .device_id = 0x77,
          .ip = PC_IP + 13,
          .habit = Habit::NO_RECORDS,
          .vlan = true },
        { .name = "far-away",
          .type = "Switch XB208",
          .vendor_id = 42,
          .device_id = 0x0A01,
          .ip = 0x0A141E28 },
        { .name = "cm589-pnio-07",
          .type = "CM589-PNIO",
          .vendor_id = 26,
          .device_id = 0x24,
          .ip = PC_IP + 14,
          .habit = Habit::SWITCHES },
    };
    uint8_t number = 1;
    for (SimDevice& device : list)
    {
        device.mac = { 0x02, 0x00, 0x00, 0x00, 0x01, number++ };
        sim->devices.push_back(device);
    }
    for (int i = 0; i < many; i++)
    {
        SimDevice device;
        device.mac = { 0x02, 0x00, 0x00, 0x00, (uint8_t)(2 + i / 256), (uint8_t)i };
        device.name = "conveyor-" + std::to_string(100 + i);
        device.type = i % 3 == 0 ? "ET 200SP" : i % 3 == 1 ? "SINAMICS G120C" : "RFID reader";
        device.vendor_id = 42;
        device.device_id = (uint16_t)(0x0300 + i % 3);
        device.ip = 0xC0A80A0A + (uint32_t)i; // 192.168.10.10 and on
        sim->devices.push_back(device);
    }
}

static SOCKET open_udp(uint32_t ip, uint16_t port)
{
    SOCKET opened = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(ip);
    u_long nonblocking = 1;
    int buffer = 1 << 20; // hundreds of answers at once
    setsockopt(opened, SOL_SOCKET, SO_RCVBUF, (const char*)&buffer, sizeof(buffer));
    if (opened == INVALID_SOCKET || ioctlsocket(opened, FIONBIO, &nonblocking) != 0 ||
        bind(opened, (const sockaddr*)&address, sizeof(address)) != 0)
    {
        closesocket(opened);
        return INVALID_SOCKET;
    }
    return opened;
}

// ---------------------------------------------------------------------------
//  Frames. Questions are checked as strictly as a device would.
// ---------------------------------------------------------------------------

static void take_frame(SimNetwork* sim, const sockaddr_in& from, const uint8_t* frame, int len)
{
    if (len < FRAME_MIN_LEN)
    {
        log_error("a frame of %d bytes: too short for Ethernet", len);
        return;
    }
    const uint8_t* body = frame + ETHERNET_HEADER;
    int body_len = len - ETHERNET_HEADER;
    if (get16(frame + 12) == 0x0806)
    {
        if (get16(body + 6) == 1 && get32(body + 24) == COMPUTER_IP)
        {
            std::vector<uint8_t> answer(frame + 6, frame + 12);
            answer.insert(answer.end(), COMPUTER_MAC.begin(), COMPUTER_MAC.end());
            answer.insert(answer.end(), { 0x08, 0x06, 0, 1, 8, 0, 6, 4, 0, 2 });
            answer.insert(answer.end(), COMPUTER_MAC.begin(), COMPUTER_MAC.end());
            add32(answer, COMPUTER_IP);
            answer.insert(answer.end(), body + 8, body + 18);
            send_frame(sim, from, answer);
        }
        return;
    }
    if (get16(frame + 12) != TYPE_PROFINET || body[3] != 0 || get16(body + 10) > body_len - 12)
    {
        log_error("a frame no device would answer");
        return;
    }
    const uint8_t everybody[] = { 0x01, 0x0E, 0xCF, 0x00, 0x00, 0x00 };
    if (get16(body) == 0xFEFE && body[2] == 5 && std::equal(everybody, everybody + 6, frame) &&
        get16(body + 10) == 4 && body[12] == 0xFF && body[13] == 0xFF && get16(body + 14) == 0)
    {
        answer_identify(sim, from, frame);
        return;
    }
    for (SimDevice& device : sim->devices)
    {
        if (get16(body) == 0xFEFD && std::equal(device.mac.begin(), device.mac.end(), frame))
        {
            if (body[2] == 3)
            {
                answer_get(sim, device, from, frame, get16(body + 10));
                return;
            }
            if (body[2] == 4)
            {
                answer_set(sim, device, from, frame, get16(body + 10));
                return;
            }
        }
    }
    log_error("a question to nobody here, or one that is wrong");
}

static void answer_identify(SimNetwork* sim, const sockaddr_in& to, const uint8_t* request)
{
    for (const SimDevice& device : sim->devices)
    {
        std::vector<uint8_t> blocks;
        std::vector<uint8_t> value = { 0, 0 };
        value.insert(value.end(), device.type.begin(), device.type.end());
        add_block(blocks, 2, 1, value);
        add_block(blocks, 2, 2, name_value(device));
        value = { 0, 0 };
        add16(value, device.vendor_id);
        add16(value, device.device_id);
        add_block(blocks, 2, 3, value);
        add_block(blocks, 2, 4, { 0, 0, device.role, 0 });
        add_block(blocks, 2, 7, { 0, 0, 0, 1 });
        add_block(blocks, 1, 2, ip_value(device));
        DWORD delay = device.habit == Habit::SLOW ? 1200 : (DWORD)(device.mac[5] % 8) * 40;
        send_later(sim, to, dcp_frame(device, request, 0xFEFF, 5, 1, blocks), delay);
    }
}

static void answer_get(SimNetwork* sim, SimDevice& device, const sockaddr_in& to,
                       const uint8_t* request, int len)
{
    std::vector<uint8_t> blocks;
    const uint8_t* wanted = request + ETHERNET_HEADER + 12;
    for (int i = 0; i + 1 < len; i += 2)
    {
        if (wanted[i] == 2 && wanted[i + 1] == 2)
        {
            add_block(blocks, 2, 2, name_value(device));
        }
        if (wanted[i] == 1 && wanted[i + 1] == 2)
        {
            add_block(blocks, 1, 2, ip_value(device));
        }
    }
    send_later(sim, to, dcp_frame(device, request, 0xFEFD, 3, 1, blocks), 5);
}

static void answer_set(SimNetwork* sim, SimDevice& device, const sockaddr_in& to,
                       const uint8_t* request, int len)
{
    const uint8_t* block = request + ETHERNET_HEADER + 12;
    int value_len = get16(block + 2) - 2;
    if (len < 6 || value_len < 0 || 6 + value_len + (value_len & 1) != len)
    {
        log_error("a Set whose lengths are wrong");
        return;
    }
    const uint8_t* value = block + 6;
    bool is_name = block[0] == 2 && block[1] == 2;
    bool is_ip = block[0] == 1 && block[1] == 2 && value_len == 12;
    bool is_signal = block[0] == 5 && block[1] == 3 && value_len == 2 && get16(value) == 0x0100;
    uint8_t type = device.habit == Habit::KNOWS_NO_SET ? (uint8_t)5 : (uint8_t)1;
    uint8_t error = is_name || is_ip || is_signal ? (uint8_t)0 : (uint8_t)1;
    error = device.habit == Habit::IN_USE && !is_signal ? (uint8_t)6 : error;
    error = device.habit == Habit::SWITCHES && is_name ? (uint8_t)5 : error;
    if (type == 1 && error == 0)
    {
        sim->blinks += is_signal ? 1 : 0;
        sim->sets += is_signal ? 0 : 1;
        sim->permanent = get16(block + 4) == 1;
        log_info("%s: %s", device.name.empty() ? "the one without a name" : device.name.c_str(),
                 is_signal ? "its light blinks"
                 : is_name
                     ? ("named " + std::string((const char*)value, (size_t)value_len)).c_str()
                     : ("address " + frame_ip_text(get32(value))).c_str());
        if (device.habit != Habit::LIAR && is_name)
        {
            device.name.assign((const char*)value, (size_t)value_len);
        }
        if (device.habit != Habit::LIAR && is_ip)
        {
            device.ip = get32(value);
            open_rpc(sim, device.ip);
        }
    }
    if (device.habit == Habit::SILENT && !is_signal)
    {
        return;
    }
    std::vector<uint8_t> blocks;
    if (type == 1)
    {
        add_block(blocks, 5, 4, { block[0], block[1], error });
    }
    send_later(sim, to, dcp_frame(device, request, 0xFEFD, 4, type, blocks),
               device.habit == Habit::SLOW ? 3000 : 20);
}

static std::vector<uint8_t> dcp_frame(const SimDevice& device, const uint8_t* request,
                                      uint16_t frame_id, uint8_t service, uint8_t type,
                                      const std::vector<uint8_t>& blocks)
{
    std::vector<uint8_t> frame(request + 6, request + 12); // back to who asked
    frame.insert(frame.end(), device.mac.begin(), device.mac.end());
    if (device.vlan)
    {
        add16(frame, 0x8100);
        add16(frame, 0xC000);
    }
    add16(frame, TYPE_PROFINET);
    add16(frame, frame_id);
    frame.push_back(service);
    frame.push_back(type);
    add32(frame, get32(request + ETHERNET_HEADER + 4)); // the same transaction
    add16(frame, 0);
    add16(frame, (uint16_t)blocks.size());
    frame.insert(frame.end(), blocks.begin(), blocks.end());
    return frame;
}

static void add_block(std::vector<uint8_t>& blocks, uint8_t option, uint8_t suboption,
                      const std::vector<uint8_t>& value)
{
    blocks.push_back(option);
    blocks.push_back(suboption);
    add16(blocks, (uint16_t)value.size());
    blocks.insert(blocks.end(), value.begin(), value.end());
    if (blocks.size() % 2 != 0)
    {
        blocks.push_back(0);
    }
}

// Both with their block info in front.
static std::vector<uint8_t> name_value(const SimDevice& device)
{
    std::vector<uint8_t> value = { 0, 0 };
    value.insert(value.end(), device.name.begin(), device.name.end());
    return value;
}

static std::vector<uint8_t> ip_value(const SimDevice& device)
{
    std::vector<uint8_t> value;
    add16(value, device.ip == 0 ? 0 : 1);
    add32(value, device.ip);
    add32(value, device.ip == 0 ? 0 : MASK);
    add32(value, 0);
    return value;
}

static void send_later(SimNetwork* sim, const sockaddr_in& to, std::vector<uint8_t> frame,
                       DWORD delay_ms)
{
    sim->later.push_back({ GetTickCount64() + delay_ms, to, frame });
}

// Padded to the shortest Ethernet frame, as the wire does, with a damaged copy after it.
static void send_frame(SimNetwork* sim, const sockaddr_in& to, std::vector<uint8_t> frame)
{
    std::vector<uint8_t> damaged(frame.begin(), frame.end() - DAMAGED_CUT);
    damaged[7] ^= 0xFF; // another MAC: if it were believed, it would be one device too many
    frame.resize(std::max(frame.size(), (size_t)FRAME_MIN_LEN));
    for (const std::vector<uint8_t>& item : { frame, damaged })
    {
        sendto(sim->wire, (const char*)item.data(), (int)item.size(), 0, (const sockaddr*)&to,
               sizeof(to));
    }
}

// ---------------------------------------------------------------------------
//  Records, over UDP.
// ---------------------------------------------------------------------------

static void take_rpc(SimNetwork* sim, const SimRpc& rpc)
{
    uint8_t packet[2048];
    while (true)
    {
        sockaddr_in from = {};
        int from_len = sizeof(from);
        int got =
            recvfrom(rpc.socket, (char*)packet, sizeof(packet), 0, (sockaddr*)&from, &from_len);
        if (got < 0 && WSAGetLastError() == WSAECONNRESET)
        {
            continue;
        }
        if (got <= 0)
        {
            return;
        }
        // Of two with the same address the last one answers.
        const SimDevice* device = nullptr;
        for (const SimDevice& item : sim->devices)
        {
            device = item.ip == rpc.ip ? &item : device;
        }
        if (device == nullptr || device->habit == Habit::NO_RECORDS)
        {
            continue;
        }
        const uint8_t* block = packet + 100;
        bool right = got == 164 && packet[0] == 4 && packet[1] == 0 && packet[4] == 0 &&
                     get16(packet + 68) == 5 && get16(packet + 74) == 84 &&
                     get16(packet + 18) == 1 && get16(packet + 20) == device->device_id &&
                     get16(packet + 22) == device->vendor_id && get32(packet + 84) == 64 &&
                     get16(block) == 9 && get16(block + 2) == 60;
        if (!right)
        {
            log_error("a read no device would answer");
            continue;
        }
        std::vector<uint8_t> record = record_of(*device, get16(block + 30), get16(block + 34));
        bool little = device->little_endian;
        std::vector<uint8_t> answer(packet, packet + 80);
        answer[1] = 2;
        answer[2] = 0x0A;
        answer[4] = little ? 0x10 : 0;
        if (little) // the numbers of the activity and the sequence, turned round
        {
            std::reverse(answer.begin() + 40, answer.begin() + 44);
            std::reverse(answer.begin() + 44, answer.begin() + 46);
            std::reverse(answer.begin() + 46, answer.begin() + 48);
            std::reverse(answer.begin() + 64, answer.begin() + 68);
        }
        uint32_t body = 64 + (uint32_t)record.size();
        add_ordered32(answer, record.empty() ? 0xDE80B000 : 0, little);
        add_ordered32(answer, body, little);
        add_ordered32(answer, get32(packet + 80), little);
        add_ordered32(answer, 0, little);
        add_ordered32(answer, body, little);
        size_t at = answer.size();
        answer.insert(answer.end(), block, block + 64);
        answer[at] = 0x80;
        answer[at + 36] = 0;
        answer[at + 37] = 0;
        answer[at + 38] = (uint8_t)(record.size() >> 8);
        answer[at + 39] = (uint8_t)record.size();
        answer.insert(answer.end(), record.begin(), record.end());
        SOCKET out = device->other_port ? rpc.other : rpc.socket;
        // First what must be ignored: a piece, another conversation's answer, and another
        // question's.
        std::vector<uint8_t> strays[] = {
            std::vector<uint8_t>(answer.begin(), answer.begin() + 30), answer, answer
        };
        strays[1][45] ^= 1;
        strays[2][little ? 64 : 67] ^= 1;
        for (const std::vector<uint8_t>& stray : strays)
        {
            sendto(out, (const char*)stray.data(), (int)stray.size(), 0, (const sockaddr*)&from,
                   sizeof(from));
        }
        sendto(out, (const char*)answer.data(), (int)answer.size(), 0, (const sockaddr*)&from,
               sizeof(from));
    }
}

// Empty: there is no such record.
static std::vector<uint8_t> record_of(const SimDevice& device, uint16_t subslot, uint16_t index)
{
    std::vector<uint8_t> out;
    size_t port = subslot >= 0x8001 ? (size_t)(subslot - 0x8001) : device.ports.size();
    if (index == 0xAFF0 && subslot == 1)
    {
        begin_block(out, 0x0020);
        add16(out, device.vendor_id);
        add_padded(out, "ORDER-" + std::to_string(device.device_id), 20);
        add_padded(out, "SN-" + std::to_string(1000 + device.mac[5]), 16);
        add16(out, 3);
        out.insert(out.end(), { 'V', 1, 2, 3 });
        for (int i = 0; i < 5; i++)
        {
            add16(out, 0);
        }
    }
    else if (index == 0xAFF1 && subslot == 1)
    {
        begin_block(out, 0x0021);
        add_padded(out, "=A1+" + device.type, 32);
        add_padded(out, "Cabinet 4", 22);
    }
    else if (index == 0x8080 && subslot == 0x8000)
    {
        begin_block(out, 0x0240);
        add_counted(out, device.name);
        align4(out);
        out.insert(out.end(), device.mac.begin(), device.mac.end());
        align4(out);
        add32(out, device.ip);
        add32(out, MASK);
        add32(out, 0);
    }
    else if (index == 0x802A && port < device.ports.size())
    {
        const SimPeer& peer = device.ports[port];
        bool up = peer.station[0] != 0;
        begin_block(out, 0x020F);
        align4(out);
        add16(out, 0);
        add16(out, subslot);
        add_counted(out, "port-00" + std::to_string(port + 1));
        out.push_back(up ? 1 : 0);
        align4(out);
        if (up)
        {
            bool joined = device.joined_names;
            add_counted(out, joined ? std::string(peer.port) + "." + peer.station : peer.port);
            add_counted(out, joined ? "some switch" : peer.station);
            align4(out);
            add32(out, 0);
            out.insert(out.end(), { 0x02, 0, 0, 0, 0x7F, (uint8_t)port }); // the port's own MAC
            align4(out);
        }
        add16(out, 0x10);
        align4(out);
        add32(out, 0);
        add32(out, 0);
        out.push_back(up ? 5 : 1);
        out.push_back(up ? 1 : 2);
        align4(out);
        add32(out, 1);
    }
    else if (index == 0x8072 && port < device.ports.size())
    {
        begin_block(out, 0x0251);
        add16(out, 0);
        for (uint32_t value : { 1000000u, 2000000u, 0u, 0u, device.errors, 0u })
        {
            add32(out, value);
        }
    }
    if (!out.empty())
    {
        end_block(out);
    }
    return out;
}

static void begin_block(std::vector<uint8_t>& out, uint16_t type)
{
    add16(out, type);
    add16(out, 0);
    out.push_back(1);
    out.push_back(0);
}

static void end_block(std::vector<uint8_t>& out)
{
    out[2] = (uint8_t)((out.size() - 4) >> 8);
    out[3] = (uint8_t)(out.size() - 4);
}

static void add_padded(std::vector<uint8_t>& out, const std::string& text, size_t size)
{
    std::string full = text;
    full.resize(size, ' ');
    out.insert(out.end(), full.begin(), full.end());
}

static void add_counted(std::vector<uint8_t>& out, const std::string& text)
{
    out.push_back((uint8_t)text.size());
    out.insert(out.end(), text.begin(), text.end());
}

static void align4(std::vector<uint8_t>& out)
{
    out.resize((out.size() + 3) / 4 * 4, (uint8_t)0);
}

static void add16(std::vector<uint8_t>& out, uint16_t value)
{
    out.push_back((uint8_t)(value >> 8));
    out.push_back((uint8_t)value);
}

static void add32(std::vector<uint8_t>& out, uint32_t value)
{
    add16(out, (uint16_t)(value >> 16));
    add16(out, (uint16_t)value);
}

static void add_ordered32(std::vector<uint8_t>& out, uint32_t value, bool little)
{
    add32(out, value);
    if (little)
    {
        std::reverse(out.end() - 4, out.end());
    }
}

static uint16_t get16(const uint8_t* at)
{
    return (uint16_t)((at[0] << 8) | at[1]);
}

static uint32_t get32(const uint8_t* at)
{
    return ((uint32_t)get16(at) << 16) | get16(at + 2);
}
