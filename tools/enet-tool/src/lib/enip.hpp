// PLC Enet Tool - EtherNet/IP encapsulation, ListIdentity, discovery
//
// Reference: docs/downloaded/opener/encap.c, docs/downloaded/wireshark/packet-enip.c, docs/enet-tool-design.md section 3.

#ifndef ENIP_HPP
#define ENIP_HPP

#include <stdint.h>
#include "net.hpp"

#define ENIP_PORT                   44818
#define ENIP_HEADER_SIZE            24
#define ENIP_CMD_LIST_IDENTITY      0x0063
#define ENIP_CMD_REGISTER_SESSION   0x0065
#define ENIP_CMD_UNREGISTER_SESSION 0x0066
#define ENIP_CMD_SEND_RR_DATA       0x006F

#define ENIP_ITEM_NULL_ADDRESS      0x0000
#define ENIP_ITEM_CIP_IDENTITY      0x000C
#define ENIP_ITEM_UNCONNECTED_DATA  0x00B2

#define ENIP_DEFAULT_MAX_DELAY_MS   2000
#define ENIP_MAX_DEVICES            256
#define ENIP_MAX_RAW                512

struct EnipIdentity
{
    uint32_t from_ip;              // UDP source address of the reply
    uint32_t reported_ip;          // IP inside the reply (the device's configured address)
    uint16_t reported_port;
    uint16_t encap_version;
    uint16_t vendor_id;
    uint16_t device_type;
    uint16_t product_code;
    uint8_t  rev_major;
    uint8_t  rev_minor;
    uint16_t status;
    uint32_t serial;
    char     product_name[33];     // SHORT_STRING, non-printable chars replaced with '?'
    uint8_t  state;                // 0xFF if the reply left it out
    uint32_t reply_ms;             // time from request to reply

    uint8_t  raw[ENIP_MAX_RAW];    // the reply as received (truncated to ENIP_MAX_RAW)
    int      raw_len;
};

struct EnipDiscovery
{
    NetSocket    sock;
    bool         unicast;          // true: sent to one IP, finish on the first reply
    uint32_t     start_ms;
    uint32_t     timeout_ms;
    EnipIdentity devices[ENIP_MAX_DEVICES];
    int          count;
    int          duplicates;       // valid replies from devices already in the list
    int          ignored;          // packets that weren't valid ListIdentity replies
    char         error[256];
};

struct EnipHeader
{
    uint16_t command;
    uint16_t length;               // bytes after the 24-byte header
    uint32_t session;
    uint32_t status;
};

// Writes a 24-byte encapsulation header (sender context and options zero).
void enip_write_header(uint8_t *buf, uint16_t command, uint16_t length, uint32_t session);
void enip_read_header(const uint8_t *buf, EnipHeader *out);

// Text for a non-zero encapsulation status.
const char *enip_status_text(uint32_t status);

// Builds a ListIdentity request. max_delay_ms goes in the sender context (0 = device default of 2000 ms).
// Returns the request length (ENIP_HEADER_SIZE), or 0 if cap is too small.
int enip_build_list_identity(uint8_t *buf, int cap, uint16_t max_delay_ms);

// Builds a ListIdentity reply from id's reported_ip/port, identity fields and product_name
// (the device side: used by the fake device and selftest). context is the request's sender context.
// Returns the length, or 0 if cap is too small.
int enip_build_list_identity_reply(uint8_t *buf, int cap, const EnipIdentity *id, const uint8_t context[8]);

// Parses a ListIdentity reply. Fills every field except from_ip, reply_ms and raw.
// Returns false if the packet isn't a well-formed reply.
bool enip_parse_list_identity(const uint8_t *buf, int len, EnipIdentity *out);

// Discovery: start, then call poll until it returns false, then stop.
// target_ip 0 = broadcast to 255.255.255.255, otherwise unicast to that IP.
bool enip_discovery_start(EnipDiscovery *d, uint32_t nic_ip, uint32_t target_ip, int max_delay_ms, int timeout_ms);
bool enip_discovery_poll(EnipDiscovery *d);
void enip_discovery_stop(EnipDiscovery *d);

// Names for display. NULL if unknown.
const char *enip_vendor_name(uint16_t vendor_id);
const char *enip_device_type_name(uint16_t device_type);

#endif
