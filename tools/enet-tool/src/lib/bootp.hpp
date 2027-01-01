// PLC Enet Tool - BOOTP/DHCP packets, server and probe
//
// The server only answers MAC addresses it was given (assignments). Every other request is
// reported and ignored, so it can't hand out addresses to anything else on the network.
// Replies are always broadcast (the device has no IP yet), out of the chosen NIC.
// Reference: RFC 951 (BOOTP), RFC 1542, RFC 2131 (DHCP), RFC 2132 (options), docs/enet-tool-design.md section 4.

#ifndef BOOTP_HPP
#define BOOTP_HPP

#include <stdint.h>
#include "net.hpp"

#define BOOTP_SERVER_PORT     67
#define BOOTP_CLIENT_PORT     68

#define BOOTP_OP_REQUEST      1
#define BOOTP_OP_REPLY        2
#define BOOTP_FLAG_BROADCAST  0x8000

#define BOOTP_FIXED_SIZE      236     // fixed header, before the magic cookie and options
#define BOOTP_MIN_SIZE        300     // replies are padded to at least this (RFC 951 / 1542)
#define BOOTP_MAX_SIZE        576

#define BOOTP_MAX_ASSIGNMENTS 64

// DHCP message types (option 53). 0 = plain BOOTP (no option 53).
#define BOOTP_PLAIN           0
#define DHCP_DISCOVER         1
#define DHCP_OFFER            2
#define DHCP_REQUEST          3
#define DHCP_DECLINE          4
#define DHCP_ACK              5
#define DHCP_NAK              6
#define DHCP_RELEASE          7
#define DHCP_INFORM           8

struct BootpPacket
{
    uint8_t  op;
    uint32_t xid;
    uint16_t secs;
    uint16_t flags;
    uint32_t ciaddr;
    uint32_t yiaddr;
    uint32_t siaddr;
    uint32_t giaddr;
    uint8_t  mac[6];

    // from options (0 / empty when absent)
    int      dhcp_type;           // BOOTP_PLAIN or DHCP_*
    uint32_t requested_ip;        // 50
    uint32_t server_id;           // 54
    uint32_t mask;                // 1
    uint32_t router;              // 3 (first one)
    uint32_t lease_s;             // 51
    char     hostname[64];        // 12
    char     vendor_class[64];    // 60
};

// Parses a BOOTP/DHCP packet (request or reply). Ethernet hardware (htype 1, hlen 6) only.
bool bootp_parse(const uint8_t *buf, int len, BootpPacket *out);

// Builds a reply to request. reply_type is BOOTP_PLAIN (BOOTREPLY), DHCP_OFFER, DHCP_ACK or DHCP_NAK.
// OFFER/ACK/BOOTREPLY carry your_ip, mask, gateway (if not 0) and an infinite lease (DHCP).
// Returns the length (padded to BOOTP_MIN_SIZE), or 0 if cap is too small.
int bootp_build_reply(uint8_t *buf, int cap, const BootpPacket *request, int reply_type,
                      uint32_t your_ip, uint32_t server_ip, uint32_t mask, uint32_t gateway);

// Builds a client request: BOOTP_PLAIN, DHCP_DISCOVER or DHCP_REQUEST (with requested_ip and
// server_id if not 0, and option 60 vendor_class for DHCP if not NULL). Broadcast flag set.
// Returns the length, or 0 if cap is too small.
int bootp_build_request(uint8_t *buf, int cap, const uint8_t mac[6], uint32_t xid, int dhcp_type,
                        uint32_t requested_ip, uint32_t server_id, const char *vendor_class);

// "BOOTREQUEST", "DHCPDISCOVER", ... ("BOOTREPLY" for a plain reply)
const char *bootp_type_name(int dhcp_type, uint8_t op);

// ---------------------------------------------------------------------------------------------
// server

struct BootpAssignment
{
    uint8_t  mac[6];
    uint32_t ip;
    bool     done;                // the device got its address (DHCPACK or BOOTREPLY sent)
};

enum BootpAction
{
    BOOTP_ACTION_IGNORED,         // not an assigned MAC
    BOOTP_ACTION_REPLIED,         // plain BOOTP: BOOTREPLY sent (assignment done)
    BOOTP_ACTION_OFFERED,         // DHCPOFFER sent
    BOOTP_ACTION_ACKED,           // DHCPACK sent (assignment done)
    BOOTP_ACTION_NAKED,           // DHCPNAK sent: device asked for a different address
    BOOTP_ACTION_OTHER_SERVER,    // DHCPREQUEST for another server's offer
    BOOTP_ACTION_DECLINED,        // device says the address is already in use
    BOOTP_ACTION_LOGGED,          // release / inform / other: nothing to do
    BOOTP_ACTION_SEND_FAILED,     // the reply couldn't be sent; the device will ask again
};

struct BootpEvent
{
    uint32_t    time_ms;          // since the server started
    uint32_t    from_ip;          // UDP source (usually 0.0.0.0)
    BootpPacket request;
    BootpAction action;
    uint32_t    ip;               // address offered / assigned, if any
    int         assignment;       // index into assignments, -1 if none
};

struct BootpServer
{
    NetSocket       sock;
    uint32_t        nic_ip;
    uint32_t        mask;
    uint32_t        gateway;
    uint32_t        start_ms;
    BootpAssignment assignments[BOOTP_MAX_ASSIGNMENTS];
    int             assignment_count;
    char            error[256];
};

// Listens on nic_ip:67. assignments are copied.
bool bootp_server_start(BootpServer *s, uint32_t nic_ip, uint32_t mask, uint32_t gateway,
                        const BootpAssignment *assignments, int count);

// What the server did with a request, in words ("DHCPOFFER sent", "ignored (not assigned)", ...)
const char *bootp_action_text(BootpAction action);

// Adds / removes an assignment while running. Add fails if full or the MAC or IP is already listed.
bool bootp_server_add(BootpServer *s, const uint8_t mac[6], uint32_t ip);
void bootp_server_remove(BootpServer *s, int index);

// Handles waiting requests. Writes up to max events; returns the count, or -1 on error.
int  bootp_server_poll(BootpServer *s, BootpEvent *events, int max);
void bootp_server_stop(BootpServer *s);

// ---------------------------------------------------------------------------------------------
// probe: act like a device asking for an address and report every server that answers.
// Never sends a DHCPREQUEST, so it never takes a lease.

#define BOOTP_PROBE_MAX_REPLIES 32
#define BOOTP_PROBE_RESEND_MS   2000

struct BootpProbeReply
{
    uint32_t    from_ip;          // UDP source of the reply
    uint32_t    time_ms;          // since the first request
    BootpPacket reply;
};

struct BootpProbe
{
    NetSocket       sock;
    uint32_t        broadcast_ip;
    uint8_t         mac[6];
    bool            send_bootp;
    bool            send_dhcp;
    uint32_t        xid_bootp;
    uint32_t        xid_dhcp;
    uint32_t        start_ms;
    uint32_t        timeout_ms;
    bool            resent;
    BootpProbeReply replies[BOOTP_PROBE_MAX_REPLIES];
    int             count;
    char            error[256];
};

// Binds nic_ip:68 and broadcasts the request(s) to port 67; sends them once more after BOOTP_PROBE_RESEND_MS.
bool bootp_probe_start(BootpProbe *p, uint32_t nic_ip, const uint8_t mac[6], bool send_bootp, bool send_dhcp, int timeout_ms);
bool bootp_probe_poll(BootpProbe *p);     // false once finished or on error
void bootp_probe_stop(BootpProbe *p);

#endif
