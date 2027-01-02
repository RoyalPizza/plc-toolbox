#include "reader.hpp"

#include "abcip.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <set>

constexpr int OK = 0x00;
constexpr int PARTIAL = 0x06;
constexpr uint16_t STRUCTURE = 0x8000;
constexpr uint16_t SYSTEM = 0x1000;
constexpr uint16_t TEMPLATE_MASK = 0x0FFF;
constexpr uint16_t STRUCTURE_ANSWER = 0x02A0;
constexpr int BLOB_OVERHEAD = 23; // the size in attribute 4 counts this many bytes more [PM 47]

static void put(std::vector<uint8_t>& out, uint32_t value, int size);
static uint64_t get(const uint8_t* data, int size);
static void put_instance(std::vector<uint8_t>& path, uint8_t object_class, uint32_t instance);
static bool list_scope(Reader& reader, const std::string& program, std::string& error);
static bool read_definition(Reader& reader, uint16_t id, ReaderDefinition& definition);
static bool decode(uint16_t type, const std::vector<uint8_t>& data, size_t at, BulkValue& value);
static std::string status_text(int status, unsigned ext);

static void put(std::vector<uint8_t>& out, uint32_t value, int size)
{
    for (int i = 0; i < size; i++)
    {
        out.push_back((uint8_t)(value >> (8 * i)));
    }
}

static uint64_t get(const uint8_t* data, int size)
{
    uint64_t value = 0;
    for (int i = 0; i < size; i++)
    {
        value |= (uint64_t)data[i] << (8 * i);
    }
    return value;
}

static std::string status_text(int status, unsigned ext)
{
    if (status < 0)
    {
        return plc_last_error();
    }
    char text[200];
    abcip_status_text(status, ext, text, (int)sizeof(text));
    char all[260];
    snprintf(all, sizeof(all), "status 0x%02X, %s", status, text);
    return all;
}

// ---------------------------------------------------------------------------
//  The connection.
// ---------------------------------------------------------------------------

bool reader_connect(Reader& reader, const char* address, std::string& error)
{
    reader_close(reader);
    reader.plc = Plc{};
    reader.plc.protocol = PROTO_ABCIP;
    reader.plc.sock = -1;
    snprintf(reader.plc.name, sizeof(reader.plc.name), "PLC");
    snprintf(reader.plc.address, sizeof(reader.plc.address), "%s", address);
    if (abcip_connect(&reader.plc) < 0)
    {
        error = plc_last_error();
        return false;
    }
    reader.plc.connected = 1;
    reader.connected = true;
    return true;
}

void reader_close(Reader& reader)
{
    if (reader.connected)
    {
        abcip_disconnect(&reader.plc);
        reader.connected = false;
    }
}

int reader_ask(Reader& reader, const std::vector<uint8_t>& message, unsigned& ext,
               std::vector<uint8_t>& answer)
{
    const unsigned char* data = nullptr;
    int size = 0;
    answer.clear();
    ext = 0;
    int status = reader.connected ? abcip_request(&reader.plc, message.data(), (int)message.size(),
                                                  &ext, &data, &size)
                                  : -1;
    if (status < 0)
    {
        if (reader.connected)
        {
            abcip_drop(&reader.plc);
            reader.connected = false;
        }
        return -1;
    }
    answer.assign(data, data + size);
    return status;
}

static void put_instance(std::vector<uint8_t>& path, uint8_t object_class, uint32_t instance)
{
    put(path, 0x20, 1);
    put(path, object_class, 1);
    put(path, instance > 0xFFFF ? 0x26 : 0x25, 1);
    put(path, 0, 1);
    put(path, instance, instance > 0xFFFF ? 4 : 2);
}

// ---------------------------------------------------------------------------
//  What the processor says of itself.
// ---------------------------------------------------------------------------

std::vector<uint8_t> reader_identity_message()
{
    return { 0x01, 0x02, 0x20, 0x01, 0x24, 0x01 };
}

// Class 0xAC, attributes 1, 2, 3, 4 and 10 [PM 54].
std::vector<uint8_t> reader_markers_message()
{
    return { 0x03, 0x03, 0x20, 0xAC, 0x25, 0x00, 0x01, 0x00, 0x05, 0x00,
             0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x0A, 0x00 };
}

bool reader_take_identity(const std::vector<uint8_t>& answer, ReaderIdentity& identity)
{
    if (answer.size() < 15)
    {
        return false;
    }
    const uint8_t* data = answer.data();
    identity.vendor = (unsigned)get(data, 2);
    identity.product_type = (unsigned)get(data + 2, 2);
    identity.product = (unsigned)get(data + 4, 2);
    identity.major = data[6];
    identity.minor = data[7];
    identity.status = (unsigned)get(data + 8, 2);
    identity.serial = (unsigned)get(data + 10, 4);
    size_t length = std::min((size_t)data[14], answer.size() - 15);
    identity.name.assign((const char*)data + 15, length);
    return true;
}

bool reader_identity(Reader& reader, ReaderIdentity& identity, std::string& error)
{
    unsigned ext = 0;
    std::vector<uint8_t> answer;
    int status = reader_ask(reader, reader_identity_message(), ext, answer);
    if (status != OK)
    {
        error = status_text(status, ext);
        return false;
    }
    error = "its answer is too short";
    return reader_take_identity(answer, identity);
}

ReaderMarkers reader_markers(Reader& reader)
{
    unsigned ext = 0;
    std::vector<uint8_t> answer;
    ReaderMarkers markers;
    markers.status = reader_ask(reader, reader_markers_message(), ext, answer);
    markers.bytes.assign((const char*)answer.data(), answer.size());
    return markers;
}

// ---------------------------------------------------------------------------
//  The list of tags, and the definitions.
// ---------------------------------------------------------------------------

bool reader_list(Reader& reader, std::string& error)
{
    reader.tags.clear();
    reader.programs.clear();
    reader.definitions.clear();
    reader.left_out = 0;
    reader.sizes_refused = false;
    if (!list_scope(reader, "", error))
    {
        return false;
    }
    for (size_t i = 0; i < reader.programs.size(); i++)
    {
        std::string why;
        if (!list_scope(reader, reader.programs[i], why) && !reader.connected)
        {
            error = why;
            return false;
        }
    }

    std::vector<uint16_t> queue;
    for (const ReaderTag& tag : reader.tags)
    {
        if ((tag.type & STRUCTURE) != 0)
        {
            queue.push_back(tag.type & TEMPLATE_MASK);
        }
    }
    for (size_t i = 0; i < queue.size(); i++)
    {
        if (reader.definitions.count(queue[i]) > 0)
        {
            continue;
        }
        ReaderDefinition& definition = reader.definitions[queue[i]];
        if (!read_definition(reader, queue[i], definition) && !reader.connected)
        {
            error = definition.error;
            return false;
        }
        for (const ReaderMember& member : definition.members)
        {
            if ((member.type & STRUCTURE) != 0)
            {
                queue.push_back(member.type & TEMPLATE_MASK);
            }
        }
    }
    return true;
}

static bool list_scope(Reader& reader, const std::string& program, std::string& error)
{
    uint32_t from = 0;
    for (;;)
    {
        bool sizes = !reader.sizes_refused;
        std::vector<uint8_t> path;
        if (!program.empty())
        {
            put(path, 0x91, 1);
            put(path, (uint32_t)program.size(), 1);
            path.insert(path.end(), program.begin(), program.end());
            path.resize((path.size() + 1) / 2 * 2);
        }
        put_instance(path, 0x6B, from);
        std::vector<uint8_t> message = { 0x55, (uint8_t)(path.size() / 2) };
        message.insert(message.end(), path.begin(), path.end());
        put(message, sizes ? 3 : 2, 2);
        put(message, 1, 2);
        put(message, 2, 2);
        if (sizes)
        {
            put(message, 8, 2);
        }

        unsigned ext = 0;
        std::vector<uint8_t> answer;
        int status = reader_ask(reader, message, ext, answer);
        if (status != OK && status != PARTIAL)
        {
            if (status > 0 && sizes && program.empty() && from == 0)
            {
                reader.sizes_refused = true;
                continue;
            }
            error = status_text(status, ext);
            return false;
        }

        size_t at = 0;
        size_t tail = sizes ? 14 : 2;
        uint32_t last = from;
        bool any = false;
        while (at + 6 <= answer.size())
        {
            ReaderTag tag;
            tag.instance = (uint32_t)get(&answer[at], 4);
            size_t length = (size_t)get(&answer[at + 4], 2);
            at += 6;
            if (at + length + tail > answer.size())
            {
                error = "the list of tags ends in the middle of one";
                return false;
            }
            std::string name((const char*)&answer[at], length);
            at += length;
            tag.type = (uint16_t)get(&answer[at], 2);
            for (int d = 0; d < 3 && sizes; d++)
            {
                tag.sizes[d] = (uint32_t)get(&answer[at + 2 + 4 * (size_t)d], 4);
            }
            at += tail;
            last = tag.instance;
            any = true;
            if (program.empty() && name.compare(0, 8, "Program:") == 0)
            {
                reader.programs.push_back(name);
            }
            else if ((tag.type & SYSTEM) != 0 || name.compare(0, 2, "__") == 0)
            {
                reader.left_out++;
            }
            else
            {
                tag.name = program.empty() ? name : program + "." + name;
                reader.tags.push_back(tag);
            }
        }
        if (status == OK)
        {
            return true;
        }
        if (!any || last < from)
        {
            error = "the list of tags does not go on";
            return false;
        }
        from = last + 1;
    }
}

static bool read_definition(Reader& reader, uint16_t id, ReaderDefinition& definition)
{
    std::vector<uint8_t> path;
    put_instance(path, 0x6C, id);
    std::vector<uint8_t> message = { 0x03, (uint8_t)(path.size() / 2) };
    message.insert(message.end(), path.begin(), path.end());
    for (uint32_t number : { 4, 4, 5, 2, 1 }) // how many, then which
    {
        put(message, number, 2);
    }
    unsigned ext = 0;
    std::vector<uint8_t> answer;
    int status = reader_ask(reader, message, ext, answer);
    // Number, status and value of each: 4, 4, 2 and 2 bytes.
    if (status != OK || answer.size() < 2 + 8 + 8 + 6 + 6)
    {
        definition.error = "no sizes: " + status_text(status, ext);
        return false;
    }
    uint32_t words = (uint32_t)get(&answer[6], 4);
    definition.size = (uint32_t)get(&answer[14], 4);
    size_t member_count = (size_t)get(&answer[22], 2);
    definition.handle = (uint16_t)get(&answer[28], 2);
    if (words * 4 <= BLOB_OVERHEAD || words > 0x10000)
    {
        definition.error = "a size that makes no sense";
        return false;
    }

    std::vector<uint8_t> blob;
    size_t total = (size_t)words * 4 - BLOB_OVERHEAD;
    while (blob.size() < total)
    {
        message = { 0x4C, (uint8_t)(path.size() / 2) };
        message.insert(message.end(), path.begin(), path.end());
        put(message, (uint32_t)blob.size(), 4);
        put(message, (uint32_t)std::min(total - blob.size(), (size_t)0xFFFF), 2);
        status = reader_ask(reader, message, ext, answer);
        if ((status != OK && status != PARTIAL) || answer.empty())
        {
            definition.error = "not given: " + status_text(status, ext);
            return false;
        }
        blob.insert(blob.end(), answer.begin(), answer.end());
    }
    if (blob.size() < member_count * 8)
    {
        definition.error = "shorter than its members";
        return false;
    }

    const char* names = (const char*)blob.data() + member_count * 8;
    const char* end = (const char*)blob.data() + blob.size();
    std::vector<std::string> texts;
    while (names < end)
    {
        const char* stop = std::find(names, end, '\0');
        texts.push_back(std::string(names, stop));
        names = stop + 1;
    }
    definition.name = texts.empty() ? "" : texts[0].substr(0, texts[0].find(';'));
    for (size_t i = 0; i < member_count; i++)
    {
        ReaderMember member;
        member.info = (uint16_t)get(&blob[i * 8], 2);
        member.type = (uint16_t)get(&blob[i * 8 + 2], 2);
        member.offset = (uint32_t)get(&blob[i * 8 + 4], 4);
        member.name = i + 1 < texts.size() ? texts[i + 1] : "";
        definition.members.push_back(member);
    }
    return true;
}

const ReaderTag* reader_find(const Reader& reader, const std::string& name)
{
    for (const ReaderTag& tag : reader.tags)
    {
        if (_stricmp(tag.name.c_str(), name.c_str()) == 0)
        {
            return &tag;
        }
    }
    return nullptr;
}

const ReaderDefinition* reader_definition(const Reader& reader, uint16_t type)
{
    auto found = (type & STRUCTURE) != 0 ? reader.definitions.find(type & TEMPLATE_MASK)
                                         : reader.definitions.end();
    return found == reader.definitions.end() ? nullptr : &found->second;
}

bool reader_is_string(const ReaderDefinition& definition)
{
    return definition.members.size() == 2 && definition.members[0].name == "LEN" &&
           definition.members[1].name == "DATA" && (definition.members[1].type & 0xFF) == 0xC2;
}

std::string reader_type_text(const Reader& reader, const ReaderTag& tag)
{
    const ReaderDefinition* definition = reader_definition(reader, tag.type);
    bool structure = (tag.type & STRUCTURE) != 0;
    std::string text = definition != nullptr && !definition->name.empty() ? definition->name
                       : structure ? "a structure"
                                   : abcip_cip_type_name(tag.type & 0xFF);
    int dimensions = (tag.type >> 13) & 3;
    for (int d = 0; d < dimensions; d++)
    {
        text += (d == 0 ? "[" : ",") + std::to_string(tag.sizes[d]);
    }
    return text + (dimensions > 0 ? "]" : "");
}

// ---------------------------------------------------------------------------
//  Values.
// ---------------------------------------------------------------------------

int reader_raw(Reader& reader, const std::string& name, int count, uint16_t& type,
               std::vector<uint8_t>& data, unsigned& ext)
{
    unsigned char path[2 * MAX_NAME + 8];
    int length = abcip_build_tag_path(name.c_str(), path, (int)sizeof(path));
    data.clear();
    type = 0;
    ext = 0;
    if (length < 0)
    {
        return -1;
    }
    for (;;)
    {
        bool first = data.empty();
        std::vector<uint8_t> message = { (uint8_t)(first ? 0x4C : 0x52), (uint8_t)(length / 2) };
        message.insert(message.end(), path, path + length);
        put(message, (uint32_t)count, 2);
        if (!first)
        {
            put(message, (uint32_t)data.size(), 4);
        }
        std::vector<uint8_t> answer;
        int status = reader_ask(reader, message, ext, answer);
        if (status != OK && status != PARTIAL)
        {
            return status;
        }
        size_t header = answer.size() >= 2 && get(answer.data(), 2) == STRUCTURE_ANSWER ? 4 : 2;
        if (answer.size() <= header)
        {
            plc_set_error("the answer holds no value");
            return -1;
        }
        type = (uint16_t)get(answer.data(), 2);
        data.insert(data.end(), answer.begin() + (ptrdiff_t)header, answer.end());
        if (status == OK)
        {
            return OK;
        }
    }
}

std::string reader_attributes(Reader& reader, const ReaderTag& tag)
{
    constexpr int COUNT = 11;
    std::vector<uint8_t> path;
    put_instance(path, 0x6B, tag.instance);
    std::vector<uint8_t> message = { 0x03, (uint8_t)(path.size() / 2) };
    message.insert(message.end(), path.begin(), path.end());
    put(message, COUNT, 2);
    for (uint32_t i = 1; i <= COUNT; i++)
    {
        put(message, i, 2);
    }
    unsigned ext = 0;
    std::vector<uint8_t> answer;
    int status = reader_ask(reader, message, ext, answer);
    char text[16];
    snprintf(text, sizeof(text), "(0x%02X) ", status & 0xFF);
    return text + reader_hex(std::string(answer.begin(), answer.end()));
}

static bool decode(uint16_t type, const std::vector<uint8_t>& data, size_t at, BulkValue& value)
{
    struct Kind
    {
        uint8_t code;
        int size;
        bool is_signed;
    };
    constexpr Kind WHOLE[] = { { 0xC2, 1, true },  { 0xC3, 2, true },  { 0xC4, 4, true },
                               { 0xC5, 8, true },  { 0xC6, 1, false }, { 0xC7, 2, false },
                               { 0xC8, 4, false }, { 0xC9, 8, false }, { 0xD3, 4, false } };
    uint8_t code = (uint8_t)type;
    size_t left = data.size() - at;
    value = BulkValue();
    if (code == 0xC1 && left >= 1)
    {
        value.type = BulkType::BOOL;
        value.integer = data[at] != 0 ? 1 : 0;
        value.good = true;
    }
    if (code == 0xCA && left >= 4)
    {
        float number = 0.0f;
        memcpy(&number, &data[at], 4);
        value.type = BulkType::REAL;
        value.real = number;
        value.good = true;
    }
    if (code == 0xCB && left >= 8)
    {
        memcpy(&value.real, &data[at], 8);
        value.type = BulkType::REAL;
        value.good = true;
    }
    for (const Kind& kind : WHOLE)
    {
        if (kind.code == code && left >= (size_t)kind.size)
        {
            uint64_t bits = get(&data[at], kind.size);
            int shift = 64 - 8 * kind.size;
            value.integer = kind.is_signed ? (int64_t)(bits << shift) >> shift : (int64_t)bits;
            value.good = true;
        }
    }
    return value.good;
}

bool reader_value(Reader& reader, const std::string& leaf, bool is_bool, BulkValue& value,
                  std::string& error)
{
    uint16_t type = 0;
    unsigned ext = 0;
    std::vector<uint8_t> data;
    value = BulkValue();
    if (is_bool && !leaf.empty() && leaf.back() == ']')
    {
        // All words up to its own, so that how an element of it is numbered does not matter.
        size_t open = leaf.find_last_of("[,");
        int index = atoi(leaf.c_str() + open + 1);
        std::string from = leaf.substr(0, open + 1) + "0]";
        int status = reader_raw(reader, from, index / 32 + 1, type, data, ext);
        size_t at = (size_t)index / 8;
        if (status != OK || (type & 0xFF) != 0xD3 || at >= data.size())
        {
            error = status != OK ? status_text(status, ext) : "not an array of BOOL by name";
            return false;
        }
        value.type = BulkType::BOOL;
        value.integer = (data[at] >> (index % 8)) & 1;
        value.good = true;
        return true;
    }

    int status = reader_raw(reader, leaf, 1, type, data, ext);
    if (status != OK)
    {
        error = status_text(status, ext);
        return false;
    }
    if (type == STRUCTURE_ANSWER && data.size() >= 4) // a string, or it would not be one value
    {
        size_t length = (size_t)std::max((int32_t)get(data.data(), 4), 0);
        length = std::min(length, data.size() - 4);
        for (size_t i = 0; i < length; i++)
        {
            uint8_t letter = data[4 + i]; // Latin-1, to UTF-8
            if (letter >= 0x80)
            {
                value.text += (char)(0xC0 | (letter >> 6));
                letter = 0x80 | (letter & 0x3F);
            }
            value.text += (char)letter;
        }
        value.type = BulkType::STRING;
        value.good = true;
        return true;
    }
    if (!decode(type, data, 0, value))
    {
        char text[80];
        snprintf(text, sizeof(text), "type 0x%04X with %d bytes", type, (int)data.size());
        error = text;
        return false;
    }
    return true;
}

bool reader_same(const BulkValue& a, const BulkValue& b)
{
    return a.type == b.type && a.good == b.good && a.integer == b.integer && a.text == b.text &&
           memcmp(&a.real, &b.real, sizeof(a.real)) == 0;
}

std::string reader_value_text(const BulkValue& value)
{
    char text[64];
    if (!value.good)
    {
        return "no value";
    }
    switch (value.type)
    {
        case BulkType::BOOL:
        case BulkType::INTEGER:
            return std::to_string(value.integer);
        case BulkType::REAL:
            snprintf(text, sizeof(text), "%.9g", value.real);
            return text;
        case BulkType::STRING:
            return "'" + value.text + "'";
    }
    return "";
}

std::string reader_hex(const std::string& bytes)
{
    std::string text;
    for (unsigned char byte : bytes)
    {
        char two[8];
        snprintf(two, sizeof(two), "%02X ", byte);
        text += two;
    }
    return text;
}
