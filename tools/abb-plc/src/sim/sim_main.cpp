// ac500-sim.exe: a pretend network with AC500 PLCs on it, for trying AC500 Card's network page
// without hardware. Start it, then ac500-card.exe --simulator --page network --scan, or
// ac500-card-tests.exe --simulator.
//
// Only on this PC: the Ethernet frames come and go as UDP on 127.0.0.1, and the PLC's ports are
// opened on a loopback address. Nothing here can reach a real network.
//
//   192.168.0.10   a CPU at its factory address. Answers ARP.
//   127.0.0.10     a CPU on "this PC's subnet". Answers ARP and has its ports open.
//   127.0.0.20     another computer. Answers ARP.
//   127.0.0.30     another maker's drive, PROFINET, with an address conflict, behind a VLAN tag.
//   no address     a CM589 PROFINET module, as it comes up before its controller gives it one.
//   192.168.1.10   a CPU that is switched on a while after the scan starts.
// Every answer is followed by a damaged copy of it, which the app must ignore.
#include "log.hpp"
#include "net/frames.hpp"
#include "net/raw_ethernet.hpp"

#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

constexpr int FRAME_BUFFER = 1600;
constexpr DWORD LOOP_MS = 5;
constexpr ULONGLONG POWER_UP_MS = 12000; // after the first frame of a scan
constexpr ULONGLONG QUIET_MS = 7000;     // this long without a frame: the next one is a new scan
constexpr uint16_t TYPE_PROFINET = 0x8892;
constexpr uint16_t TYPE_ARP = 0x0806;
constexpr uint32_t CPU_ADDRESS = 0x7F00000A;
constexpr uint16_t CPU_PORTS[] = { 11740, 1217, 502, 4840 };
constexpr int ETHERNET_HEADER = 14;
constexpr int DAMAGED_CUT = 20; // bytes cut off the damaged copy

struct ArpHost
{
    uint32_t ip;
    MacAddress mac;
};

struct ProfinetDevice
{
    MacAddress mac;
    const char* station_name;
    const char* type;
    int type_padding; // zeros after the type, as some devices send
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t ip;
    bool conflict;
    bool vlan;
};

constexpr ArpHost ARP_HOSTS[] = {
    { 0xC0A8000A, { 0x00, 0x0C, 0xDE, 0x01, 0x00, 0x0A } },
    { CPU_ADDRESS, { 0x00, 0x0C, 0xDE, 0x02, 0x00, 0x0A } },
    { 0x7F000014, { 0x02, 0x00, 0x00, 0x00, 0x00, 0x14 } },
};
constexpr ArpHost LATE_CPU = { 0xC0A8010A, { 0x00, 0x0C, 0xDE, 0x03, 0x00, 0x0A } };
constexpr ProfinetDevice PROFINET_DEVICES[] = {
    { { 0x00, 0x24, 0x59, 0x04, 0x00, 0x01 },
      "cm589-pnio-01",
      "CM589-PNIO",
      6,
      0x001A,
      0x0001,
      0,
      false,
      false },
    { { 0x02, 0x00, 0x00, 0x00, 0x00, 0x1E },
      "conveyor-drive",
      "Drive",
      0,
      0xFFFE,
      0x0002,
      0x7F00001E,
      true,
      true },
};

static void answer(SOCKET wire, const sockaddr_in& to, const uint8_t* frame, int len);
static void answer_arp(SOCKET wire, const sockaddr_in& to, const uint8_t* frame);
static void send_frame(SOCKET wire, const sockaddr_in& to, std::vector<uint8_t> frame);
static std::vector<uint8_t> arp_frame(const ArpHost& from, uint16_t operation, uint32_t sender_ip,
                                      uint32_t target_ip);
static std::vector<uint8_t> dcp_frame(const ProfinetDevice& device, const uint8_t* request);
static void add_block(std::vector<uint8_t>& blocks, uint8_t option, uint8_t suboption,
                      uint16_t info, const std::vector<uint8_t>& value);
static void add16(std::vector<uint8_t>& out, uint16_t value);
static void add32(std::vector<uint8_t>& out, uint32_t value);
static uint16_t get16(const uint8_t* at);
static uint32_t get32(const uint8_t* at);
static SOCKET open_socket(int type, uint32_t ip, uint16_t port);

int main()
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        log_error("Winsock can't start");
        return 1;
    }
    SOCKET wire = open_socket(SOCK_DGRAM, INADDR_LOOPBACK, RAW_SIMULATOR_PORT);
    if (wire == INVALID_SOCKET)
    {
        log_error("can't open UDP port %d: is another simulator running?", RAW_SIMULATOR_PORT);
        return 1;
    }
    std::vector<SOCKET> ports;
    for (uint16_t port : CPU_PORTS)
    {
        SOCKET listener = open_socket(SOCK_STREAM, CPU_ADDRESS, port);
        if (listener == INVALID_SOCKET || listen(listener, SOMAXCONN) != 0)
        {
            log_error("can't open port %d on %s", port, frame_ip_text(CPU_ADDRESS).c_str());
            return 1;
        }
        ports.push_back(listener);
    }
    log_output("pretend AC500 network on this PC only. Ctrl+C stops it.");

    bool scanning = false;
    bool powered_up = false;
    ULONGLONG first_frame = 0;
    ULONGLONG last_frame = 0;
    sockaddr_in client = {};
    while (true)
    {
        uint8_t frame[FRAME_BUFFER];
        sockaddr_in from = {};
        int from_len = sizeof(from);
        int len = recvfrom(wire, (char*)frame, sizeof(frame), 0, (sockaddr*)&from, &from_len);
        ULONGLONG now = GetTickCount64();
        if (len > 0)
        {
            bool same = from.sin_port == client.sin_port && now - last_frame < QUIET_MS;
            if (!scanning || !same)
            {
                log_output("a scan started");
                scanning = true;
                powered_up = false;
                first_frame = now;
                client = from;
            }
            last_frame = now;
            answer(wire, from, frame, len);
        }
        if (scanning && !powered_up && now - first_frame >= POWER_UP_MS)
        {
            // Checks that its address is free before taking it, as a PLC does when it starts.
            log_output("%s is switched on", frame_ip_text(LATE_CPU.ip).c_str());
            powered_up = true;
            send_frame(wire, client, arp_frame(LATE_CPU, 1, 0, LATE_CPU.ip));
        }
        for (SOCKET listener : ports)
        {
            SOCKET connection = accept(listener, nullptr, nullptr);
            if (connection != INVALID_SOCKET)
            {
                closesocket(connection); // the app only looks whether the port is open
            }
        }
        if (len <= 0)
        {
            Sleep(LOOP_MS);
        }
    }
}

// Checks the question as strictly as a device would, so a wrong one is not answered.
static void answer(SOCKET wire, const sockaddr_in& to, const uint8_t* frame, int len)
{
    if (len < FRAME_MIN_LEN)
    {
        log_error("a frame of %d bytes: too short for Ethernet", len);
        return;
    }
    uint16_t type = get16(frame + 12);
    const uint8_t* body = frame + ETHERNET_HEADER;
    if (type == TYPE_ARP && get16(body) == 1 && get16(body + 2) == 0x0800 && body[4] == 6 &&
        body[5] == 4 && get16(body + 6) == 1)
    {
        answer_arp(wire, to, frame);
        return;
    }
    const uint8_t multicast[] = { 0x01, 0x0E, 0xCF, 0x00, 0x00, 0x00 };
    bool identify_all = type == TYPE_PROFINET && std::equal(multicast, multicast + 6, frame) &&
                        get16(body) == 0xFEFE && body[2] == 5 && body[3] == 0 &&
                        get16(body + 10) == 4 && body[12] == 0xFF && body[13] == 0xFF &&
                        get16(body + 14) == 0;
    if (!identify_all)
    {
        log_error("a question no PLC would answer, type %04X", type);
        return;
    }
    for (const ProfinetDevice& device : PROFINET_DEVICES)
    {
        send_frame(wire, to, dcp_frame(device, frame));
    }
}

static void answer_arp(SOCKET wire, const sockaddr_in& to, const uint8_t* frame)
{
    const uint8_t* body = frame + ETHERNET_HEADER;
    uint32_t sender = get32(body + 14);
    uint32_t target = get32(body + 24);
    for (const ArpHost& host : ARP_HOSTS)
    {
        if (host.ip == target)
        {
            send_frame(wire, to, arp_frame(host, 2, host.ip, sender));
        }
    }
}

// Pads to the shortest Ethernet frame, as the wire does, and sends a damaged copy after it.
static void send_frame(SOCKET wire, const sockaddr_in& to, std::vector<uint8_t> frame)
{
    std::vector<uint8_t> damaged(frame.begin(), frame.end() - DAMAGED_CUT);
    damaged[6] ^= 0xFF; // another MAC: if it were believed, it would be one device too many
    frame.resize(std::max(frame.size(), (size_t)FRAME_MIN_LEN));
    sendto(wire, (const char*)frame.data(), (int)frame.size(), 0, (const sockaddr*)&to,
           sizeof(to));
    sendto(wire, (const char*)damaged.data(), (int)damaged.size(), 0, (const sockaddr*)&to,
           sizeof(to));
}

static std::vector<uint8_t> arp_frame(const ArpHost& from, uint16_t operation, uint32_t sender_ip,
                                      uint32_t target_ip)
{
    std::vector<uint8_t> frame(6, 0xFF);
    frame.insert(frame.end(), from.mac.begin(), from.mac.end());
    add16(frame, TYPE_ARP);
    add16(frame, 1);
    add16(frame, 0x0800);
    frame.push_back(6);
    frame.push_back(4);
    add16(frame, operation);
    frame.insert(frame.end(), from.mac.begin(), from.mac.end());
    add32(frame, sender_ip);
    frame.insert(frame.end(), 6, (uint8_t)0);
    add32(frame, target_ip);
    return frame;
}

static std::vector<uint8_t> dcp_frame(const ProfinetDevice& device, const uint8_t* request)
{
    std::vector<uint8_t> blocks;
    std::string name = device.station_name;
    std::string type = device.type;
    std::vector<uint8_t> value(type.begin(), type.end());
    value.insert(value.end(), (size_t)device.type_padding, (uint8_t)0);
    add_block(blocks, 2, 1, 0, value);
    add_block(blocks, 2, 2, 0, std::vector<uint8_t>(name.begin(), name.end()));
    value.clear();
    add16(value, device.vendor_id);
    add16(value, device.device_id);
    add_block(blocks, 2, 3, 0, value);
    add_block(blocks, 2, 4, 0, { 1, 0 }); // IO device
    value.clear();
    add32(value, device.ip);
    add32(value, device.ip != 0 ? 0xFFFFFF00 : 0);
    add32(value, 0);
    uint16_t info = device.ip == 0 ? 0 : 1;
    add_block(blocks, 1, 2, (uint16_t)(info | (device.conflict ? 0x0080 : 0)), value);

    std::vector<uint8_t> frame(request + 6, request + 12); // back to who asked
    frame.insert(frame.end(), device.mac.begin(), device.mac.end());
    if (device.vlan)
    {
        add16(frame, 0x8100);
        add16(frame, 0xC000);
    }
    add16(frame, TYPE_PROFINET);
    add16(frame, 0xFEFF);
    frame.push_back(5);
    frame.push_back(1);
    add32(frame, get32(request + ETHERNET_HEADER + 4)); // the same transaction
    add16(frame, 0);
    add16(frame, (uint16_t)blocks.size());
    frame.insert(frame.end(), blocks.begin(), blocks.end());
    return frame;
}

static void add_block(std::vector<uint8_t>& blocks, uint8_t option, uint8_t suboption,
                      uint16_t info, const std::vector<uint8_t>& value)
{
    blocks.push_back(option);
    blocks.push_back(suboption);
    add16(blocks, (uint16_t)(value.size() + 2));
    add16(blocks, info);
    blocks.insert(blocks.end(), value.begin(), value.end());
    if (blocks.size() % 2 != 0)
    {
        blocks.push_back(0);
    }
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

static uint16_t get16(const uint8_t* at)
{
    return (uint16_t)((at[0] << 8) | at[1]);
}

static uint32_t get32(const uint8_t* at)
{
    return ((uint32_t)get16(at) << 16) | get16(at + 2);
}

static SOCKET open_socket(int type, uint32_t ip, uint16_t port)
{
    SOCKET opened = socket(AF_INET, type, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(ip);
    u_long nonblocking = 1;
    if (opened == INVALID_SOCKET || ioctlsocket(opened, FIONBIO, &nonblocking) != 0 ||
        bind(opened, (const sockaddr*)&address, sizeof(address)) != 0)
    {
        closesocket(opened);
        return INVALID_SOCKET;
    }
    return opened;
}
