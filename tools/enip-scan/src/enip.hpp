#pragma once

#include "cip.hpp"

#include <winsock2.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// EtherNet/IP encapsulation on TCP 44818: one session to one device, unconnected requests only
// (SendRRData). These use none of the device's I/O connections. Also ListIdentity over UDP,
// to find devices. Layouts: docs/cip/protocol-ethernet-ip.md section 2.

constexpr uint16_t ENIP_PORT = 44818;
constexpr size_t ENIP_HEADER_SIZE = 24;
constexpr uint16_t ENIP_LIST_IDENTITY = 0x0063;
constexpr uint16_t ENIP_REGISTER_SESSION = 0x0065;
constexpr uint16_t ENIP_UNREGISTER_SESSION = 0x0066;
constexpr uint16_t ENIP_SEND_RR_DATA = 0x006F;

// One TCP session. Requests on it are strictly one at a time.
struct EnipSession
{
    SOCKET socket = INVALID_SOCKET;
    uint32_t session_handle = 0;
    uint32_t next_context = 1;
    std::string ip;
    int timeout_ms = 0;
    bool trace = false;  // log every request and reply in hex
    std::string error;   // why the last call failed
};

// The 24-byte header every encapsulation message starts with.
struct EnipHeader
{
    uint16_t command = 0;
    uint16_t len = 0;
    uint32_t session_handle = 0;
    uint32_t status = 0;
    uint64_t sender_context = 0;
    uint32_t options = 0;
};

// What a device says about itself in a ListIdentity reply.
struct EnipIdentity
{
    std::string ip;
    uint16_t vendor = 0;
    uint16_t device_type = 0;
    uint16_t product_code = 0;
    uint8_t revision_major = 0;
    uint8_t revision_minor = 0;
    uint16_t status = 0;
    uint32_t serial = 0;
    std::string product_name;
    uint8_t state = 0;
};

// Connects to ip:44818 and registers a session. timeout_ms bounds the connect and each later
// reply. Returns false (reason in session.error) if the device doesn't answer.
bool enip_open(EnipSession& session, const std::string& ip, int timeout_ms, bool trace);

// Unregisters and closes. Safe to call on a session that never opened.
void enip_close(EnipSession& session);

// Sends one unconnected CIP request and waits for its reply. Returns false (reason in
// session.error) on a socket failure, a timeout or an encapsulation error; a CIP error is
// still a successful exchange, in reply.general_status.
bool enip_request(EnipSession& session, const std::vector<uint8_t>& request, CipReply& reply);

// Sends a ListIdentity datagram to every address (dotted IPv4 text) and collects the replies
// that arrive within wait_ms. Returns false if the UDP socket can't be used.
bool enip_list_identity(const std::vector<std::string>& addresses, int wait_ms,
                        std::vector<EnipIdentity>& found);

// Builds a whole encapsulation message: header plus payload.
void enip_build_message(uint16_t command, uint32_t session_handle, uint64_t sender_context,
                        const std::vector<uint8_t>& payload, std::vector<uint8_t>& out);

// Builds the SendRRData payload around a CIP request: interface handle, timeout and the
// two-item packet (null address, unconnected data).
void enip_build_rr_payload(const std::vector<uint8_t>& cip_request, uint16_t timeout_seconds,
                           std::vector<uint8_t>& out);

// Reads a header from at least ENIP_HEADER_SIZE bytes.
EnipHeader enip_parse_header(const uint8_t* data);

// Finds the CIP reply in a SendRRData reply payload (the unconnected data item). Returns false
// if the item list is malformed.
bool enip_parse_rr_payload(const uint8_t* data, size_t len, std::vector<uint8_t>& cip_reply);

// Parses a ListIdentity reply payload. Returns false if malformed.
bool enip_parse_list_identity(const uint8_t* data, size_t len, EnipIdentity& out);

// Dotted text for an IPv4 address held the CIP way (a little-endian UDINT, 10.1.2.3 =
// 0x0A010203).
std::string enip_ip_text(uint32_t address);

// Parses dotted IPv4 text into the CIP form. Returns false if it isn't an address.
bool enip_parse_ip(const std::string& text, uint32_t& address);
