#pragma once

// The second opinion: reads a PLC by name, one message at a time, and takes the answers apart
// itself. It shares the connection and the names' encoding with the library, and nothing of how
// bulk.cpp looks things up and decodes them.

#include "bulk.hpp"
#include "plc.hpp"

#include <stdint.h>

#include <map>
#include <string>
#include <vector>

struct ReaderTag
{
    std::string name; // "Pump1", "Program:Main.Count"
    uint32_t instance = 0;
    uint16_t type = 0; // the whole type word
    uint32_t sizes[3] = {};
};

struct ReaderMember
{
    std::string name;
    uint16_t info = 0; // elements of an array, or the bit of a BOOL
    uint16_t type = 0;
    uint32_t offset = 0;
};

struct ReaderDefinition
{
    std::string name;
    std::string error;
    uint16_t handle = 0;
    uint32_t size = 0;
    std::vector<ReaderMember> members;
};

struct ReaderIdentity
{
    unsigned vendor = 0;
    unsigned product_type = 0;
    unsigned product = 0;
    unsigned major = 0;
    unsigned minor = 0;
    unsigned status = 0;
    unsigned serial = 0;
    std::string name;
};

struct Reader
{
    Plc plc = {};
    bool connected = false;
    std::vector<ReaderTag> tags; // system ones left out, those of programs included
    std::vector<std::string> programs;
    int left_out = 0;
    bool sizes_refused = false; // attribute 8
    std::map<uint16_t, ReaderDefinition> definitions;
};

// The attributes asked for in class 0xAC, and where each begins in the answer.
struct ReaderMarkers
{
    int status = -1;
    std::string bytes;
};

bool reader_connect(Reader& reader, const char* address, std::string& error);
void reader_close(Reader& reader);

// The CIP status, or -1 when the connection is gone: reader.connected is false then.
int reader_ask(Reader& reader, const std::vector<uint8_t>& message, unsigned& ext,
               std::vector<uint8_t>& answer);

bool reader_identity(Reader& reader, ReaderIdentity& identity, std::string& error);
ReaderMarkers reader_markers(Reader& reader);
std::vector<uint8_t> reader_identity_message();
std::vector<uint8_t> reader_markers_message();
bool reader_take_identity(const std::vector<uint8_t>& answer, ReaderIdentity& identity);

// All tags and the definitions of their structures. False when the PLC gives no list.
bool reader_list(Reader& reader, std::string& error);
const ReaderTag* reader_find(const Reader& reader, const std::string& name);

// The definition of a structure's tag or member, or null.
const ReaderDefinition* reader_definition(const Reader& reader, uint16_t type);
bool reader_is_string(const ReaderDefinition& definition);
std::string reader_type_text(const Reader& reader, const ReaderTag& tag);

// Raw: count elements from name on. The type word and the bytes after it, a structure's handle
// left out. 0 or the status.
int reader_raw(Reader& reader, const std::string& name, int count, uint16_t& type,
               std::vector<uint8_t>& data, unsigned& ext);

// Attributes 1 to 11 of a tag in the list, as the PLC sends them, or what it says instead. Only
// some of them are in a manual.
std::string reader_attributes(Reader& reader, const ReaderTag& tag);

// One value, as the library spells its leaves. "Flags[37]" of a BOOL array is bit 5 of its second
// word. False with the reason in error.
bool reader_value(Reader& reader, const std::string& leaf, bool is_bool, BulkValue& value,
                  std::string& error);

bool reader_same(const BulkValue& a, const BulkValue& b);
std::string reader_value_text(const BulkValue& value);
std::string reader_hex(const std::string& bytes);
