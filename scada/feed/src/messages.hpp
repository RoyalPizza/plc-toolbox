#pragma once

// The messages between the service and a screen, docs/scada-service-design.md S4. Little-endian.
// Each begins with its size in bytes, these four included, and its kind.
//
//     HELLO    "PTBX", u32 version
//     REFUSED  text
//     LIST     u64 run, u32 list
//              u32 count: text                                  PLCs
//              u32 count: u32 plc, u8 type, text                tags
//              u32 count: u32 color, text                       severities
//              u32 count: u32 plc, u32 severity, text x 3       alarms: tag, title, description
//     UPDATE   u64 run, u32 list, i64 time
//              u32 count: u8 state, u8 mode, text               PLCs
//              u32 count: u8 status, then 8 bytes or text       values, in the order of the list
//              u32 count: u32 alarm, i64 began                  active alarms
//
// A text is u32 size and that many bytes of UTF-8. A REAL's 8 bytes are an IEEE double, the
// others' an integer.

#include <stdint.h>
#include <string.h>

#include <string>
#include <vector>

constexpr uint32_t MESSAGE_VERSION = 1;
constexpr size_t MESSAGE_HEADER = 5;
constexpr size_t MESSAGE_HELLO_SIZE = MESSAGE_HEADER + 8;
constexpr uint32_t MESSAGE_MOST = 256u << 20; // bytes; a larger one is no message of ours
constexpr uint32_t MESSAGE_MOST_TEXT = 1 << 16;

enum class MessageKind : uint8_t
{
    HELLO = 1,
    REFUSED = 2,
    LIST = 3,
    UPDATE = 4,
};

using MessageBytes = std::vector<uint8_t>;

// Starts a message. message_end writes its size.
void message_begin(MessageBytes& out, MessageKind kind);
void message_end(MessageBytes& out);

void message_put_u8(MessageBytes& out, uint8_t value);
void message_put_u32(MessageBytes& out, uint32_t value);
void message_put_u64(MessageBytes& out, uint64_t value);
void message_put_text(MessageBytes& out, const char* text,
                      size_t size); // cut at MESSAGE_MOST_TEXT
void message_put_text(MessageBytes& out, const std::string& text);

// Reads what came over the network. After a read past the end ok is false and every value is zero.
struct MessageReader
{
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t at = 0;
    bool ok = true;
};

uint8_t message_take_u8(MessageReader& reader);
uint32_t message_take_u32(MessageReader& reader);
uint64_t message_take_u64(MessageReader& reader);
std::string message_take_text(MessageReader& reader);

// A count of things that take at least this many bytes each: a count that can't be true is refused
// before anybody makes room for it.
size_t message_take_count(MessageReader& reader, size_t least_bytes);
