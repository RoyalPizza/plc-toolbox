#include "cip.hpp"

#include <cstdio>

// Logical segments, 8-bit and 16-bit forms (the 16-bit form has a pad byte).
constexpr uint8_t SEGMENT_CLASS_8 = 0x20;
constexpr uint8_t SEGMENT_CLASS_16 = 0x21;
constexpr uint8_t SEGMENT_INSTANCE_8 = 0x24;
constexpr uint8_t SEGMENT_INSTANCE_16 = 0x25;
constexpr uint8_t SEGMENT_INSTANCE_32 = 0x26;
constexpr uint8_t SEGMENT_ATTRIBUTE_8 = 0x30;
constexpr uint8_t SEGMENT_ATTRIBUTE_16 = 0x31;
constexpr uint8_t PAD = 0x00;

constexpr int MAX_TIME_TICK = 15;
constexpr int MAX_TIMEOUT_TICKS = 255;
constexpr size_t REPLY_HEADER_SIZE = 4;

struct StatusName
{
    uint16_t code;
    const char* name;
};

// docs/cip/protocol-ethernet-ip.md 12.1.
constexpr StatusName GENERAL_STATUS_NAMES[] = {
    { 0x00, "Success" },
    { 0x01, "Connection failure" },
    { 0x02, "Resource unavailable" },
    { 0x03, "Invalid parameter value" },
    { 0x04, "Path segment error" },
    { 0x05, "Path destination unknown" },
    { 0x06, "Partial transfer" },
    { 0x07, "Connection lost" },
    { 0x08, "Service not supported" },
    { 0x09, "Invalid attribute value" },
    { 0x0A, "Attribute list error" },
    { 0x0B, "Already in requested mode" },
    { 0x0C, "Object state conflict" },
    { 0x0D, "Object already exists" },
    { 0x0E, "Attribute not settable" },
    { 0x0F, "Privilege violation" },
    { 0x10, "Device state conflict" },
    { 0x11, "Reply data too large" },
    { 0x13, "Not enough data" },
    { 0x14, "Attribute not supported" },
    { 0x15, "Too much data" },
    { 0x16, "Object does not exist" },
    { 0x1E, "Embedded service error" },
    { 0x1F, "Vendor specific error" },
    { 0x20, "Invalid parameter" },
    { 0x25, "Key failure in path" },
    { 0x26, "Path size invalid" },
    { 0x2C, "Attribute not gettable" },
    { 0xFF, "General error" },
};

// docs/cip/protocol-ethernet-ip.md 12.2.
constexpr StatusName EXTENDED_STATUS_NAMES[] = {
    { 0x0100, "Connection in use" },
    { 0x0103, "Transport class not supported" },
    { 0x0106, "Ownership conflict" },
    { 0x0107, "Target connection not found" },
    { 0x0108, "Invalid network connection parameter" },
    { 0x0109, "Invalid connection size" },
    { 0x0110, "Target device not configured" },
    { 0x0111, "RPI not supported" },
    { 0x0113, "Out of connections" },
    { 0x0114, "Vendor ID or product code mismatch" },
    { 0x0115, "Product type mismatch" },
    { 0x0116, "Revision mismatch" },
    { 0x0117, "Invalid connection point" },
    { 0x0118, "Invalid configuration format" },
    { 0x011A, "Connection request out of resources" },
    { 0x0203, "Connection timed out" },
    { 0x0204, "Unconnected request timed out" },
    { 0x0205, "Parameter error in unconnected send" },
    { 0x0206, "Message too large" },
    { 0x0207, "Unconnected acknowledge without reply" },
    { 0x0301, "No buffer memory" },
    { 0x0302, "Network bandwidth not available" },
    { 0x0311, "Invalid port in route path" },
    { 0x0312, "Invalid link address in route path" },
    { 0x0315, "Invalid segment in route path" },
    { 0x0318, "Link address to self invalid" },
    { 0x031C, "Miscellaneous" },
    { 0x0800, "Network link in path offline" },
};

static void put_path(std::vector<uint8_t>& path, uint16_t class_id, uint32_t instance,
                     bool has_attribute, uint16_t attribute);

void cip_build_get_attribute(uint16_t class_id, uint32_t instance, uint16_t attribute,
                             std::vector<uint8_t>& out)
{
    std::vector<uint8_t> path;
    put_path(path, class_id, instance, true, attribute);

    out.clear();
    cip_put_u8(out, CIP_GET_ATTRIBUTE_SINGLE);
    cip_put_u8(out, (uint8_t)(path.size() / 2));
    out.insert(out.end(), path.begin(), path.end());
}

void cip_build_get_and_clear(uint16_t class_id, uint32_t instance, uint16_t attribute,
                             std::vector<uint8_t>& out)
{
    cip_build_get_attribute(class_id, instance, attribute, out);
    out[0] = CIP_GET_AND_CLEAR;
}

void cip_build_zero_counter(uint16_t class_id, uint32_t instance, uint16_t attribute,
                            std::vector<uint8_t>& out)
{
    cip_build_get_attribute(class_id, instance, attribute, out);
    out[0] = CIP_SET_ATTRIBUTE_SINGLE;
    cip_put_u16(out, 0);
}

void cip_build_get_all(uint16_t class_id, uint32_t instance, std::vector<uint8_t>& out)
{
    std::vector<uint8_t> path;
    put_path(path, class_id, instance, false, 0);

    out.clear();
    cip_put_u8(out, CIP_GET_ATTRIBUTES_ALL);
    cip_put_u8(out, (uint8_t)(path.size() / 2));
    out.insert(out.end(), path.begin(), path.end());
}

void cip_build_unconnected_send(const std::vector<uint8_t>& embedded, uint8_t port,
                                uint8_t link_address, int timeout_ms, std::vector<uint8_t>& out)
{
    // The smallest tick that fits the timeout in 255 ticks: tick t is 2^t milliseconds.
    int tick = 0;
    while (tick < MAX_TIME_TICK && ((timeout_ms + (1 << tick) - 1) >> tick) > MAX_TIMEOUT_TICKS)
    {
        tick++;
    }
    int ticks = (timeout_ms + (1 << tick) - 1) >> tick;
    if (ticks < 1)
    {
        ticks = 1;
    }
    if (ticks > MAX_TIMEOUT_TICKS)
    {
        ticks = MAX_TIMEOUT_TICKS;
    }

    out.clear();
    cip_put_u8(out, CIP_UNCONNECTED_SEND);
    cip_put_u8(out, 2); // path words: Connection Manager, instance 1
    cip_put_u8(out, SEGMENT_CLASS_8);
    cip_put_u8(out, (uint8_t)CIP_CLASS_CONNECTION_MANAGER);
    cip_put_u8(out, SEGMENT_INSTANCE_8);
    cip_put_u8(out, 1);

    cip_put_u8(out, (uint8_t)tick);
    cip_put_u8(out, (uint8_t)ticks);
    cip_put_u16(out, (uint16_t)embedded.size());
    out.insert(out.end(), embedded.begin(), embedded.end());
    if (embedded.size() % 2 != 0)
    {
        cip_put_u8(out, PAD);
    }

    cip_put_u8(out, 1); // route path words
    cip_put_u8(out, 0); // reserved
    cip_put_u8(out, port);
    cip_put_u8(out, link_address);
}

bool cip_parse_reply(const uint8_t* data, size_t len, CipReply& out)
{
    out = CipReply();
    if (len < REPLY_HEADER_SIZE || (data[0] & CIP_REPLY_BIT) == 0)
    {
        return false;
    }

    out.service = (uint8_t)(data[0] & ~CIP_REPLY_BIT);
    out.general_status = data[2];
    size_t extended_words = data[3];
    size_t data_start = REPLY_HEADER_SIZE + extended_words * 2;
    if (data_start > len)
    {
        return false;
    }

    for (size_t i = 0; i < extended_words; i++)
    {
        size_t at = REPLY_HEADER_SIZE + i * 2;
        out.extended_status.push_back((uint16_t)(data[at] | (data[at + 1] << 8)));
    }
    out.data.assign(data + data_start, data + len);
    return true;
}

std::string cip_status_text(const CipReply& reply)
{
    char text[160];
    const char* name = cip_general_status_name(reply.general_status);
    snprintf(text, sizeof(text), "0x%02X %s", reply.general_status, name);
    std::string result = text;

    for (uint16_t extended : reply.extended_status)
    {
        snprintf(text, sizeof(text), ", extended 0x%04X %s", extended,
                 cip_extended_status_name(extended));
        result += text;
    }
    return result;
}

const char* cip_general_status_name(uint8_t status)
{
    for (const StatusName& entry : GENERAL_STATUS_NAMES)
    {
        if (entry.code == status)
        {
            return entry.name;
        }
    }
    return "";
}

const char* cip_extended_status_name(uint16_t status)
{
    for (const StatusName& entry : EXTENDED_STATUS_NAMES)
    {
        if (entry.code == status)
        {
            return entry.name;
        }
    }
    return "";
}

CipReader cip_reader(const std::vector<uint8_t>& data)
{
    CipReader reader;
    reader.data = data.data();
    reader.len = data.size();
    return reader;
}

uint8_t cip_read_u8(CipReader& reader)
{
    if (reader.position + 1 > reader.len)
    {
        reader.ok = false;
        return 0;
    }
    uint8_t value = reader.data[reader.position];
    reader.position += 1;
    return value;
}

uint16_t cip_read_u16(CipReader& reader)
{
    uint16_t low = cip_read_u8(reader);
    uint16_t high = cip_read_u8(reader);
    return (uint16_t)(low | (high << 8));
}

uint32_t cip_read_u32(CipReader& reader)
{
    uint32_t low = cip_read_u16(reader);
    uint32_t high = cip_read_u16(reader);
    return low | (high << 16);
}

uint64_t cip_read_u64(CipReader& reader)
{
    uint64_t low = cip_read_u32(reader);
    uint64_t high = cip_read_u32(reader);
    return low | (high << 32);
}

void cip_read_bytes(CipReader& reader, uint8_t* out, size_t count)
{
    for (size_t i = 0; i < count; i++)
    {
        out[i] = cip_read_u8(reader);
    }
}

std::string cip_read_short_string(CipReader& reader)
{
    size_t len = cip_read_u8(reader);
    std::string text;
    for (size_t i = 0; i < len && reader.ok; i++)
    {
        text.push_back((char)cip_read_u8(reader));
    }
    return text;
}

std::string cip_read_string(CipReader& reader)
{
    size_t len = cip_read_u16(reader);
    std::string text;
    for (size_t i = 0; i < len && reader.ok; i++)
    {
        text.push_back((char)cip_read_u8(reader));
    }
    return text;
}

void cip_put_u8(std::vector<uint8_t>& out, uint8_t value)
{
    out.push_back(value);
}

void cip_put_u16(std::vector<uint8_t>& out, uint16_t value)
{
    out.push_back((uint8_t)(value & 0xFF));
    out.push_back((uint8_t)(value >> 8));
}

void cip_put_u32(std::vector<uint8_t>& out, uint32_t value)
{
    cip_put_u16(out, (uint16_t)(value & 0xFFFF));
    cip_put_u16(out, (uint16_t)(value >> 16));
}

// Padded EPATH: class, instance, optionally attribute, each in the smallest form that fits.
static void put_path(std::vector<uint8_t>& path, uint16_t class_id, uint32_t instance,
                     bool has_attribute, uint16_t attribute)
{
    if (class_id <= 0xFF)
    {
        cip_put_u8(path, SEGMENT_CLASS_8);
        cip_put_u8(path, (uint8_t)class_id);
    }
    else
    {
        cip_put_u8(path, SEGMENT_CLASS_16);
        cip_put_u8(path, PAD);
        cip_put_u16(path, class_id);
    }

    if (instance <= 0xFF)
    {
        cip_put_u8(path, SEGMENT_INSTANCE_8);
        cip_put_u8(path, (uint8_t)instance);
    }
    else if (instance <= 0xFFFF)
    {
        cip_put_u8(path, SEGMENT_INSTANCE_16);
        cip_put_u8(path, PAD);
        cip_put_u16(path, (uint16_t)instance);
    }
    else
    {
        cip_put_u8(path, SEGMENT_INSTANCE_32);
        cip_put_u8(path, PAD);
        cip_put_u32(path, instance);
    }

    if (!has_attribute)
    {
        return;
    }
    if (attribute <= 0xFF)
    {
        cip_put_u8(path, SEGMENT_ATTRIBUTE_8);
        cip_put_u8(path, (uint8_t)attribute);
    }
    else
    {
        cip_put_u8(path, SEGMENT_ATTRIBUTE_16);
        cip_put_u8(path, PAD);
        cip_put_u16(path, attribute);
    }
}
