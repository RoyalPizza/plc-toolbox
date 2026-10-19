// PLC Enet Tool - ARP: passive listener and active scan (needs Npcap, see raw.hpp)
//
// Every IPv4 device answers ARP for its own address, and EtherNet/IP devices send a gratuitous
// ARP / ACD announcement (RFC 5227) at power-up. Listening catches devices on any subnet.
// Reference: RFC 826 (ARP), RFC 5227 (ACD), docs/downloaded/ieee-oui.csv (MAC vendors).

#ifndef ARP_HPP
#define ARP_HPP

#include <stdint.h>
#include "net.hpp"
#include "raw.hpp"

#define ARP_FRAME_SIZE   60           // minimum Ethernet frame (without FCS); ARP is padded to this
#define ARP_MAX_HOSTS    1024
#define ARP_SCAN_MAX     65536        // most addresses one scan will send to
#define ARP_SCAN_RATE    1000         // requests per second

#define ARP_OP_REQUEST   1
#define ARP_OP_REPLY     2

enum ArpKind
{
    ARP_KIND_REQUEST,                 // ordinary "who has"
    ARP_KIND_REPLY,                   // ordinary "is at"
    ARP_KIND_PROBE,                   // ACD probe: sender IP 0.0.0.0, target IP is the address being claimed
    ARP_KIND_ANNOUNCE,                // gratuitous ARP / ACD announcement: sender IP == target IP
};

struct ArpPacket
{
    uint8_t  eth_dst[6];
    uint8_t  eth_src[6];
    uint16_t op;
    uint8_t  sender_mac[6];
    uint32_t sender_ip;
    uint8_t  target_mac[6];
    uint32_t target_ip;
};

// One (IP, MAC) pair seen on the wire
struct ArpHost
{
    uint32_t ip;
    uint8_t  mac[6];
    ArpKind  kind;                    // how it was first seen
    uint32_t first_ms;                // time since start
    uint32_t last_ms;
    int      packets;
};

// Builds a broadcast ARP request for target_ip, padded to ARP_FRAME_SIZE.
// sender_ip 0 makes it an ACD-style probe. Returns the frame length, or 0 if cap is too small.
int arp_build_request(uint8_t *frame, int cap, const uint8_t our_mac[6], uint32_t sender_ip, uint32_t target_ip);

// Parses an Ethernet II ARP frame (IPv4 over Ethernet), with or without one 802.1Q VLAN tag.
bool arp_parse(const uint8_t *frame, int len, ArpPacket *out);

ArpKind     arp_kind(const ArpPacket *p);
const char *arp_kind_name(ArpKind kind);

// Scan range: "10.0.0.0/24" (prefix 16..32), "10.0.0.5-10.0.0.40", or one IP.
bool arp_parse_range(const char *text, uint32_t *first, uint32_t *last);

// "Rockwell Automation" for Rockwell MAC prefixes (IEEE registry), NULL otherwise.
const char *arp_mac_vendor(const uint8_t mac[6]);

// Passive listener: records every (IP, MAC) pair from ARP traffic. Ignores the NIC's own frames.
struct ArpListen
{
    RawHandle raw;
    uint8_t   our_mac[6];
    uint32_t  start_ms;
    uint32_t  timeout_ms;             // 0 = until stopped
    ArpHost   hosts[ARP_MAX_HOSTS];
    int       count;
    int       frames;                 // ARP frames seen
    char      error[256];
};

bool arp_listen_start(ArpListen *l, const NetAdapter *nic, int timeout_ms);
bool arp_listen_poll(ArpListen *l);   // false once finished or on error
void arp_listen_stop(ArpListen *l);

// Active scan: sends an ARP request to every address in [first_ip, last_ip] and collects the replies.
// sender_ip is normally the NIC's IP; 0 sends ACD-style probes instead.
struct ArpScan
{
    RawHandle raw;
    uint8_t   our_mac[6];
    uint32_t  sender_ip;
    uint32_t  first_ip;
    uint32_t  total;                  // addresses to send to
    uint32_t  sent;
    uint32_t  start_ms;
    uint32_t  done_sending_ms;
    uint32_t  wait_ms;                // how long to wait for replies after the last request
    ArpHost   hosts[ARP_MAX_HOSTS];
    int       count;
    char      error[256];
};

bool arp_scan_start(ArpScan *s, const NetAdapter *nic, uint32_t sender_ip, uint32_t first_ip, uint32_t last_ip, int wait_ms);
bool arp_scan_poll(ArpScan *s);       // false once finished or on error
void arp_scan_stop(ArpScan *s);

#endif
