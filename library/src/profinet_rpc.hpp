#pragma once

#include "profinet_frames.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// Reading a PROFINET device's records: its ports, who is at the other end of each cable, errors,
// and its order and serial number. Read Implicit, over DCE RPC on UDP port 34964. Only reads are
// built here. docs/protocol-profinet.md section 4.

constexpr uint16_t PN_RPC_PORT = 34964;
constexpr int PN_RPC_MAX = 1472; // one UDP packet

constexpr uint16_t PN_RECORD_PORT = 0x802A;       // PDPortDataReal
constexpr uint16_t PN_RECORD_COUNTERS = 0x8072;   // PDPortStatistic
constexpr uint16_t PN_RECORD_INTERFACE = 0x8080;  // PDInterfaceDataReal
constexpr uint16_t PN_RECORD_IM0 = 0xAFF0;        // who made it
constexpr uint16_t PN_RECORD_IM1 = 0xAFF1;        // function and location, as somebody typed them
constexpr uint16_t PN_RECORD_IM3 = 0xAFF3;        // a description, the same
constexpr uint16_t PN_SUBSLOT_INTERFACE = 0x8000; // of slot 0; its ports are 0x8001 and on

typedef std::array<uint8_t, 16> PnUuid;

// What a port says is at the other end of its cable.
struct PnPeer
{
    std::string port;    // "port-002"
    std::string station; // the device's name
    MacAddress mac = {};
};

struct PnPort
{
    int number = 0;
    std::string name;   // "port-001"
    uint8_t link = 0;   // 1 up, 2 down; the rest in pn_link_text
    uint16_t mau = 0;   // what kind of Ethernet, pn_mau_text
    uint32_t media = 0; // 1 copper, 2 fibre, 3 radio
    std::vector<PnPeer> peers;
    bool has_counters = false; // since the device started
    uint32_t in_octets = 0;
    uint32_t out_octets = 0;
    uint32_t in_discards = 0;
    uint32_t out_discards = 0;
    uint32_t in_errors = 0;
    uint32_t out_errors = 0;
};

enum class PnDetailsState
{
    NONE,
    READING,
    DONE,
    FAILED, // nothing could be read; error says why
};

struct PnDetails
{
    PnDetailsState state = PnDetailsState::NONE;
    std::string error;
    bool has_identity = false;
    uint16_t vendor_id = 0;
    std::string order_id;
    std::string serial;
    uint16_t hardware = 0;
    std::string software; // "V1.2.3"
    std::string function;
    std::string location;
    std::string description;
    bool has_interface = false;
    MacAddress interface_mac = {};
    std::vector<PnPort> ports;
};

struct PnReadRequest
{
    PnUuid activity = {}; // ours, the same for all requests to one device
    uint32_t sequence = 0;
    uint16_t vendor_id = 0; // the device's own, from DCP: it is asked by them
    uint16_t device_id = 0;
    uint16_t instance = 1;
    uint16_t slot = 0;
    uint16_t subslot = 1;
    uint16_t index = 0;
};

struct PnReadAnswer
{
    uint32_t status = 0; // PNIOStatus, 0 is good
    const uint8_t* record = nullptr;
    int record_len = 0;
};

// Returns the packet's length.
int pn_rpc_build_read(uint8_t* packet, const PnReadRequest& request);

// 1: this request's answer. 0: something else, ignore it. -1: an answer that can't be used; error
// says why.
int pn_rpc_parse(const uint8_t* packet, int len, const PnReadRequest& request, PnReadAnswer& out,
                 std::string& error);

// Puts one record into details, or into port for those of a port. False if it isn't that record,
// or is cut short.
bool pn_record_identity(const uint8_t* record, int len, PnDetails& details);
bool pn_record_function(const uint8_t* record, int len, PnDetails& details);
bool pn_record_description(const uint8_t* record, int len, PnDetails& details);
bool pn_record_interface(const uint8_t* record, int len, PnDetails& details);
bool pn_record_port(const uint8_t* record, int len, PnPort& port);
bool pn_record_counters(const uint8_t* record, int len, PnPort& port);

// "up", "down", ...
const char* pn_link_text(uint8_t link);

// "100 Mbit full duplex", or "" when the device doesn't say.
std::string pn_mau_text(uint16_t mau);

// "the device has no such record", ...
std::string pn_status_text(uint32_t status);
