#pragma once

// Building and reading the Ethernet frames that find devices: PROFINET DCP Identify and ARP (RFC
// 826). docs/protocol-profinet.md. IP addresses are numbers: 192.168.0.10 is 0xC0A8000A.
//
// Only questions are built here, never anything that changes a device, so a program that must not
// change one (tools/abb-plc) compiles this file and not profinet.cpp.

#include <array>
#include <cstdint>
#include <string>

typedef std::array<uint8_t, 6> MacAddress;

constexpr int FRAME_MIN_LEN = 60; // the shortest Ethernet frame, without its checksum
constexpr int FRAME_MAX_LEN = 1518;
constexpr int ETHERNET_HEADER = 14;
constexpr uint16_t TYPE_PROFINET = 0x8892;

// What a PROFINET device says about itself.
struct DcpDevice
{
    MacAddress mac = {};
    bool has_name = false; // whether it said anything about its name, and its address
    bool has_ip = false;
    std::string station_name;
    std::string type; // the maker's text, e.g. the module type
    uint32_t ip = 0;  // 0: none given yet
    uint32_t mask = 0;
    uint32_t gateway = 0;
    bool ip_conflict = false;
    bool has_device_id = false;
    uint16_t vendor_id = 0;
    uint16_t device_id = 0;
    uint8_t role = 0;      // bit 0 IO device, 1 IO controller, 2 multidevice, 3 supervisor
    uint16_t instance = 1; // which one, in a box that is several devices
    uint16_t ip_info = 0;  // bits 0 and 1: 0 not set, 1 set, 2 set by DHCP
};

// Writes "every PROFINET device, identify yourself" (FRAME_MIN_LEN bytes).
void frame_build_dcp_identify(uint8_t* frame, const MacAddress& source, uint32_t transaction);

// Reads an answer to it. Returns false if the frame is anything else, or is cut short.
bool frame_parse_dcp_response(const uint8_t* frame, int len, DcpDevice& out);

// Reads the blocks of an answer, each with its block info, into out. Returns false if one is cut
// short.
bool frame_read_dcp_blocks(const uint8_t* blocks, int len, DcpDevice& out);

// The part after the Ethernet header, past a VLAN tag if there is one; nullptr if the frame isn't
// of this type.
const uint8_t* frame_payload(const uint8_t* frame, int len, uint16_t type, int& payload_len);

// Writes "who has this address" (FRAME_MIN_LEN bytes). source_ip 0 if we have none in that
// range.
void frame_build_arp_request(uint8_t* frame, const MacAddress& source, uint32_t source_ip,
                             uint32_t target_ip);

// Reads who sent an ARP frame. Returns false if it isn't ARP or gives no address.
bool frame_parse_arp_sender(const uint8_t* frame, int len, MacAddress& mac, uint32_t& ip);

// "IO device", "IO controller", ... joined by commas.
std::string frame_dcp_role_text(uint8_t role);

// "192.168.0.10".
std::string frame_ip_text(uint32_t ip);

// "00-24-59-01-02-03".
std::string frame_mac_text(const MacAddress& mac);
