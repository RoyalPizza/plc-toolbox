#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// CIP explicit messages: building requests and reading replies. Pure byte work, no sockets.
// Layouts: docs/cip/protocol-ethernet-ip.md (sections 3, 4.1, 12), checked against the
// Wireshark dissector and OpENer sources in docs/cip/.

constexpr uint8_t CIP_GET_ATTRIBUTES_ALL = 0x01;
constexpr uint8_t CIP_GET_ATTRIBUTE_SINGLE = 0x0E;
constexpr uint8_t CIP_SET_ATTRIBUTE_SINGLE = 0x10;
constexpr uint8_t CIP_UNCONNECTED_SEND = 0x52;
constexpr uint8_t CIP_GET_AND_CLEAR = 0x4C; // counters: reply, then zero them
constexpr uint8_t CIP_REPLY_BIT = 0x80;

constexpr uint16_t CIP_CLASS_IDENTITY = 0x01;
constexpr uint16_t CIP_CLASS_CONNECTION_MANAGER = 0x06;
constexpr uint16_t CIP_CLASS_DLR = 0x47;
constexpr uint16_t CIP_CLASS_TCP_IP = 0xF5;
constexpr uint16_t CIP_CLASS_ETHERNET_LINK = 0xF6;

// General status codes the program acts on.
constexpr uint8_t CIP_STATUS_SUCCESS = 0x00;
constexpr uint8_t CIP_STATUS_CONNECTION_FAILURE = 0x01;
constexpr uint8_t CIP_STATUS_PATH_DESTINATION_UNKNOWN = 0x05;
constexpr uint8_t CIP_STATUS_SERVICE_NOT_SUPPORTED = 0x08;
constexpr uint8_t CIP_STATUS_ATTRIBUTE_NOT_SUPPORTED = 0x14;
constexpr uint8_t CIP_STATUS_OBJECT_DOES_NOT_EXIST = 0x16;

// The backplane port of a Rockwell adapter or chassis, for routing to a slot.
constexpr uint8_t CIP_PORT_BACKPLANE = 1;

// A message router reply.
struct CipReply
{
    uint8_t service = 0; // the request's service code, reply bit cleared
    uint8_t general_status = 0;
    std::vector<uint16_t> extended_status;
    std::vector<uint8_t> data;
};

// Reads little-endian CIP values from a reply. A read past the end sets ok to false and returns
// zero, so a parser can read every field and check ok once at the end.
struct CipReader
{
    const uint8_t* data = nullptr;
    size_t len = 0;
    size_t position = 0;
    bool ok = true;
};

// Builds Get_Attribute_Single on class/instance/attribute.
void cip_build_get_attribute(uint16_t class_id, uint32_t instance, uint16_t attribute,
                             std::vector<uint8_t>& out);

// Builds Get_And_Clear on a counters attribute: the device replies with the counters, then sets
// them to zero.
void cip_build_get_and_clear(uint16_t class_id, uint32_t instance, uint16_t attribute,
                             std::vector<uint8_t>& out);

// Builds Set_Attribute_Single writing zero to a 16-bit counter. The program sets nothing else.
void cip_build_zero_counter(uint16_t class_id, uint32_t instance, uint16_t attribute,
                            std::vector<uint8_t>& out);

// Builds Get_Attributes_All on class/instance.
void cip_build_get_all(uint16_t class_id, uint32_t instance, std::vector<uint8_t>& out);

// Wraps an embedded request in Unconnected_Send to the Connection Manager, routed out of port
// to link address (on a backplane: the slot). timeout_ms is rounded up to whole ticks.
void cip_build_unconnected_send(const std::vector<uint8_t>& embedded, uint8_t port,
                                uint8_t link_address, int timeout_ms, std::vector<uint8_t>& out);

// Parses a message router reply. Returns false if the bytes are too short or not a reply.
bool cip_parse_reply(const uint8_t* data, size_t len, CipReply& out);

// "0x01 Connection failure, extended 0x0204 Unconnected request timed out" and the like.
std::string cip_status_text(const CipReply& reply);

// The name of a general status code, "" if unknown.
const char* cip_general_status_name(uint8_t status);

// The name of a Connection Manager extended status, "" if unknown.
const char* cip_extended_status_name(uint16_t status);

CipReader cip_reader(const std::vector<uint8_t>& data);
uint8_t cip_read_u8(CipReader& reader);
uint16_t cip_read_u16(CipReader& reader);
uint32_t cip_read_u32(CipReader& reader);
uint64_t cip_read_u64(CipReader& reader);

// Copies count bytes out; zeros them if the reader runs out.
void cip_read_bytes(CipReader& reader, uint8_t* out, size_t count);

// A SHORT_STRING: one length byte, then the characters.
std::string cip_read_short_string(CipReader& reader);

// A STRING: a two-byte length, then the characters.
std::string cip_read_string(CipReader& reader);

// Appends little-endian values to a request.
void cip_put_u8(std::vector<uint8_t>& out, uint8_t value);
void cip_put_u16(std::vector<uint8_t>& out, uint16_t value);
void cip_put_u32(std::vector<uint8_t>& out, uint32_t value);
