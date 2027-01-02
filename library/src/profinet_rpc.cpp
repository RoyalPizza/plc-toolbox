#include "profinet_rpc.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

// The RPC header [C706 chapter 12, connectionless].
constexpr int RPC_HEADER = 80;
constexpr uint8_t RPC_VERSION = 4;
constexpr uint8_t RPC_REQUEST = 0;
constexpr uint8_t RPC_RESPONSE = 2;
constexpr uint8_t RPC_FAULT = 3;
constexpr uint8_t RPC_REJECT = 6;
constexpr uint8_t RPC_LAST_FRAGMENT = 0x02;
constexpr uint8_t RPC_FRAGMENT = 0x04;
constexpr uint8_t RPC_IDEMPOTENT = 0x20;
constexpr uint8_t RPC_LITTLE_ENDIAN = 0x10; // in the first byte of the data representation
constexpr uint16_t OPERATION_READ_IMPLICIT = 5;
constexpr int OBJECT_AT = 8;
constexpr int INTERFACE_AT = 24;
constexpr int ACTIVITY_AT = 40;

// PROFINET's identifiers, with the first three fields in big-endian order, as the header says.
constexpr uint8_t OBJECT[] = { 0xDE, 0xA0, 0x00, 0x00, 0x6C, 0x97, 0x11, 0xD1, 0x82, 0x71 };
constexpr uint8_t DEVICE_INTERFACE[] = { 0xDE, 0xA0, 0x00, 0x01, 0x6C, 0x97, 0x11, 0xD1,
                                         0x82, 0x71, 0x00, 0xA0, 0x24, 0x42, 0xDF, 0x7D };

constexpr int ARGUMENTS = 20; // in front of the blocks, in both directions
constexpr int READ_BLOCK = 64;
constexpr uint16_t BLOCK_READ_REQUEST = 0x0009;
constexpr uint16_t BLOCK_READ_RESPONSE = 0x8009;
constexpr uint16_t BLOCK_IM0 = 0x0020;
constexpr uint16_t BLOCK_IM1 = 0x0021;
constexpr uint16_t BLOCK_IM3 = 0x0023;
constexpr uint16_t BLOCK_PORT = 0x020F;
constexpr uint16_t BLOCK_INTERFACE = 0x0240;
constexpr uint16_t BLOCK_COUNTERS = 0x0251;
constexpr int BLOCK_HEADER = 6;
constexpr int MAX_PEERS = 32;
// So that the answer fits one packet: fragments are not put together here.
constexpr uint32_t RECORD_MAX = PN_RPC_MAX - RPC_HEADER - ARGUMENTS - READ_BLOCK;

// Takes fields off a record. Past the end everything is 0 and ok is false.
struct Cursor
{
    const uint8_t* data;
    int len;
    int at = 0;
    bool ok = true;
};

static bool open_block(const uint8_t* record, int len, uint16_t type, Cursor& out);
static const uint8_t* take(Cursor& cursor, int count);
static uint8_t take8(Cursor& cursor);
static uint16_t take16(Cursor& cursor);
static uint32_t take32(Cursor& cursor);
static std::string take_text(Cursor& cursor, int count);
static void align4(Cursor& cursor);
static void put16(uint8_t* at, uint16_t value);
static void put32(uint8_t* at, uint32_t value);
static uint16_t get16(const uint8_t* at);
static uint32_t get32(const uint8_t* at);
static uint32_t ordered32(const uint8_t* at, bool little);

int pn_rpc_build_read(uint8_t* packet, const PnReadRequest& request)
{
    int len = RPC_HEADER + ARGUMENTS + READ_BLOCK;
    memset(packet, 0, (size_t)len);
    packet[0] = RPC_VERSION;
    packet[1] = RPC_REQUEST;
    packet[2] = RPC_IDEMPOTENT;
    uint8_t* object = packet + OBJECT_AT;
    memcpy(object, OBJECT, sizeof(OBJECT));
    put16(object + 10, request.instance);
    put16(object + 12, request.device_id);
    put16(object + 14, request.vendor_id);
    memcpy(packet + INTERFACE_AT, DEVICE_INTERFACE, sizeof(DEVICE_INTERFACE));
    memcpy(packet + ACTIVITY_AT, request.activity.data(), request.activity.size());
    put32(packet + 60, 1); // the interface's version
    put32(packet + 64, request.sequence);
    put16(packet + 68, OPERATION_READ_IMPLICIT);
    put16(packet + 70, 0xFFFF); // no hints
    put16(packet + 72, 0xFFFF);
    put16(packet + 74, ARGUMENTS + READ_BLOCK);

    uint8_t* arguments = packet + RPC_HEADER;
    put32(arguments, READ_BLOCK + RECORD_MAX); // the longest answer we take
    put32(arguments + 4, READ_BLOCK);
    put32(arguments + 8, READ_BLOCK + RECORD_MAX);
    put32(arguments + 16, READ_BLOCK);

    uint8_t* block = arguments + ARGUMENTS;
    put16(block, BLOCK_READ_REQUEST);
    put16(block + 2, READ_BLOCK - 4);
    block[4] = 1; // version 1.0
    put16(block + 6, (uint16_t)request.sequence);
    // 8: no application relation, which is what makes it implicit. 24: the API, 0.
    put16(block + 28, request.slot);
    put16(block + 30, request.subslot);
    put16(block + 34, request.index);
    put32(block + 36, RECORD_MAX);
    return len;
}

int pn_rpc_parse(const uint8_t* packet, int len, const PnReadRequest& request, PnReadAnswer& out,
                 std::string& error)
{
    out = PnReadAnswer();
    if (len < RPC_HEADER || packet[0] != RPC_VERSION)
    {
        return 0;
    }
    bool little = (packet[4] & RPC_LITTLE_ENDIAN) != 0;
    PnUuid activity;
    memcpy(activity.data(), packet + ACTIVITY_AT, activity.size());
    if (little) // its first three fields are numbers, and turned round with the others
    {
        std::reverse(activity.begin(), activity.begin() + 4);
        std::reverse(activity.begin() + 4, activity.begin() + 6);
        std::reverse(activity.begin() + 6, activity.begin() + 8);
    }
    if (activity != request.activity || ordered32(packet + 64, little) != request.sequence)
    {
        return 0;
    }
    uint8_t type = packet[1] & 0x1F;
    if (type == RPC_FAULT || type == RPC_REJECT)
    {
        char text[80];
        uint32_t code = len >= RPC_HEADER + 4 ? ordered32(packet + RPC_HEADER, little) : 0;
        snprintf(text, sizeof(text), "the device refused the question (RPC error %08X)", code);
        error = text;
        return -1;
    }
    if (type != RPC_RESPONSE)
    {
        return 0; // "still working on it", and the like
    }
    bool pieces = (packet[2] & RPC_FRAGMENT) != 0 &&
                  ((packet[2] & RPC_LAST_FRAGMENT) == 0 || packet[76] != 0 || packet[77] != 0);
    if (pieces)
    {
        error = "the answer comes in several packets, which this program can't put together";
        return -1;
    }
    const uint8_t* arguments = packet + RPC_HEADER;
    if (len < RPC_HEADER + ARGUMENTS)
    {
        error = "the answer is cut short";
        return -1;
    }
    out.status = ordered32(arguments, little);
    if (out.status != 0)
    {
        return 1;
    }
    const uint8_t* block = arguments + ARGUMENTS;
    int left = len - RPC_HEADER - ARGUMENTS;
    if (left < READ_BLOCK || get16(block) != BLOCK_READ_RESPONSE)
    {
        error = "the answer is cut short";
        return -1;
    }
    uint32_t record_len = get32(block + 36);
    if (get16(block + 34) != request.index || get16(block + 30) != request.subslot ||
        get16(block + 28) != request.slot)
    {
        error = "the answer is to another question";
        return -1;
    }
    if (record_len > (uint32_t)(left - READ_BLOCK))
    {
        error = "the answer is cut short";
        return -1;
    }
    out.record = block + READ_BLOCK;
    out.record_len = (int)record_len;
    return 1;
}

// ---------------------------------------------------------------------------
//  Records.
// ---------------------------------------------------------------------------

bool pn_record_identity(const uint8_t* record, int len, PnDetails& details)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_IM0, cursor))
    {
        return false;
    }
    uint16_t vendor = take16(cursor);
    std::string order = take_text(cursor, 20);
    std::string serial = take_text(cursor, 16);
    uint16_t hardware = take16(cursor);
    char prefix = (char)take8(cursor);
    int major = take8(cursor);
    int minor = take8(cursor);
    int patch = take8(cursor);
    if (!cursor.ok)
    {
        return false;
    }
    details.has_identity = true;
    details.vendor_id = vendor;
    details.order_id = order;
    details.serial = serial;
    details.hardware = hardware;
    bool letter = prefix >= 'A' && prefix <= 'Z';
    details.software = (letter ? std::string(1, prefix) : std::string()) + std::to_string(major) +
                       "." + std::to_string(minor) + "." + std::to_string(patch);
    return true;
}

bool pn_record_function(const uint8_t* record, int len, PnDetails& details)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_IM1, cursor))
    {
        return false;
    }
    std::string function = take_text(cursor, 32);
    std::string location = take_text(cursor, 22);
    if (!cursor.ok)
    {
        return false;
    }
    details.function = function;
    details.location = location;
    return true;
}

bool pn_record_description(const uint8_t* record, int len, PnDetails& details)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_IM3, cursor))
    {
        return false;
    }
    std::string text = take_text(cursor, 54);
    if (!cursor.ok)
    {
        return false;
    }
    details.description = text;
    return true;
}

bool pn_record_interface(const uint8_t* record, int len, PnDetails& details)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_INTERFACE, cursor))
    {
        return false;
    }
    take_text(cursor, take8(cursor)); // its own name, which DCP gave already
    align4(cursor);
    const uint8_t* mac = take(cursor, 6);
    if (mac == nullptr)
    {
        return false;
    }
    std::copy(mac, mac + 6, details.interface_mac.begin());
    details.has_interface = true;
    return true;
}

bool pn_record_port(const uint8_t* record, int len, PnPort& port)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_PORT, cursor))
    {
        return false;
    }
    align4(cursor);
    take32(cursor); // slot and subslot
    std::string name = take_text(cursor, take8(cursor));
    int peer_count = take8(cursor);
    align4(cursor);
    std::vector<PnPeer> peers;
    for (int i = 0; i < peer_count && i < MAX_PEERS && cursor.ok; i++)
    {
        PnPeer peer;
        peer.port = take_text(cursor, take8(cursor));
        peer.station = take_text(cursor, take8(cursor));
        align4(cursor);
        take32(cursor); // the cable's delay
        const uint8_t* mac = take(cursor, 6);
        align4(cursor);
        if (mac != nullptr)
        {
            std::copy(mac, mac + 6, peer.mac.begin());
            peers.push_back(peer);
        }
    }
    uint16_t mau = take16(cursor);
    align4(cursor);
    take32(cursor); // domain boundary
    take32(cursor); // multicast boundary
    take8(cursor);  // what the port does with frames
    uint8_t link = take8(cursor);
    align4(cursor);
    uint32_t media = take32(cursor);
    if (!cursor.ok || peer_count > MAX_PEERS)
    {
        return false;
    }
    port.name = name;
    port.peers = peers;
    port.mau = mau;
    port.link = link;
    port.media = media;
    return true;
}

bool pn_record_counters(const uint8_t* record, int len, PnPort& port)
{
    Cursor cursor;
    if (!open_block(record, len, BLOCK_COUNTERS, cursor))
    {
        return false;
    }
    take16(cursor); // padding, or in version 1.1 which counters count
    uint32_t values[6];
    for (uint32_t& value : values)
    {
        value = take32(cursor);
    }
    if (!cursor.ok)
    {
        return false;
    }
    port.has_counters = true;
    port.in_octets = values[0];
    port.out_octets = values[1];
    port.in_discards = values[2];
    port.out_discards = values[3];
    port.in_errors = values[4];
    port.out_errors = values[5];
    return true;
}

// ---------------------------------------------------------------------------
//  Texts.
// ---------------------------------------------------------------------------

const char* pn_link_text(uint8_t link)
{
    switch (link)
    {
        case 1:
            return "up";
        case 2:
            return "down";
        case 3:
            return "testing";
        case 5:
            return "waiting";
        case 6:
            return "not there";
        case 7:
            return "down, something below it";
        default:
            return "unknown";
    }
}

std::string pn_mau_text(uint16_t mau)
{
    const struct
    {
        uint16_t mau;
        const char* text;
    } KINDS[] = {
        { 0x0A, "10 Mbit half duplex" },        { 0x0B, "10 Mbit full duplex" },
        { 0x0F, "100 Mbit half duplex" },       { 0x10, "100 Mbit full duplex" },
        { 0x11, "100 Mbit fibre half duplex" }, { 0x12, "100 Mbit fibre full duplex" },
        { 0x17, "1 Gbit fibre half duplex" },   { 0x18, "1 Gbit fibre full duplex" },
        { 0x19, "1 Gbit fibre half duplex" },   { 0x1A, "1 Gbit fibre full duplex" },
        { 0x1D, "1 Gbit half duplex" },         { 0x1E, "1 Gbit full duplex" },
    };
    for (const auto& kind : KINDS)
    {
        if (kind.mau == mau)
        {
            return kind.text;
        }
    }
    return mau == 0 ? "" : "type " + std::to_string(mau);
}

// Code 1 of an access error [IEC 61158-6-10, as Siemens and others list it for RDREC].
std::string pn_status_text(uint32_t status)
{
    int decode = (int)(status >> 16 & 0xFF);
    int code = (int)(status >> 8 & 0xFF);
    const char* text = "the device refused";
    if (decode == 0x80 && code == 0xB0)
    {
        text = "the device has no such record";
    }
    else if (decode == 0x80 && code == 0xB2)
    {
        text = "the device has no such slot or port";
    }
    else if (decode == 0x80 && code == 0xB5)
    {
        text = "the device can't do that now";
    }
    else if (decode == 0x80 && code == 0xB6)
    {
        text = "the device doesn't allow it";
    }
    char full[80];
    snprintf(full, sizeof(full), "%s (%08X)", text, status);
    return full;
}

// ---------------------------------------------------------------------------
//  Bytes.
// ---------------------------------------------------------------------------

// Block type, length from the version on, version. The cursor counts from the block's start, as
// its padding does, and ends where the block does.
static bool open_block(const uint8_t* record, int len, uint16_t type, Cursor& out)
{
    if (len < BLOCK_HEADER || get16(record) != type || get16(record + 2) + 4 > len ||
        record[4] != 1)
    {
        return false;
    }
    out.data = record;
    out.len = get16(record + 2) + 4;
    out.at = BLOCK_HEADER;
    return true;
}

static const uint8_t* take(Cursor& cursor, int count)
{
    if (!cursor.ok || count > cursor.len - cursor.at)
    {
        cursor.ok = false;
        return nullptr;
    }
    const uint8_t* at = cursor.data + cursor.at;
    cursor.at += count;
    return at;
}

static uint8_t take8(Cursor& cursor)
{
    const uint8_t* at = take(cursor, 1);
    return at != nullptr ? at[0] : (uint8_t)0;
}

static uint16_t take16(Cursor& cursor)
{
    const uint8_t* at = take(cursor, 2);
    return at != nullptr ? get16(at) : (uint16_t)0;
}

static uint32_t take32(Cursor& cursor)
{
    const uint8_t* at = take(cursor, 4);
    return at != nullptr ? get32(at) : 0;
}

// Without what fills it up, and without anything that can't be shown.
static std::string take_text(Cursor& cursor, int count)
{
    const uint8_t* at = take(cursor, count);
    std::string text;
    for (int i = 0; at != nullptr && i < count && at[i] != 0; i++)
    {
        text += at[i] >= 0x20 && at[i] < 0x7F ? (char)at[i] : '?';
    }
    while (!text.empty() && text.back() == ' ')
    {
        text.pop_back();
    }
    return text;
}

static void align4(Cursor& cursor)
{
    take(cursor, (4 - cursor.at % 4) % 4);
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

static uint32_t ordered32(const uint8_t* at, bool little)
{
    return little ? (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 |
                        (uint32_t)at[3] << 24
                  : get32(at);
}
