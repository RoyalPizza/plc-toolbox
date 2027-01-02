#include "packet.hpp"

#include "abcip.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "report.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>

constexpr int HEADER_SIZE = 24;
constexpr unsigned COMMAND_NOP = 0x0000;
constexpr unsigned COMMAND_REGISTER = 0x0065;
constexpr unsigned COMMAND_UNREGISTER = 0x0066;
constexpr unsigned COMMAND_UNCONNECTED = 0x006F;
constexpr unsigned COMMAND_CONNECTED = 0x0070;
constexpr unsigned SERVICE_MULTIPLE = 0x0A;
constexpr unsigned SERVICE_WRITE = 0x4D;
constexpr int UNCONNECTED_CIP_AT = 16; // interface 4, timeout 2, count 2, null item 4, item 4
constexpr int CONNECTED_CIP_AT = 22;   // ... address item 8, item 4, sequence 2
constexpr int64_t MOST_LOG_BYTES = 300000000;
constexpr int FLUSH_MS = 500;
constexpr const char* WRITABLE_PREFIX = "LT_W_";

// One connection: abcip sends the header and the body of a message as two buffers.
struct PacketStream
{
    int body_of = -1; // the command of a header whose body comes next
    int owed = 0;     // bytes of an answer still to come
};

static FILE* file = nullptr;
static int64_t start_ms = 0;
static int64_t flushed_ms = 0;
static int64_t written = 0;
static std::map<int, PacketStream> streams;
static std::string allowed_path; // as it goes over the wire
static PacketLevel allowed = PacketLevel::IDENTITY;

static unsigned get_u16(const unsigned char* data);
static bool is_read(const unsigned char* cip, int len);
static const char* refuse_connected(const unsigned char* cip, int len);
static void guard(PacketStream& stream, const unsigned char* data, int len);
static void stop_program(const char* why, const unsigned char* data, int len);
static void trace(int sock, int sending, const unsigned char* data, int len);
static void log_bytes(const unsigned char* data, int len);

bool packet_start(const char* path)
{
    file = fopen(path, "wb");
    if (file == nullptr)
    {
        return false;
    }
    setvbuf(file, nullptr, _IOFBF, 1 << 16);
    fprintf(file, "%s\n\nEvery byte sent (>) and received (<). Times in seconds.\n\n",
            PRIVATE_NOTE);
    start_ms = plc_monotonic_ms();
    net_set_trace(trace);
    return true;
}

void packet_stop()
{
    net_set_trace(nullptr);
    if (file != nullptr)
    {
        fclose(file);
        file = nullptr;
    }
}

bool packet_may_be_written(const char* tag)
{
    size_t prefix = strlen(WRITABLE_PREFIX);
    if (_strnicmp(tag, WRITABLE_PREFIX, prefix) != 0 || tag[prefix] == 0)
    {
        return false;
    }
    for (const char* c = tag; *c != 0; c++)
    {
        if (!isalnum((unsigned char)*c) && *c != '_')
        {
            return false;
        }
    }
    return true;
}

bool packet_allow_write(const char* tag)
{
    unsigned char path[2 * MAX_NAME + 8];
    int len = packet_may_be_written(tag) ? abcip_build_tag_path(tag, path, (int)sizeof(path)) : -1;
    if (len <= 0)
    {
        return false;
    }
    allowed_path.assign((const char*)path, (size_t)len);
    return true;
}

void packet_allow(PacketLevel level)
{
    allowed = level;
}

void packet_forbid_writes()
{
    allowed_path.clear();
}

static unsigned get_u16(const unsigned char* data)
{
    return data[0] | (unsigned)data[1] << 8;
}

// 0x4C is a tag's value, and on class 0x6C a definition.
static bool is_read(const unsigned char* cip, int len)
{
    int object = len >= 4 && cip[2] == 0x20 ? cip[3] : -1;
    bool lists = allowed != PacketLevel::IDENTITY;
    switch (cip[0])
    {
        case 0x01: // Get_Attributes_All
            return object == 0x01 || lists;
        case 0x03: // Get_Attribute_List
        case 0x55: // Get_Instance_Attribute_List
            return lists;
        case 0x4C: // Read Tag, Read Template
            return allowed == PacketLevel::VALUES || (lists && object == 0x6C);
        case 0x52: // Read Tag Fragmented
            return allowed == PacketLevel::VALUES;
    }
    return false;
}

// One message on the connection: a read, several reads, or the write that is allowed now.
static const char* refuse_connected(const unsigned char* cip, int len)
{
    if (len < 2)
    {
        return "a message too short to check";
    }
    if (is_read(cip, len))
    {
        return nullptr;
    }
    if (cip[0] == SERVICE_WRITE)
    {
        size_t path = 2 * (size_t)cip[1];
        bool right = !allowed_path.empty() && path == allowed_path.size() &&
                     len >= 2 + (int)path && memcmp(cip + 2, allowed_path.data(), path) == 0;
        return right ? nullptr : "a write";
    }
    if (cip[0] != SERVICE_MULTIPLE)
    {
        return "a service that is not a read";
    }

    int list = 2 + 2 * cip[1];
    if (list + 2 > len)
    {
        return "several messages in one, too short to check";
    }
    int count = (int)get_u16(cip + list);
    if (count < 1 || list + 2 + 2 * count > len)
    {
        return "several messages in one, with a list that makes no sense";
    }
    for (int i = 0; i < count; i++)
    {
        int at = list + (int)get_u16(cip + list + 2 + 2 * i);
        if (at >= len || !is_read(cip + at, len - at)) // no write in here, allowed or not
        {
            return "several messages in one, and not all of them reads";
        }
    }
    return nullptr;
}

const char* packet_refuse(unsigned command, const unsigned char* body, int len)
{
    if (command == COMMAND_REGISTER)
    {
        return nullptr;
    }
    if (command == COMMAND_UNCONNECTED)
    {
        // Forward Open, its large form, and Forward Close, to the Connection Manager only. 0x4E is
        // something else on a tag.
        constexpr unsigned char MANAGER[] = { 0x02, 0x20, 0x06, 0x24, 0x01 };
        const unsigned char* cip = body + UNCONNECTED_CIP_AT;
        bool whole = len >= UNCONNECTED_CIP_AT + 1 + (int)sizeof(MANAGER);
        bool opens = whole && (cip[0] == 0x54 || cip[0] == 0x5B || cip[0] == 0x4E) &&
                     memcmp(cip + 1, MANAGER, sizeof(MANAGER)) == 0;
        return opens ? nullptr : "an unconnected message that does not open or close a connection";
    }
    if (command == COMMAND_CONNECTED)
    {
        return refuse_connected(body + CONNECTED_CIP_AT, len - CONNECTED_CIP_AT);
    }
    return "a command that is not known here";
}

static void guard(PacketStream& stream, const unsigned char* data, int len)
{
    const char* why = nullptr;
    if (stream.body_of >= 0)
    {
        why = packet_refuse((unsigned)stream.body_of, data, len);
        stream.body_of = -1;
    }
    else if (len < HEADER_SIZE)
    {
        why = "something without a header";
    }
    else
    {
        unsigned command = get_u16(data);
        bool has_body = get_u16(data + 2) > 0;
        if (command != COMMAND_NOP && command != COMMAND_REGISTER &&
            command != COMMAND_UNREGISTER && command != COMMAND_UNCONNECTED &&
            command != COMMAND_CONNECTED)
        {
            why = "a command that is not known here";
        }
        else if (has_body && len == HEADER_SIZE)
        {
            stream.body_of = (int)command;
        }
        else if (has_body)
        {
            why = packet_refuse(command, data + HEADER_SIZE, len - HEADER_SIZE);
        }
    }
    if (why != nullptr)
    {
        stop_program(why, data, len);
    }
}

// Nothing of it has left the computer, and nothing does.
static void stop_program(const char* why, const unsigned char* data, int len)
{
    if (file != nullptr)
    {
        fprintf(file, "\nSTOPPED, and not sent: %s\n", why);
        log_bytes(data, len);
        fflush(file);
    }
    report_row(Result::FAIL, "read-only guard", "stopped before sending %s", why);
    report_save();
    TerminateProcess(GetCurrentProcess(), GUARD_EXIT_CODE);
}

static void trace(int sock, int sending, const unsigned char* data, int len)
{
    PacketStream& stream = streams[sock];
    if (sending)
    {
        bool starts = stream.body_of < 0;
        if (starts && len >= HEADER_SIZE && get_u16(data) == COMMAND_REGISTER)
        {
            stream = PacketStream(); // a new connection on an old number
        }
        guard(stream, data, len);
    }
    if (file == nullptr || written > MOST_LOG_BYTES)
    {
        return;
    }
    int64_t now_ms = plc_monotonic_ms();
    written += fprintf(file, "%10.3f %s socket %d, %d bytes\n", (now_ms - start_ms) / 1000.0,
                       sending ? ">" : "<", sock, len);
    log_bytes(data, len);
    if (written > MOST_LOG_BYTES)
    {
        fprintf(file, "\nThe log is full. The guard goes on.\n");
    }
    if (now_ms - flushed_ms > FLUSH_MS)
    {
        fflush(file);
        flushed_ms = now_ms;
    }
}

static void log_bytes(const unsigned char* data, int len)
{
    constexpr int A_LINE = 16;
    constexpr char DIGITS[] = "0123456789ABCDEF";
    for (int from = 0; from < len; from += A_LINE)
    {
        char line[96];
        int n = snprintf(line, sizeof(line), "           %04X  ", from);
        for (int i = from; i < from + A_LINE; i++)
        {
            line[n++] = i < len ? DIGITS[data[i] >> 4] : ' ';
            line[n++] = i < len ? DIGITS[data[i] & 15] : ' ';
            line[n++] = ' ';
        }
        line[n++] = ' ';
        for (int i = from; i < from + A_LINE && i < len; i++)
        {
            line[n++] = data[i] >= 0x20 && data[i] < 0x7F ? (char)data[i] : '.';
        }
        line[n++] = '\n';
        written += (int64_t)fwrite(line, 1, (size_t)n, file);
    }
}
