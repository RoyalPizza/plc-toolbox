#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// The pretend EtherNet/IP devices: what each one holds, and its answer to a CIP request. Bytes on
// the wire are kept in std::string. No sockets here (sim_main.cpp has them).

constexpr int SIM_INTERFACE_COUNTERS = 11; // Ethernet Link attribute 4
constexpr int SIM_MEDIA_COUNTERS = 12;     // Ethernet Link attribute 5
constexpr int SIM_CONNECTION_COUNTERS = 8; // Connection Manager attributes 1 to 8

// What a device does to its answers. Everything but NONE and the two slow ones is broken on
// purpose.
enum class SimFault
{
    NONE,
    GARBAGE,    // random bytes for every request
    HUGE_REPLY, // a header that says 65535 bytes follow, then two
    HANG,       // accepts the connection and never answers
    DRIP,       // correct, one byte every 150 ms
    SLAM,       // accepts and closes at once
    MUTATE,     // correct with 1 to 4 random bytes changed
    CUT_SHORT,  // the CIP reply cut at a random length, all lengths consistent
    WRONG,      // for another session and another sender context
    FLOOD,      // correct, then 256 KB of junk
    BAD_CIP,    // valid framing, CIP with absurd sizes
    SLOW,       // correct after 700 ms
    RANDOM_CIP, // valid framing, a random CIP body
};

struct SimPort
{
    uint32_t speed = 100;
    uint32_t flags = 0x0F; // link up, full duplex, auto-negotiation done
    std::array<uint8_t, 6> mac = {};
    std::string label; // empty: the device has no such attribute
    std::array<uint32_t, SIM_INTERFACE_COUNTERS> interface_counters = {};
    std::array<uint32_t, SIM_MEDIA_COUNTERS> media_counters = {};
};

// A fault cause on one point of a POINT Guard module; points not listed have none.
struct SimPointFault
{
    int class_id = 0;
    int instance = 0;
    uint8_t cause = 0;
};

struct SimModule
{
    bool answers = true;
    std::string identity;
    int safety_code = 0; // product code of a POINT Guard module, 0 for any other
    std::vector<SimPointFault> faults;
};

struct SimDevice
{
    std::string ip;
    std::string identity;
    std::vector<SimPort> ports;
    bool has_ring = false;
    uint8_t ring_status = 0; // 0 normal, 1 ring fault
    bool has_connections = false;
    std::array<uint16_t, SIM_CONNECTION_COUNTERS> connections = {};
    bool has_cpu = false;
    uint16_t cpu = 0;
    bool has_backplane = false;
    std::vector<SimModule> slots;    // slots[0] is slot 1
    int ignore_sessions = 0;         // this many session requests get no answer
    bool refuse_clear = false;       // no counter resets of any kind
    bool only_get_and_clear = false; // connection counters refuse a plain zero
    SimFault fault = SimFault::NONE;
};

// Appends little-endian numbers.
void sim_put_u8(std::string& out, uint32_t value);
void sim_put_u16(std::string& out, uint32_t value);
void sim_put_u32(std::string& out, uint32_t value);
// Reads one; the caller has checked that it is there.
uint16_t sim_get_u16(const std::string& data, size_t at);

// The six devices of "enip-scan-sim devices".
void sim_make_devices(std::vector<SimDevice>& out);

// A healthy 1734-AENTR with 14 modules.
SimDevice sim_make_healthy(const std::string& ip, uint32_t serial);

// The devices.ini for them, FAKE_RACK_OFF at 127.0.0.5 (nothing there) included.
void sim_print_devices();

// Takes a message router request and fills reply. Resets change the device. Returns false for a
// request too broken to answer.
bool sim_answer(SimDevice& device, const std::string& request, std::string& reply);

// The ListIdentity reply's data.
std::string sim_list_identity(const SimDevice& device);
