#include "net/frames.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

constexpr int ETHERNET_HEADER = 14;
constexpr int VLAN_TAG = 4;
constexpr uint16_t TYPE_VLAN = 0x8100;
constexpr uint16_t TYPE_ARP = 0x0806;
constexpr uint16_t TYPE_PROFINET = 0x8892;

// DCP: frame id, service id, service type, transaction (4), delay or reserved (2), length (2).
constexpr int DCP_HEADER = 12;
constexpr uint16_t FRAME_IDENTIFY_REQUEST = 0xFEFE;
constexpr uint16_t FRAME_IDENTIFY_RESPONSE = 0xFEFF;
constexpr uint8_t SERVICE_IDENTIFY = 5;
constexpr uint8_t SERVICE_REQUEST = 0;
constexpr uint8_t SERVICE_RESPONSE = 1;
constexpr uint16_t RESPONSE_DELAY = 0x0080; // devices spread their answers over about a second
constexpr uint8_t OPTION_IP = 1;
constexpr uint8_t OPTION_DEVICE = 2;
constexpr uint8_t OPTION_ALL = 0xFF;
constexpr uint8_t SUBOPTION_IP_PARAMETER = 2;
constexpr uint8_t SUBOPTION_TYPE = 1;
constexpr uint8_t SUBOPTION_NAME = 2;
constexpr uint8_t SUBOPTION_DEVICE_ID = 3;
constexpr uint8_t SUBOPTION_ROLE = 4;
constexpr uint16_t IP_CONFLICT_BIT = 0x0080;
constexpr MacAddress DCP_MULTICAST = { 0x01, 0x0E, 0xCF, 0x00, 0x00, 0x00 };

constexpr int ARP_LEN = 28;
constexpr uint16_t ARP_ETHERNET = 1;
constexpr uint16_t ARP_IPV4 = 0x0800;
constexpr uint16_t ARP_REQUEST = 1;

static const uint8_t* payload_of(const uint8_t* frame, int len, uint16_t type, int& payload_len);
static void read_dcp_block(uint8_t option, uint8_t suboption, const uint8_t* data, int len,
                           DcpDevice& out);
static std::string text_of(const uint8_t* data, int len);
static void put_header(uint8_t* frame, const MacAddress& target, const MacAddress& source,
                       uint16_t type);
static void put16(uint8_t* at, uint16_t value);
static void put32(uint8_t* at, uint32_t value);
static uint16_t get16(const uint8_t* at);
static uint32_t get32(const uint8_t* at);

void frame_build_dcp_identify(uint8_t* frame, const MacAddress& source, uint32_t transaction)
{
    memset(frame, 0, FRAME_MIN_LEN);
    put_header(frame, DCP_MULTICAST, source, TYPE_PROFINET);
    uint8_t* dcp = frame + ETHERNET_HEADER;
    put16(dcp, FRAME_IDENTIFY_REQUEST);
    dcp[2] = SERVICE_IDENTIFY;
    dcp[3] = SERVICE_REQUEST;
    put32(dcp + 4, transaction);
    put16(dcp + 8, RESPONSE_DELAY);
    put16(dcp + 10, 4); // one block, with no data: "all"
    dcp[12] = OPTION_ALL;
    dcp[13] = OPTION_ALL;
}

bool frame_parse_dcp_response(const uint8_t* frame, int len, DcpDevice& out)
{
    int payload_len = 0;
    const uint8_t* dcp = payload_of(frame, len, TYPE_PROFINET, payload_len);
    if (dcp == nullptr || payload_len < DCP_HEADER || get16(dcp) != FRAME_IDENTIFY_RESPONSE ||
        dcp[2] != SERVICE_IDENTIFY || dcp[3] != SERVICE_RESPONSE)
    {
        return false;
    }
    int end = DCP_HEADER + get16(dcp + 10);
    if (end > payload_len)
    {
        return false;
    }

    out = DcpDevice{};
    std::copy(frame + 6, frame + 12, out.mac.begin());
    int at = DCP_HEADER;
    while (at + 4 <= end)
    {
        int block_len = get16(dcp + at + 2);
        if (at + 4 + block_len > end)
        {
            return false;
        }
        read_dcp_block(dcp[at], dcp[at + 1], dcp + at + 4, block_len, out);
        at += 4 + block_len + (block_len & 1); // blocks start on even bytes
    }
    return true;
}

void frame_build_arp_request(uint8_t* frame, const MacAddress& source, uint32_t source_ip,
                             uint32_t target_ip)
{
    MacAddress broadcast;
    broadcast.fill(0xFF);
    memset(frame, 0, FRAME_MIN_LEN);
    put_header(frame, broadcast, source, TYPE_ARP);
    uint8_t* arp = frame + ETHERNET_HEADER;
    put16(arp, ARP_ETHERNET);
    put16(arp + 2, ARP_IPV4);
    arp[4] = 6;
    arp[5] = 4;
    put16(arp + 6, ARP_REQUEST);
    std::copy(source.begin(), source.end(), arp + 8);
    put32(arp + 14, source_ip);
    put32(arp + 24, target_ip);
}

bool frame_parse_arp_sender(const uint8_t* frame, int len, MacAddress& mac, uint32_t& ip)
{
    int payload_len = 0;
    const uint8_t* arp = payload_of(frame, len, TYPE_ARP, payload_len);
    if (arp == nullptr || payload_len < ARP_LEN || get16(arp) != ARP_ETHERNET ||
        get16(arp + 2) != ARP_IPV4 || arp[4] != 6 || arp[5] != 4)
    {
        return false;
    }
    std::copy(arp + 8, arp + 14, mac.begin());
    ip = get32(arp + 14);
    if (ip == 0)
    {
        // Checking an address before taking it (RFC 5227): the address is the target.
        ip = get32(arp + 24);
    }
    return ip != 0;
}

std::string frame_dcp_role_text(uint8_t role)
{
    constexpr std::array<const char*, 4> ROLES = { "IO device", "IO controller", "multidevice",
                                                   "supervisor" };
    std::string text;
    for (size_t i = 0; i < ROLES.size(); i++)
    {
        if ((role & (1 << i)) != 0)
        {
            text += text.empty() ? "" : ", ";
            text += ROLES[i];
        }
    }
    return text;
}

std::string frame_ip_text(uint32_t ip)
{
    char text[16];
    snprintf(text, sizeof(text), "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF,
             ip & 0xFF);
    return text;
}

std::string frame_mac_text(const MacAddress& mac)
{
    char text[18];
    snprintf(text, sizeof(text), "%02X-%02X-%02X-%02X-%02X-%02X", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    return text;
}

bool frame_is_abb_plc_mac(const MacAddress& mac)
{
    bool automation_products = mac[0] == 0x00 && mac[1] == 0x24 && mac[2] == 0x59;
    bool abb_ag = mac[0] == 0x00 && mac[1] == 0x0C && mac[2] == 0xDE;
    return automation_products || abb_ag;
}

// The part after the Ethernet header, past a VLAN tag if there is one; nullptr if the frame
// isn't of this type.
static const uint8_t* payload_of(const uint8_t* frame, int len, uint16_t type, int& payload_len)
{
    int header = ETHERNET_HEADER;
    if (len >= header + VLAN_TAG && get16(frame + 12) == TYPE_VLAN)
    {
        header += VLAN_TAG;
    }
    if (len < header || get16(frame + header - 2) != type)
    {
        return nullptr;
    }
    payload_len = len - header;
    return frame + header;
}

// In an answer, every block's data starts with two bytes of block info.
static void read_dcp_block(uint8_t option, uint8_t suboption, const uint8_t* data, int len,
                           DcpDevice& out)
{
    if (len < 2)
    {
        return;
    }
    uint16_t info = get16(data);
    const uint8_t* value = data + 2;
    int value_len = len - 2;
    if (option == OPTION_IP && suboption == SUBOPTION_IP_PARAMETER && value_len >= 12)
    {
        out.ip = get32(value);
        out.mask = get32(value + 4);
        out.gateway = get32(value + 8);
        out.ip_conflict = (info & IP_CONFLICT_BIT) != 0;
    }
    if (option != OPTION_DEVICE)
    {
        return;
    }
    switch (suboption)
    {
        case SUBOPTION_TYPE:
            out.type = text_of(value, value_len);
            break;

        case SUBOPTION_NAME:
            out.station_name = text_of(value, value_len);
            break;

        case SUBOPTION_DEVICE_ID:
            if (value_len >= 4)
            {
                out.has_device_id = true;
                out.vendor_id = get16(value);
                out.device_id = get16(value + 2);
            }
            break;

        case SUBOPTION_ROLE:
            out.role = value_len >= 1 ? value[0] : (uint8_t)0;
            break;

        default:
            break;
    }
}

// Some devices fill the rest of a name with zeros, which would hide everything shown after it.
static std::string text_of(const uint8_t* data, int len)
{
    std::string text((const char*)data, (size_t)len);
    return text.substr(0, text.find('\0'));
}

static void put_header(uint8_t* frame, const MacAddress& target, const MacAddress& source,
                       uint16_t type)
{
    std::copy(target.begin(), target.end(), frame);
    std::copy(source.begin(), source.end(), frame + 6);
    put16(frame + 12, type);
}

static void put16(uint8_t* at, uint16_t value)
{
    at[0] = (uint8_t)(value >> 8);
    at[1] = (uint8_t)value;
}

static void put32(uint8_t* at, uint32_t value)
{
    put16(at, (uint16_t)(value >> 16));
    put16(at + 2, (uint16_t)value);
}

static uint16_t get16(const uint8_t* at)
{
    return (uint16_t)((at[0] << 8) | at[1]);
}

static uint32_t get32(const uint8_t* at)
{
    return ((uint32_t)get16(at) << 16) | get16(at + 2);
}
