#include "messages.hpp"

#include <algorithm>

static const uint8_t* take(MessageReader& reader, size_t count);

void message_begin(MessageBytes& out, MessageKind kind)
{
    out.clear();
    message_put_u32(out, 0);
    message_put_u8(out, (uint8_t)kind);
}

void message_end(MessageBytes& out)
{
    uint32_t size = (uint32_t)out.size();
    memcpy(out.data(), &size, sizeof(size));
}

void message_put_u8(MessageBytes& out, uint8_t value)
{
    out.push_back(value);
}

void message_put_u32(MessageBytes& out, uint32_t value)
{
    size_t at = out.size();
    out.resize(at + sizeof(value));
    memcpy(out.data() + at, &value, sizeof(value));
}

void message_put_u64(MessageBytes& out, uint64_t value)
{
    size_t at = out.size();
    out.resize(at + sizeof(value));
    memcpy(out.data() + at, &value, sizeof(value));
}

void message_put_text(MessageBytes& out, const char* text, size_t size)
{
    size = std::min(size, (size_t)MESSAGE_MOST_TEXT);
    message_put_u32(out, (uint32_t)size);
    out.insert(out.end(), text, text + size);
}

void message_put_text(MessageBytes& out, const std::string& text)
{
    message_put_text(out, text.data(), text.size());
}

uint8_t message_take_u8(MessageReader& reader)
{
    const uint8_t* data = take(reader, 1);
    return data != nullptr ? data[0] : (uint8_t)0;
}

uint32_t message_take_u32(MessageReader& reader)
{
    uint32_t value = 0;
    const uint8_t* data = take(reader, sizeof(value));
    if (data != nullptr)
    {
        memcpy(&value, data, sizeof(value));
    }
    return value;
}

uint64_t message_take_u64(MessageReader& reader)
{
    uint64_t value = 0;
    const uint8_t* data = take(reader, sizeof(value));
    if (data != nullptr)
    {
        memcpy(&value, data, sizeof(value));
    }
    return value;
}

std::string message_take_text(MessageReader& reader)
{
    uint32_t size = message_take_u32(reader);
    if (size > MESSAGE_MOST_TEXT)
    {
        reader.ok = false;
    }
    const uint8_t* data = take(reader, size);
    return data != nullptr ? std::string((const char*)data, size) : std::string();
}

size_t message_take_count(MessageReader& reader, size_t least_bytes)
{
    size_t count = message_take_u32(reader);
    if (!reader.ok || count > (reader.size - reader.at) / least_bytes)
    {
        reader.ok = false;
        return 0;
    }
    return count;
}

static const uint8_t* take(MessageReader& reader, size_t count)
{
    if (!reader.ok || count > reader.size - reader.at)
    {
        reader.ok = false;
        return nullptr;
    }
    const uint8_t* data = reader.data + reader.at;
    reader.at += count;
    return data;
}
