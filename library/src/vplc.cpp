// The virtual Logix processor. docs/protocol-ethernet-ip.md is the wire reference, cited here as
// [proto 4.2], and 1756-PM020D is the authority for tags, types and instances [PM020].
//
// Every byte that arrives is suspect. It is read only through a Reader, which cannot run past the
// end, and replies grow a vector, so there is no fixed buffer to overrun.

#include "vplc.hpp"

#include "net.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <map>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unordered_map>
#include <vector>

constexpr int ENIP_PORT = 44818;
constexpr int HEADER_SIZE = 24;
constexpr int MAX_FRAME = 4200; // the largest Large Forward Open, and its wrapping
constexpr int MAX_CLIENTS = 64;
constexpr int FRAMES_PER_TICK = 8; // from one client, so that none holds up the rest
constexpr int DATAGRAMS_PER_TICK = 16;
constexpr int MAX_ELEMENTS = 2000000;
constexpr int64_t MAX_TAG_BYTES = 32 * 1024 * 1024;
constexpr int64_t MAX_TYPE_BYTES = 1024 * 1024;
constexpr int MAX_COMPONENT = 255;
constexpr int MAX_MEMBER_NAME = 40; // Studio's limit
constexpr int MAX_MEMBERS = 1000;

constexpr int SMALL_MAX = 511;
constexpr int LARGE_MAX = 4002;
constexpr int SMALLEST_CONNECTION = 32;
constexpr int UNCONNECTED_ROOM = 504;
constexpr int DEFAULT_CONNECTION_LIMIT = 32;
constexpr unsigned SHIFT_LIMIT = 7; // the timeout multiplier is 4 << n

// Encapsulation [proto 2.2, 2.3].
constexpr unsigned ENCAP_NOP = 0x0000;
constexpr unsigned ENCAP_LIST_IDENTITY = 0x0063;
constexpr unsigned ENCAP_REGISTER = 0x0065;
constexpr unsigned ENCAP_UNREGISTER = 0x0066;
constexpr unsigned ENCAP_SEND_RR_DATA = 0x006F;
constexpr unsigned ENCAP_SEND_UNIT_DATA = 0x0070;
constexpr unsigned ENCAP_BAD_COMMAND = 0x0001;
constexpr unsigned ENCAP_MALFORMED = 0x0003;
constexpr unsigned ENCAP_BAD_SESSION = 0x0064;
constexpr unsigned ENCAP_BAD_VERSION = 0x0069;

constexpr unsigned ITEM_NULL = 0x0000;
constexpr unsigned ITEM_IDENTITY = 0x000C;
constexpr unsigned ITEM_CONNECTED_ADDRESS = 0x00A1;
constexpr unsigned ITEM_CONNECTED_DATA = 0x00B1;
constexpr unsigned ITEM_UNCONNECTED_DATA = 0x00B2;

// CIP services and classes [proto 3.4].
constexpr unsigned GET_ATTRIBUTES_ALL = 0x01;
constexpr unsigned GET_ATTRIBUTE_LIST = 0x03;
constexpr unsigned MULTIPLE_SERVICE = 0x0A;
constexpr unsigned GET_ATTRIBUTE_SINGLE = 0x0E;
constexpr unsigned READ_TAG = 0x4C; // and Read Template, on the Template class
constexpr unsigned WRITE_TAG = 0x4D;
constexpr unsigned FORWARD_CLOSE = 0x4E;
constexpr unsigned READ_TAG_FRAGMENTED = 0x52;
constexpr unsigned FORWARD_OPEN = 0x54;
constexpr unsigned GET_INSTANCE_ATTRIBUTE_LIST = 0x55;
constexpr unsigned LARGE_FORWARD_OPEN = 0x5B;
constexpr unsigned CLASS_IDENTITY = 0x01;
constexpr unsigned CLASS_MESSAGE_ROUTER = 0x02;
constexpr unsigned CLASS_CONNECTION_MANAGER = 0x06;
constexpr unsigned CLASS_SYMBOL = 0x6B;
constexpr unsigned CLASS_TEMPLATE = 0x6C;
constexpr unsigned CLASS_CHANGES = 0xAC; // [PM020, chapter 2, step 5]

// General statuses [proto 12.1].
constexpr unsigned OK = 0x00;
constexpr unsigned CONNECTION_FAILURE = 0x01;
constexpr unsigned PATH_SEGMENT_ERROR = 0x04; // no such tag
constexpr unsigned PATH_UNKNOWN = 0x05;       // the tag is there, that element is not
constexpr unsigned PARTIAL = 0x06;
constexpr unsigned SERVICE_NOT_SUPPORTED = 0x08;
constexpr unsigned ATTRIBUTE_LIST_ERROR = 0x0A;
constexpr unsigned PRIVILEGE_VIOLATION = 0x0F;
constexpr unsigned STATE_CONFLICT = 0x10;
constexpr unsigned REPLY_TOO_LARGE = 0x11;
constexpr unsigned NOT_ENOUGH_DATA = 0x13;
constexpr unsigned ATTRIBUTE_NOT_SUPPORTED = 0x14;
constexpr unsigned TOO_MUCH_DATA = 0x15;
constexpr unsigned EMBEDDED_ERROR = 0x1E;
constexpr unsigned GENERAL_ERROR = 0xFF;
constexpr unsigned EXT_PAST_END = 0x2105; // elements or byte offset [PM020, Read Tag Fragmented]
constexpr unsigned EXT_TYPE = 0x2107;

// Extended statuses of a refused open or close [proto 12.2].
constexpr unsigned EXT_IN_USE = 0x0100;
constexpr unsigned EXT_TRANSPORT = 0x0103;
constexpr unsigned EXT_NOT_FOUND = 0x0107;
constexpr unsigned EXT_PARAMETER = 0x0108;
constexpr unsigned EXT_SIZE = 0x0109;
constexpr unsigned EXT_NO_CONNECTIONS = 0x0113;
constexpr unsigned EXT_LINK_ADDRESS = 0x0312;

constexpr unsigned SYMBOL_STRUCTURE = 0x8000;
constexpr unsigned SYMBOL_ONE_DIMENSION = 0x2000;
constexpr unsigned SYMBOL_PROGRAM = 0x1068;

// Template instances: user types are 100 to EFF, predefined ones above [PM020, step 2].
constexpr unsigned FIRST_TEMPLATE = 0x100;
constexpr unsigned LAST_TEMPLATE = 0xEFF;
constexpr unsigned PREDEFINED_TEMPLATE = 0xF81; // ours: only that it is past LAST_TEMPLATE counts
constexpr const char* PREDEFINED[3] = { "control", "counter", "timer" };
constexpr unsigned STRING_TEMPLATE = 0xFCE; // its handle too
constexpr unsigned NO_TEMPLATE = 0xF00;     // for "Station" of tags named "Station.xxx"
constexpr unsigned STRUCTURE_TAG = 0x02A0;  // goes before the handle
constexpr int TEMPLATE_OVERHEAD = 23;       // the definition's size counts this many bytes more
constexpr int STRING_CAPACITY = 82;
constexpr const char* HOST_PREFIX = "ZZZZZZZZZZ";
constexpr int FIRST_TYPE = 100; // what vplc_add_type returns first
constexpr int STRING_TYPE = 0;  // index in Vplc.types

// What ListIdentity and the Identity object say. The name tells a person scanning the network
// that this is not a real one.
constexpr unsigned IDENTITY_VENDOR = 1; // Rockwell: programs look for it
constexpr unsigned IDENTITY_TYPE = 14;  // programmable logic controller
constexpr unsigned IDENTITY_PRODUCT = 1;
constexpr unsigned IDENTITY_MAJOR = 33;
constexpr unsigned IDENTITY_OLD_MAJOR = 20;
constexpr unsigned IDENTITY_MINOR = 11;
constexpr unsigned STATUS_RUN = 0x3060;
constexpr unsigned STATUS_PROGRAM = 0x3070;
constexpr unsigned STATUS_FAULTED = 0x3450; // major recoverable fault
constexpr unsigned IDENTITY_SERIAL = 0x00C0FFEE;
constexpr unsigned IDENTITY_STATE = 3; // operational
constexpr const char* IDENTITY_NAME = "Virtual PLC";

typedef std::vector<unsigned char> Bytes;

struct VplcReader
{
    const unsigned char* data;
    int len;
    int at;
    bool ok; // false once anything was read that was not there
};

struct VplcAtomicType
{
    int type;
    unsigned code;
    int size;
    bool is_signed;
};

constexpr VplcAtomicType ATOMIC_TYPES[] = {
    { TAG_BOOL, 0xC1, 1, false },   { TAG_INT, 0xC3, 2, true },     { TAG_DINT, 0xC4, 4, true },
    { TAG_REAL, 0xCA, 4, false },   { VPLC_SINT, 0xC2, 1, true },   { VPLC_LINT, 0xC5, 8, true },
    { VPLC_USINT, 0xC6, 1, false }, { VPLC_UINT, 0xC7, 2, false },  { VPLC_UDINT, 0xC8, 4, false },
    { VPLC_ULINT, 0xC9, 8, false }, { VPLC_LREAL, 0xCB, 8, false }, { VPLC_DWORD, 0xD3, 4, false },
};

// type is a TAG_ or VPLC_ number, or FIRST_TYPE and up for Vplc.types.
struct VplcMember
{
    std::string name;
    int type;
    int count; // 0 for one that is not an array
    int offset;
    int bit;     // of a BOOL, in its host
    bool hidden; // such a host
};

struct VplcStructureType
{
    std::string name;
    std::vector<VplcMember> members; // in layout order, hosts included
    int size;
    int align;
    unsigned handle;
    unsigned instance;
    bool changed;    // in this download
    bool has_secret; // a member with External Access None
    bool wrong_definition;
    bool no_definition;
};

struct VplcTag
{
    std::string name; // as it was added
    bool removed;
    int type;
    int count;
    int dimensions[3]; // all zero for one that is not set apart
    bool read_only;
    bool secret; // no reading it either
    Bytes data;  // as it goes over the wire, but a BOOL is 0 or 1
};

// What a browse lists: every controller tag once, and "Station" for all of Station.xxx.
struct VplcSymbol
{
    std::string name;
    unsigned type; // for a structure, without its template
    int tag;       // -1 for "Station" and for a program
    bool array;
    unsigned instance;
};

struct VplcConnection
{
    int owner; // the client's id, which outlives the client
    unsigned serial;
    unsigned vendor;
    unsigned originator;
    unsigned id_ot; // what the client sends on
    unsigned id_to;
    int size;
    int64_t timeout_ms;
    int64_t used_ms;
};

struct VplcClient
{
    int id;
    int sock;
    unsigned session;
    int requests;
    bool closing;
    Bytes received;
    Bytes unsent;
};

// A step of a path: a name, or an element number when the name is empty.
struct VplcStep
{
    std::string name; // lower case, as the tags are kept
    unsigned index;
};

// A request path: names and element numbers, after an object's class and instance or without them.
struct VplcTarget
{
    bool valid;
    bool has_object;
    unsigned object_class;
    unsigned instance;
    std::vector<VplcStep> steps;
};

// Where a path ends up: so many elements of a type, somewhere in a tag.
struct VplcPlace
{
    unsigned status; // OK, or why there is nothing
    int tag;
    int type;
    int64_t offset;
    int count;    // elements from here to the end
    bool indexed; // one of an array, not the whole
    int bit;      // of a BOOL in a host, or -1
};

struct Vplc
{
    std::vector<VplcTag> tags;
    std::unordered_map<std::string, int> tag_by_name;
    std::vector<VplcStructureType> types;
    std::vector<VplcSymbol> symbols;
    std::unordered_map<std::string, int> symbol_by_name;
    std::map<unsigned, int> symbol_by_instance;
    std::vector<unsigned> free_instances; // of removed tags, the next to be used last
    unsigned last_instance;

    VplcMode mode;
    bool downloading;
    unsigned tag_changes; // the change markers are made from these
    unsigned type_changes;
    unsigned download_changes;
    bool old_firmware;
    bool no_change_markers;
    bool odd_marker_count;
    bool locked;
    bool stuck_markers;
    unsigned status_word; // 0 to go by the mode
    int crossed[2];       // tags, -1 for none

    int listener;
    SOCKET udp;
    in_addr ip;
    std::vector<VplcClient> clients;
    std::vector<VplcConnection> connections;
    int last_client_id;
    unsigned last_session;
    unsigned last_connection_id;
    int64_t requests;

    bool silent;
    int quiet_after;
    bool refuse_large_open;
    int connection_limit;
};

static unsigned take(VplcReader& reader, int size);
static VplcReader take_part(VplcReader& reader, int len);
static int left(const VplcReader& reader);
static void put(Bytes& out, unsigned value, int size);
static void put_at(Bytes& out, size_t at, unsigned value, int size);
static uint64_t load(const unsigned char* data, int size);
static void store(unsigned char* data, int size, uint64_t value);
static const VplcAtomicType* atomic_type(int type);
static VplcStructureType* structure_type(Vplc* vplc, int type);
static const VplcStructureType* structure_type(const Vplc* vplc, int type);
static bool is_type(const Vplc* vplc, int type);
static int type_size(const Vplc* vplc, int type);
static int type_align(const Vplc* vplc, int type);
static unsigned type_word(const Vplc* vplc, int type);
static bool type_in_use(const Vplc* vplc, int type);
static bool is_simple_name(const char* name);
static bool append_member(Vplc* vplc, VplcStructureType& structure, const char* name,
                          int member_type, int count);
static void lay_out(Vplc* vplc, VplcStructureType& structure);
static Bytes template_data(const Vplc* vplc, const VplcStructureType& structure);
static unsigned free_template(const Vplc* vplc);
static void rotate_instances(Vplc* vplc);
static std::string lower_case(const std::string& text);
static bool is_name(const char* name);
static void add_symbol(Vplc* vplc, const std::string& tag_name, int tag);
static bool split_path(const char* path, std::vector<VplcStep>& steps);
static VplcPlace nowhere(unsigned status);
static VplcPlace find_place(const Vplc* vplc, const std::vector<VplcStep>& steps);
static VplcPlace find_from_symbol(const Vplc* vplc, const VplcTarget& target);
static VplcPlace walk(const Vplc* vplc, int tag, const std::vector<VplcStep>& steps, size_t at);
static VplcPlace find_for_program(const Vplc* vplc, const char* path);
static const VplcMember* find_member(const VplcStructureType& structure, const std::string& name);
static bool find_text(const Vplc* vplc, const VplcPlace& place, int64_t& length_at,
                      int64_t& data_at, int& capacity);
static void accept_clients(Vplc* vplc);
static void tick_client(Vplc* vplc, VplcClient& client);
static bool flush(VplcClient& client);
static void tick_udp(Vplc* vplc);
static void expire_connections(Vplc* vplc);
static void answer_frame(Vplc* vplc, VplcClient& client, VplcReader frame);
static void send_frame(VplcClient& client, unsigned command, unsigned status,
                       const unsigned char* context, const Bytes& data);
static void put_header(Bytes& out, unsigned command, unsigned session, unsigned status,
                       const unsigned char* context, int len);
static unsigned identity_status(const Vplc* vplc);
static void put_identity(const Vplc* vplc, Bytes& out);
static bool put_identity_attribute(const Vplc* vplc, unsigned attribute, Bytes& out);
static void put_list_identity(const Vplc* vplc, Bytes& out);
static bool answer_packet(Vplc* vplc, VplcClient& client, VplcReader body, bool connected,
                          Bytes& out);
static void answer_unconnected(Vplc* vplc, VplcClient& client, VplcReader request, Bytes& out);
static void answer_request(Vplc* vplc, VplcReader request, int room, bool inside_multiple,
                           Bytes& out);
static VplcTarget take_path(VplcReader path);
static void put_status(Bytes& out, unsigned service, unsigned status, int extended);
static void forward_open(Vplc* vplc, VplcClient& client, unsigned service, VplcReader body,
                         Bytes& out);
static void forward_close(Vplc* vplc, VplcReader body, Bytes& out);
static void answer_multiple(Vplc* vplc, VplcReader body, int room, Bytes& out);
static void answer_object(Vplc* vplc, unsigned service, const VplcTarget& target, VplcReader body,
                          int room, bool inside_multiple, Bytes& out);
static void answer_read(const Vplc* vplc, const VplcPlace& place, unsigned service,
                        VplcReader body, int room, Bytes& out);
static void answer_write(Vplc* vplc, const VplcPlace& place, VplcReader body, Bytes& out);
static void answer_browse(const Vplc* vplc, unsigned instance, VplcReader body, int room,
                          Bytes& out);
static void list_symbols(const Vplc* vplc, const std::vector<VplcSymbol>& symbols,
                         const std::map<unsigned, int>& by_instance, unsigned instance,
                         VplcReader body, int room, Bytes& out);
static void answer_attribute_list(const Vplc* vplc, const VplcTarget& target, VplcReader body,
                                  Bytes& out);
static bool put_attribute(const Vplc* vplc, const VplcTarget& target, unsigned attribute,
                          Bytes& out);
static bool put_symbol_attribute(const Vplc* vplc, const VplcSymbol& symbol, unsigned attribute,
                                 Bytes& out);
static void answer_read_template(const Vplc* vplc, unsigned instance, VplcReader body, int room,
                                 Bytes& out);
static const VplcStructureType* find_template(const Vplc* vplc, unsigned instance);
static void answer_program_browse(const Vplc* vplc, const std::string& program, unsigned instance,
                                  VplcReader body, int room, Bytes& out);
static bool never_whole(const Vplc* vplc, int type);
static int dimension_count(const Vplc* vplc, const VplcSymbol& symbol);

// ---------------------------------------------------------------------------
//  The program's side.
// ---------------------------------------------------------------------------

Vplc* vplc_create()
{
    Vplc* vplc = new Vplc();
    vplc->listener = -1;
    vplc->udp = INVALID_SOCKET;
    vplc->connection_limit = DEFAULT_CONNECTION_LIMIT;
    vplc->crossed[0] = vplc->crossed[1] = -1;

    VplcStructureType string = {};
    string.name = "STRING";
    string.instance = STRING_TEMPLATE;
    append_member(vplc, string, "LEN", TAG_DINT, 1);
    append_member(vplc, string, "DATA", VPLC_SINT, STRING_CAPACITY);
    lay_out(vplc, string);
    string.handle = STRING_TEMPLATE;
    vplc->types.push_back(string);
    return vplc;
}

void vplc_destroy(Vplc* vplc)
{
    vplc_drop_clients(vplc);
    net_close(vplc->listener);
    if (vplc->udp != INVALID_SOCKET)
    {
        closesocket(vplc->udp);
    }
    delete vplc;
}

int vplc_add_tag(Vplc* vplc, const char* name, int type, int count)
{
    if (!is_name(name))
    {
        plc_set_error("'%s' can't be a tag name", name ? name : "");
        return -1;
    }
    if (!is_type(vplc, type) || count < 1 || count > MAX_ELEMENTS ||
        (int64_t)type_size(vplc, type) * count > MAX_TAG_BYTES)
    {
        plc_set_error("tag '%s': bad type or element count", name);
        return -1;
    }
    if (type_size(vplc, type) == 0)
    {
        plc_set_error("tag '%s': its type has no members", name);
        return -1;
    }
    if (type == TAG_BOOL && count > 1)
    {
        plc_set_error("tag '%s': an array of BOOL is DWORDs on a real processor", name);
        return -1;
    }

    std::string key = lower_case(name);
    if (vplc->tag_by_name.count(key) > 0)
    {
        plc_set_error("there is already a tag '%s'", name);
        return -1;
    }
    VplcTag tag = {};
    tag.name = name;
    tag.type = type;
    tag.count = count;
    tag.data.resize((size_t)type_size(vplc, type) * (size_t)count);
    vplc->tags.push_back(tag);
    int index = (int)vplc->tags.size() - 1;
    vplc->tag_by_name[key] = index;
    add_symbol(vplc, name, index);
    vplc->tag_changes++;
    return index;
}

int vplc_set_dimensions(Vplc* vplc, int tag, int first, int second, int third)
{
    if (tag < 0 || tag >= (int)vplc->tags.size() || first < 1 || second < 1 || third < 0 ||
        (int64_t)first * second * std::max(third, 1) != vplc->tags[tag].count)
    {
        plc_set_error("those dimensions do not fit the array");
        return -1;
    }
    vplc->tags[tag].dimensions[0] = first;
    vplc->tags[tag].dimensions[1] = second;
    vplc->tags[tag].dimensions[2] = third;
    return 0;
}

void vplc_set_secret_member(Vplc* vplc, int type)
{
    int index = type - FIRST_TYPE;
    if (index >= 0 && index < (int)vplc->types.size())
    {
        vplc->types[index].has_secret = true;
    }
}

void vplc_set_secret_tag(Vplc* vplc, int tag, bool secret)
{
    if (tag >= 0 && tag < (int)vplc->tags.size())
    {
        vplc->tags[tag].secret = secret;
    }
}

void vplc_set_read_only(Vplc* vplc, int tag, bool read_only)
{
    if (tag >= 0 && tag < (int)vplc->tags.size())
    {
        vplc->tags[tag].read_only = read_only;
    }
}

int vplc_add_type(Vplc* vplc, const char* name)
{
    std::string plain = name ? name : ""; // a module's type has colons: "AB:Embedded:I"
    std::replace(plain.begin(), plain.end(), ':', '_');
    if (!is_simple_name(plain.c_str()))
    {
        plc_set_error("'%s' can't be a type's name", name ? name : "");
        return -1;
    }
    for (const VplcStructureType& other : vplc->types)
    {
        if (lower_case(other.name) == lower_case(name))
        {
            plc_set_error("there is already a type '%s'", name);
            return -1;
        }
    }
    VplcStructureType structure = {};
    structure.name = name;
    structure.align = 4;
    structure.instance = free_template(vplc);
    if (structure.instance == 0)
    {
        plc_set_error("type '%s': there are too many types", name);
        return -1;
    }
    for (int i = 0; i < 3; i++)
    {
        if (lower_case(name) == PREDEFINED[i])
        {
            structure.instance = PREDEFINED_TEMPLATE + (unsigned)i;
        }
    }
    vplc->types.push_back(structure);
    vplc->type_changes++;
    return FIRST_TYPE + (int)vplc->types.size() - 1;
}

int vplc_add_member(Vplc* vplc, int type, const char* name, int member_type, int count)
{
    VplcStructureType* structure = structure_type(vplc, type);
    if (structure == nullptr || type == FIRST_TYPE + STRING_TYPE || type == VPLC_STRING)
    {
        plc_set_error("there is no type %d to add a member to", type);
        return -1;
    }
    if (!vplc->downloading && type_in_use(vplc, type))
    {
        plc_set_error("type '%s' is in use; change it in a download", structure->name.c_str());
        return -1;
    }
    // Only types made before this one, so that none can hold itself.
    if (!is_type(vplc, member_type) || (member_type >= FIRST_TYPE && member_type >= type) ||
        type_size(vplc, member_type) == 0)
    {
        plc_set_error("member '%s': not a type that can go in '%s'", name ? name : "",
                      structure->name.c_str());
        return -1;
    }
    if (member_type == TAG_BOOL && count > 1)
    {
        plc_set_error("member '%s': an array of BOOL is DWORDs on a real processor", name);
        return -1;
    }
    if (!is_simple_name(name) || find_member(*structure, lower_case(name)) != nullptr)
    {
        plc_set_error("'%s' can't be a member's name, or is taken", name ? name : "");
        return -1;
    }
    VplcStructureType before = *structure;
    bool fits = count >= 1 && count <= UINT16_MAX &&
                (int)structure->members.size() < MAX_MEMBERS &&
                (int64_t)type_size(vplc, member_type) * count <= MAX_TYPE_BYTES &&
                append_member(vplc, *structure, name, member_type, count);
    if (!fits)
    {
        *structure = before;
        plc_set_error("member '%s': the type gets too large", name);
        return -1;
    }
    lay_out(vplc, *structure);
    structure->changed = vplc->downloading;
    vplc->type_changes++;
    return 0;
}

int64_t vplc_get_integer(const Vplc* vplc, const char* path)
{
    VplcPlace place = find_for_program(vplc, path);
    const VplcAtomicType* atomic = atomic_type(place.type);
    if (place.status != OK || atomic == nullptr)
    {
        return 0;
    }
    const unsigned char* data = &vplc->tags[place.tag].data[(size_t)place.offset];
    if (place.bit >= 0)
    {
        return (load(data, 4 <= atomic->size ? 4 : 1) >> place.bit) & 1;
    }
    if (place.type == TAG_REAL || place.type == VPLC_LREAL)
    {
        return (int64_t)vplc_get_real(vplc, path);
    }
    uint64_t raw = load(data, atomic->size);
    int unused = 64 - 8 * atomic->size;
    return atomic->is_signed ? (int64_t)(raw << unused) >> unused : (int64_t)raw;
}

double vplc_get_real(const Vplc* vplc, const char* path)
{
    VplcPlace place = find_for_program(vplc, path);
    if (place.status != OK || (place.type != TAG_REAL && place.type != VPLC_LREAL))
    {
        return place.status == OK ? (double)vplc_get_integer(vplc, path) : 0.0;
    }
    const unsigned char* data = &vplc->tags[place.tag].data[(size_t)place.offset];
    if (place.type == TAG_REAL)
    {
        float value = 0.0f;
        memcpy(&value, data, sizeof(value));
        return (double)value;
    }
    double value = 0.0;
    memcpy(&value, data, sizeof(value));
    return value;
}

std::string vplc_get_text(const Vplc* vplc, const char* path)
{
    VplcPlace place = find_for_program(vplc, path);
    int64_t length_at = 0;
    int64_t data_at = 0;
    int capacity = 0;
    if (place.status != OK || !find_text(vplc, place, length_at, data_at, capacity))
    {
        return std::string();
    }
    const Bytes& data = vplc->tags[place.tag].data;
    int length = (int)load(&data[(size_t)length_at], 4);
    length = std::clamp(length, 0, capacity);
    return std::string((const char*)&data[(size_t)data_at], (size_t)length);
}

int vplc_set_integer(Vplc* vplc, const char* path, int64_t value)
{
    VplcPlace place = find_for_program(vplc, path);
    const VplcAtomicType* atomic = atomic_type(place.type);
    if (place.status != OK || atomic == nullptr)
    {
        plc_set_error("there is no number '%s'", path ? path : "");
        return -1;
    }
    if (place.type == TAG_REAL || place.type == VPLC_LREAL)
    {
        return vplc_set_real(vplc, path, (double)value);
    }
    unsigned char* data = &vplc->tags[place.tag].data[(size_t)place.offset];
    if (place.bit >= 0)
    {
        int size = atomic->size >= 4 ? 4 : 1;
        uint64_t mask = (uint64_t)1 << place.bit;
        uint64_t old = load(data, size);
        store(data, size, value != 0 ? old | mask : old & ~mask);
        return 0;
    }
    store(data, atomic->size, place.type == TAG_BOOL ? (value != 0 ? 1 : 0) : (uint64_t)value);
    return 0;
}

int vplc_set_real(Vplc* vplc, const char* path, double value)
{
    VplcPlace place = find_for_program(vplc, path);
    if (place.status != OK || (place.type != TAG_REAL && place.type != VPLC_LREAL))
    {
        plc_set_error("there is no real number '%s'", path ? path : "");
        return -1;
    }
    unsigned char* data = &vplc->tags[place.tag].data[(size_t)place.offset];
    float single = (float)value;
    if (place.type == TAG_REAL)
    {
        memcpy(data, &single, sizeof(single));
    }
    else
    {
        memcpy(data, &value, sizeof(value));
    }
    return 0;
}

int vplc_set_text(Vplc* vplc, const char* path, const char* text)
{
    VplcPlace place = find_for_program(vplc, path);
    int64_t length_at = 0;
    int64_t data_at = 0;
    int capacity = 0;
    if (text == nullptr || place.status != OK ||
        !find_text(vplc, place, length_at, data_at, capacity))
    {
        plc_set_error("there is no string '%s'", path ? path : "");
        return -1;
    }
    Bytes& data = vplc->tags[place.tag].data;
    int length = (int)std::min(strlen(text), (size_t)capacity);
    store(&data[(size_t)length_at], 4, (uint64_t)length);
    memcpy(&data[(size_t)data_at], text,
           (size_t)length); // what was there after it stays, as in a PLC
    return 0;
}

void vplc_remove_tag(Vplc* vplc, int tag)
{
    if (tag < 0 || tag >= (int)vplc->tags.size() || vplc->tags[tag].removed)
    {
        return;
    }
    vplc->tags[tag] = VplcTag{};
    vplc->tags[tag].removed = true;
    for (auto entry = vplc->tag_by_name.begin(); entry != vplc->tag_by_name.end(); ++entry)
    {
        if (entry->second == tag)
        {
            vplc->tag_by_name.erase(entry);
            break;
        }
    }
    for (auto entry = vplc->symbol_by_instance.begin(); entry != vplc->symbol_by_instance.end();
         ++entry)
    {
        VplcSymbol& symbol = vplc->symbols[entry->second];
        if (symbol.tag == tag)
        {
            vplc->symbol_by_name.erase(lower_case(symbol.name));
            vplc->free_instances.push_back(entry->first);
            vplc->symbol_by_instance.erase(entry);
            break;
        }
    }
    vplc->tag_changes++;
}

void vplc_download_begin(Vplc* vplc)
{
    vplc->downloading = true;
}

int vplc_clear_type(Vplc* vplc, int type)
{
    VplcStructureType* structure = structure_type(vplc, type);
    if (structure == nullptr || structure == &vplc->types[STRING_TYPE] || !vplc->downloading)
    {
        plc_set_error("only a type of your own can be cleared, and only in a download");
        return -1;
    }
    structure->members.clear();
    structure->size = 0;
    structure->align = 4;
    structure->changed = true;
    return 0;
}

void vplc_download_end(Vplc* vplc)
{
    if (!vplc->downloading)
    {
        return;
    }
    // A type comes after every type it holds, so one pass reaches them all.
    for (VplcStructureType& structure : vplc->types)
    {
        for (const VplcMember& member : structure.members)
        {
            const VplcStructureType* held = structure_type(vplc, member.type);
            structure.changed = structure.changed || (held != nullptr && held->changed);
        }
        if (structure.changed)
        {
            lay_out(vplc, structure);
        }
    }
    for (VplcTag& tag : vplc->tags)
    {
        const VplcStructureType* structure = structure_type(vplc, tag.type);
        if (!tag.removed && structure != nullptr && structure->changed)
        {
            tag.data.assign((size_t)structure->size * (size_t)tag.count, 0);
        }
    }
    for (VplcStructureType& structure : vplc->types)
    {
        structure.changed = false;
    }
    rotate_instances(vplc);
    vplc->download_changes++;
    vplc->downloading = false;
}

void vplc_set_mode(Vplc* vplc, VplcMode mode)
{
    vplc->mode = mode;
}

int vplc_listen(Vplc* vplc, const char* ip)
{
    if (vplc->listener >= 0)
    {
        plc_set_error("the virtual PLC is already listening");
        return -1;
    }
    int listener = net_listen(ip, ENIP_PORT);
    if (listener < 0)
    {
        plc_set_error("%s port %d: %s", ip, ENIP_PORT, net_error());
        return -1;
    }

    // Discovery comes over UDP. The address is good, or listening had failed.
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ENIP_PORT);
    inet_pton(AF_INET, ip, &addr.sin_addr);
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    u_long no_wait = 1;
    if (udp == INVALID_SOCKET || ioctlsocket(udp, FIONBIO, &no_wait) != 0 ||
        bind(udp, (sockaddr*)&addr, (int)sizeof(addr)) != 0)
    {
        plc_set_error("%s UDP port %d: winsock error %d", ip, ENIP_PORT, WSAGetLastError());
        if (udp != INVALID_SOCKET)
        {
            closesocket(udp);
        }
        net_close(listener);
        return -1;
    }
    vplc->listener = listener;
    vplc->udp = udp;
    vplc->ip = addr.sin_addr;
    return 0;
}

void vplc_tick(Vplc* vplc)
{
    if (vplc->listener < 0)
    {
        return;
    }
    accept_clients(vplc);
    for (VplcClient& client : vplc->clients)
    {
        tick_client(vplc, client);
    }
    for (size_t i = vplc->clients.size(); i-- > 0;)
    {
        if (vplc->clients[i].closing)
        {
            // Its connections stay, as on a real processor, until they time out.
            net_close(vplc->clients[i].sock);
            vplc->clients.erase(vplc->clients.begin() + (ptrdiff_t)i);
        }
    }
    tick_udp(vplc);
    expire_connections(vplc);
}

Value vplc_get(const Vplc* vplc, int tag, int element)
{
    Value value = {};
    if (tag < 0 || tag >= (int)vplc->tags.size())
    {
        return value;
    }
    const VplcTag& found = vplc->tags[tag];
    const VplcAtomicType* atomic = atomic_type(found.type);
    if (found.removed || atomic == nullptr)
    {
        return value;
    }
    bool real = found.type == TAG_REAL || found.type == VPLC_LREAL;
    value.type = (unsigned char)(real                          ? TAG_REAL
                                 : found.type < TAG_TYPE_COUNT ? found.type
                                                               : TAG_DINT);
    if (element < 0 || element >= found.count)
    {
        return value;
    }
    value.good = 1;
    const unsigned char* data = &found.data[(size_t)element * (size_t)atomic->size];
    if (found.type == TAG_REAL)
    {
        memcpy(&value.f, data, sizeof(value.f));
    }
    else if (found.type == VPLC_LREAL)
    {
        double wide = 0.0;
        memcpy(&wide, data, sizeof(wide));
        value.f = (float)wide;
    }
    else
    {
        uint64_t raw = load(data, atomic->size);
        int unused = 64 - 8 * atomic->size;
        value.i = (int32_t)(atomic->is_signed ? (int64_t)(raw << unused) >> unused : (int64_t)raw);
    }
    return value;
}

void vplc_set(Vplc* vplc, int tag, int element, Value value)
{
    if (tag < 0 || tag >= (int)vplc->tags.size() || element < 0 ||
        element >= vplc->tags[tag].count)
    {
        return;
    }
    VplcTag& found = vplc->tags[tag];
    const VplcAtomicType* atomic = atomic_type(found.type);
    if (found.removed || atomic == nullptr)
    {
        return;
    }
    unsigned char* data = &found.data[(size_t)element * (size_t)atomic->size];
    if (found.type == TAG_REAL)
    {
        memcpy(data, &value.f, sizeof(value.f));
    }
    else if (found.type == VPLC_LREAL)
    {
        double wide = (double)value.f;
        memcpy(data, &wide, sizeof(wide));
    }
    else
    {
        int64_t whole = found.type == TAG_BOOL ? (value.i != 0 ? 1 : 0) : value.i;
        store(data, atomic->size, (uint64_t)whole);
    }
}

int vplc_client_count(const Vplc* vplc)
{
    return (int)vplc->clients.size();
}

int vplc_connection_count(const Vplc* vplc)
{
    return (int)vplc->connections.size();
}

int64_t vplc_request_count(const Vplc* vplc)
{
    return vplc->requests;
}

void vplc_set_silent(Vplc* vplc, bool silent)
{
    vplc->silent = silent;
}

void vplc_set_quiet_after(Vplc* vplc, int count)
{
    vplc->quiet_after = count;
}

void vplc_set_refuse_large_open(Vplc* vplc, bool refuse)
{
    vplc->refuse_large_open = refuse;
}

void vplc_set_connection_limit(Vplc* vplc, int limit)
{
    vplc->connection_limit = limit;
}

void vplc_set_old_firmware(Vplc* vplc, bool old)
{
    vplc->old_firmware = old;
}

void vplc_set_no_change_markers(Vplc* vplc, bool none)
{
    vplc->no_change_markers = none;
}

void vplc_set_odd_marker_count(Vplc* vplc, bool odd)
{
    vplc->odd_marker_count = odd;
}

void vplc_set_locked(Vplc* vplc, bool locked)
{
    vplc->locked = locked;
}

void vplc_set_stuck_markers(Vplc* vplc, bool stuck)
{
    vplc->stuck_markers = stuck;
}

void vplc_set_status_word(Vplc* vplc, unsigned word)
{
    vplc->status_word = word;
}

void vplc_set_crossed_tags(Vplc* vplc, int tag, int other)
{
    vplc->crossed[0] = tag;
    vplc->crossed[1] = other;
}

void vplc_set_no_definition(Vplc* vplc, int type, bool none)
{
    VplcStructureType* structure = structure_type(vplc, type);
    if (structure != nullptr)
    {
        structure->no_definition = none;
    }
}

void vplc_set_wrong_definition(Vplc* vplc, int type, bool wrong)
{
    VplcStructureType* structure = structure_type(vplc, type);
    if (structure != nullptr)
    {
        structure->wrong_definition = wrong;
    }
}

void vplc_drop_clients(Vplc* vplc)
{
    for (const VplcClient& client : vplc->clients)
    {
        net_close(client.sock);
    }
    vplc->clients.clear();
}

// ---------------------------------------------------------------------------
//  Bytes in and out. Little-endian.
// ---------------------------------------------------------------------------

static int left(const VplcReader& reader)
{
    return reader.len - reader.at;
}

static unsigned take(VplcReader& reader, int size)
{
    if (!reader.ok || left(reader) < size)
    {
        reader.ok = false;
        return 0;
    }
    unsigned value = 0;
    for (int i = 0; i < size; i++)
    {
        value |= (unsigned)reader.data[reader.at + i] << (8 * i);
    }
    reader.at += size;
    return value;
}

static VplcReader take_part(VplcReader& reader, int len)
{
    if (!reader.ok || len < 0 || left(reader) < len)
    {
        reader.ok = false;
        return VplcReader{ reader.data, 0, 0, false };
    }
    VplcReader part = { reader.data + reader.at, len, 0, true };
    reader.at += len;
    return part;
}

static void put(Bytes& out, unsigned value, int size)
{
    for (int i = 0; i < size; i++)
    {
        out.push_back((unsigned char)(value >> (8 * i)));
    }
}

static void put_at(Bytes& out, size_t at, unsigned value, int size)
{
    for (int i = 0; i < size; i++)
    {
        out[at + (size_t)i] = (unsigned char)(value >> (8 * i));
    }
}

static uint64_t load(const unsigned char* data, int size)
{
    uint64_t value = 0;
    for (int i = 0; i < size; i++)
    {
        value |= (uint64_t)data[i] << (8 * i);
    }
    return value;
}

static void store(unsigned char* data, int size, uint64_t value)
{
    for (int i = 0; i < size; i++)
    {
        data[i] = (unsigned char)(value >> (8 * i));
    }
}

// ---------------------------------------------------------------------------
//  Types. [PM020, Understanding Structure Boundaries and Member Order]
// ---------------------------------------------------------------------------

static const VplcAtomicType* atomic_type(int type)
{
    for (const VplcAtomicType& atomic : ATOMIC_TYPES)
    {
        if (atomic.type == type)
        {
            return &atomic;
        }
    }
    return nullptr;
}

static const VplcStructureType* structure_type(const Vplc* vplc, int type)
{
    int index = type == VPLC_STRING ? STRING_TYPE : type - FIRST_TYPE;
    return index >= 0 && index < (int)vplc->types.size() ? &vplc->types[index] : nullptr;
}

static VplcStructureType* structure_type(Vplc* vplc, int type)
{
    return (VplcStructureType*)structure_type((const Vplc*)vplc, type);
}

static bool is_type(const Vplc* vplc, int type)
{
    return atomic_type(type) != nullptr || structure_type(vplc, type) != nullptr;
}

static int type_size(const Vplc* vplc, int type)
{
    const VplcAtomicType* atomic = atomic_type(type);
    const VplcStructureType* structure = structure_type(vplc, type);
    return atomic != nullptr ? atomic->size : structure != nullptr ? structure->size : 0;
}

static int type_align(const Vplc* vplc, int type)
{
    const VplcAtomicType* atomic = atomic_type(type);
    const VplcStructureType* structure = structure_type(vplc, type);
    return atomic != nullptr ? atomic->size : structure != nullptr ? structure->align : 1;
}

// The type as a symbol and a template write it, without array dimensions.
static unsigned type_word(const Vplc* vplc, int type)
{
    const VplcAtomicType* atomic = atomic_type(type);
    const VplcStructureType* structure = structure_type(vplc, type);
    return atomic != nullptr      ? atomic->code
           : structure != nullptr ? SYMBOL_STRUCTURE | structure->instance
                                  : 0;
}

static bool type_in_use(const Vplc* vplc, int type)
{
    for (const VplcStructureType& structure : vplc->types)
    {
        for (const VplcMember& member : structure.members)
        {
            if (member.type == type)
            {
                return true;
            }
        }
    }
    for (const VplcTag& tag : vplc->tags)
    {
        if (!tag.removed && tag.type == type)
        {
            return true;
        }
    }
    return false;
}

// Puts a member at the end, and a host in front of a BOOL that finds no room in the last one.
// False when the structure would get too large; it is then half changed.
static bool append_member(Vplc* vplc, VplcStructureType& structure, const char* name,
                          int member_type, int count)
{
    if (member_type == TAG_BOOL)
    {
        int bit = 0;
        if (!structure.members.empty() && structure.members.back().type == TAG_BOOL)
        {
            bit = (structure.members.back().bit + 1) % 8;
        }
        if (bit == 0)
        {
            VplcMember host = {};
            host.name = HOST_PREFIX + structure.name.substr(0, 10) +
                        std::to_string(structure.members.size());
            host.type = VPLC_SINT;
            host.hidden = true;
            structure.members.push_back(host);
        }
        VplcMember member = {};
        member.name = name;
        member.type = TAG_BOOL;
        member.bit = bit;
        structure.members.push_back(member);
    }
    else
    {
        VplcMember member = {};
        member.name = name;
        member.type = member_type;
        member.count = count > 1 ? count : 0;
        structure.members.push_back(member);
    }

    int64_t size = 0;
    for (const VplcMember& member : structure.members)
    {
        size += 8 + (int64_t)type_size(vplc, member.type) * std::max(member.count, 1);
    }
    return size <= MAX_TYPE_BYTES;
}

// Gives every member its place. Arrays and structures begin on 32 bits at least, and so does
// whatever comes after a structure; one with 64-bit members is rounded up to 64.
static void lay_out(Vplc* vplc, VplcStructureType& structure)
{
    int at = 0;
    int align = 4;
    int host_at = 0;
    Bytes encoded;
    for (VplcMember& member : structure.members)
    {
        if (member.type == TAG_BOOL)
        {
            member.offset = host_at;
        }
        else
        {
            int member_align = type_align(vplc, member.type);
            if (member.count > 0)
            {
                member_align = std::max(member_align, 4);
            }
            at = (at + member_align - 1) / member_align * member_align;
            member.offset = at;
            host_at = at;
            at += type_size(vplc, member.type) * std::max(member.count, 1);
            align = std::max(align, member_align);
        }
        const VplcStructureType* held = structure_type(vplc, member.type);
        put(encoded, held != nullptr ? held->handle : type_word(vplc, member.type), 2);
        put(encoded, (unsigned)(member.count > 0 ? member.count : member.bit), 2);
    }
    structure.align = align;
    structure.size = (at + align - 1) / align * align;

    // Ours, not Rockwell's sum; a client is to take it as it comes.
    unsigned sum = 0xFFFF;
    for (unsigned char byte : encoded)
    {
        sum ^= byte;
        for (int i = 0; i < 8; i++)
        {
            sum = (sum & 1) != 0 ? (sum >> 1) ^ 0xA001 : sum >> 1;
        }
    }
    structure.handle = sum;
}

static const VplcMember* find_member(const VplcStructureType& structure, const std::string& name)
{
    for (const VplcMember& member : structure.members)
    {
        if (!member.hidden && member.name.size() == name.size() && lower_case(member.name) == name)
        {
            return &member;
        }
    }
    return nullptr;
}

// What Read Template returns: eight bytes a member, the type's name, the members' names.
static Bytes template_data(const Vplc* vplc, const VplcStructureType& structure)
{
    Bytes out;
    int swapped[2] = { -1, -1 }; // members that are given each other's place
    for (size_t i = 0; i < structure.members.size() && structure.wrong_definition; i++)
    {
        const VplcMember& member = structure.members[i];
        if (member.hidden || member.type == TAG_BOOL || member.count > 0 || swapped[1] >= 0)
        {
            continue;
        }
        if (swapped[0] < 0)
        {
            swapped[0] = (int)i;
        }
        else if (structure.members[swapped[0]].type == member.type)
        {
            swapped[1] = (int)i;
        }
    }
    for (size_t i = 0; i < structure.members.size(); i++)
    {
        const VplcMember& member = structure.members[i];
        int from = swapped[1] < 0         ? (int)i
                   : (int)i == swapped[0] ? swapped[1]
                   : (int)i == swapped[1] ? swapped[0]
                                          : (int)i;
        put(out, (unsigned)(member.count > 0 ? member.count : member.bit), 2);
        put(out, type_word(vplc, member.type) | (member.count > 0 ? SYMBOL_ONE_DIMENSION : 0), 2);
        put(out, (unsigned)structure.members[from].offset, 4);
    }
    // A UDT's name is followed by ";n" and more that means nothing to a client; a predefined one's
    // is not.
    std::string names = structure.name;
    names += structure.instance > LAST_TEMPLATE ? "" : ";nEBECEAHA";
    names += '\0';
    for (const VplcMember& member : structure.members)
    {
        names += member.name;
        names += '\0';
    }
    out.insert(out.end(), names.begin(), names.end());
    while ((out.size() + TEMPLATE_OVERHEAD) % 4 != 0)
    {
        out.push_back(0);
    }
    return out;
}

static const VplcStructureType* find_template(const Vplc* vplc, unsigned instance)
{
    for (const VplcStructureType& structure : vplc->types)
    {
        if (structure.instance == instance)
        {
            return &structure;
        }
    }
    return nullptr;
}

// A number nobody has, in no particular order, as on a real processor. 0 when there is none left.
static unsigned free_template(const Vplc* vplc)
{
    constexpr unsigned STEP = 0x2F5;
    unsigned range = LAST_TEMPLATE - FIRST_TEMPLATE + 1;
    for (unsigned i = 0; i < range; i++)
    {
        unsigned instance = FIRST_TEMPLATE + ((unsigned)vplc->types.size() + i) * STEP % range;
        if (find_template(vplc, instance) == nullptr)
        {
            return instance;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  Names.
// ---------------------------------------------------------------------------

static std::string lower_case(const std::string& text)
{
    std::string lower = text;
    for (char& c : lower)
    {
        c = (char)tolower((unsigned char)c);
    }
    return lower;
}

// Letters, digits and underscores between single dots, "Program:" in front, and [n] inside.
static bool is_name(const char* name)
{
    if (name == nullptr || name[0] == 0 || strlen(name) >= MAX_NAME)
    {
        return false;
    }
    int component = 0;
    for (const char* c = name; *c; c++)
    {
        if (*c == '.')
        {
            if (component == 0)
            {
                return false;
            }
            component = 0;
            continue;
        }
        if (!isalnum((unsigned char)*c) && strchr("_:[],", *c) == nullptr)
        {
            return false;
        }
        component++;
        if (component > MAX_COMPONENT)
        {
            return false;
        }
    }
    return component > 0;
}

// One word, for a type or a member.
static bool is_simple_name(const char* name)
{
    if (name == nullptr || strlen(name) > MAX_MEMBER_NAME ||
        (!isalpha((unsigned char)name[0]) && name[0] != '_'))
    {
        return false;
    }
    for (const char* c = name; *c; c++)
    {
        if (!isalnum((unsigned char)*c) && *c != '_')
        {
            return false;
        }
    }
    return true;
}

static void add_symbol(Vplc* vplc, const std::string& tag_name, int tag)
{
    VplcSymbol symbol = {};
    symbol.name = tag_name;
    symbol.tag = tag;
    symbol.array = vplc->tags[tag].count > 1;

    size_t dot = tag_name.find('.');
    if (dot != std::string::npos)
    {
        // A structure, listed once however many members it has. An array of them is one tag too.
        std::string root = tag_name.substr(0, dot);
        size_t bracket = root.find('[');
        symbol.array = bracket != std::string::npos;
        symbol.name = root.substr(0, bracket);
        symbol.tag = -1;
        symbol.type = SYMBOL_STRUCTURE | NO_TEMPLATE;
        if (lower_case(symbol.name).rfind("program:", 0) == 0)
        {
            symbol.type = SYMBOL_PROGRAM;
        }
    }
    std::string key = lower_case(symbol.name);
    if (vplc->symbol_by_name.count(key) == 0)
    {
        if (!vplc->free_instances.empty())
        {
            symbol.instance = vplc->free_instances.back();
            vplc->free_instances.pop_back();
        }
        else
        {
            vplc->last_instance += 1 + (unsigned)vplc->symbols.size() % 2; // there are always gaps
            symbol.instance = vplc->last_instance;
        }
        vplc->symbol_by_name[key] = (int)vplc->symbols.size();
        vplc->symbol_by_instance[symbol.instance] = (int)vplc->symbols.size();
        vplc->symbols.push_back(symbol);
    }
}

// Every symbol gets the number of the next one of its own type, and a template that of the next,
// so an old number still reads something, and something that looks right.
static void rotate_instances(Vplc* vplc)
{
    std::map<unsigned, std::vector<int>> by_type;
    std::vector<int> alone;
    for (const auto& entry : vplc->symbol_by_instance)
    {
        const VplcSymbol& symbol = vplc->symbols[entry.second];
        int type = symbol.tag >= 0 ? vplc->tags[symbol.tag].type : -1;
        by_type[(unsigned)(type + 1) * 2 + (symbol.array ? 1 : 0)].push_back(entry.second);
    }
    std::vector<std::vector<int>> groups;
    for (const auto& entry : by_type)
    {
        if (entry.second.size() > 1)
        {
            groups.push_back(entry.second);
        }
        else
        {
            alone.push_back(entry.second[0]);
        }
    }
    groups.push_back(alone);
    vplc->symbol_by_instance.clear();
    for (const std::vector<int>& group : groups)
    {
        unsigned first = group.empty() ? 0 : vplc->symbols[group[0]].instance;
        if (group.size() == 1)
        {
            first = ++vplc->last_instance;
        }
        for (size_t i = 0; i < group.size(); i++)
        {
            unsigned next = i + 1 < group.size() ? vplc->symbols[group[i + 1]].instance : first;
            vplc->symbols[group[i]].instance = next;
            vplc->symbol_by_instance[next] = group[i];
        }
    }

    // types[0] is STRING, which keeps its number.
    if (vplc->types.size() == 2)
    {
        vplc->types[1].instance = free_template(vplc);
    }
    else if (vplc->types.size() > 2)
    {
        unsigned first = vplc->types[1].instance;
        for (size_t i = 1; i + 1 < vplc->types.size(); i++)
        {
            vplc->types[i].instance = vplc->types[i + 1].instance;
        }
        vplc->types.back().instance = first;
    }
}

// ---------------------------------------------------------------------------
//  Paths to places.
// ---------------------------------------------------------------------------

// "Line[2].Flags[37]" into its steps.
static bool split_path(const char* path, std::vector<VplcStep>& steps)
{
    if (!is_name(path))
    {
        return false;
    }
    const char* c = path;
    while (*c)
    {
        if (*c == '.')
        {
            c++;
        }
        else if (*c == '[' || *c == ',')
        {
            c++;
            int digits = 0;
            unsigned index = 0;
            while (isdigit((unsigned char)*c) && digits < 9)
            {
                index = index * 10 + (unsigned)(*c - '0');
                c++;
                digits++;
            }
            if (digits == 0 || (*c != ']' && *c != ','))
            {
                return false;
            }
            steps.push_back(VplcStep{ std::string(), index });
            c += *c == ']' ? 1 : 0;
        }
        else
        {
            size_t len = strcspn(c, ".[,]");
            if (len == 0)
            {
                return false; // a bracket closed that was never opened
            }
            steps.push_back(VplcStep{ lower_case(std::string(c, len)), 0 });
            c += len;
        }
    }
    return true;
}

static VplcPlace nowhere(unsigned status)
{
    VplcPlace place = {};
    place.status = status;
    place.tag = -1;
    place.type = -1;
    place.bit = -1;
    return place;
}

// A tag's name may itself hold dots and indexes ("Line[2].Run"), so the longest name that is a tag
// wins; what is left is a way into it.
static VplcPlace find_place(const Vplc* vplc, const std::vector<VplcStep>& steps)
{
    if (steps.empty() || steps[0].name.empty())
    {
        return nowhere(PATH_SEGMENT_ERROR);
    }
    std::string name;
    std::vector<size_t> ends;  // of each name in it
    std::vector<size_t> nexts; // the step after that name
    for (size_t i = 0; i < steps.size();)
    {
        name += i > 0 ? "." : "";
        name += steps[i].name;
        i++;
        ends.push_back(name.size());
        nexts.push_back(i);
        bool first = true;
        while (i < steps.size() && steps[i].name.empty())
        {
            name += first ? "[" : ",";
            name += std::to_string(steps[i].index);
            first = false;
            i++;
        }
        name += first ? "" : "]";
    }
    for (size_t k = ends.size(); k-- > 0;)
    {
        name.resize(ends[k]);
        auto found = vplc->tag_by_name.find(name);
        if (found != vplc->tag_by_name.end())
        {
            return walk(vplc, found->second, steps, nexts[k]);
        }
    }
    return nowhere(PATH_SEGMENT_ERROR);
}

// A symbol by its number, and the way on from it.
static VplcPlace find_from_symbol(const Vplc* vplc, const VplcTarget& target)
{
    auto found = vplc->symbol_by_instance.find(target.instance);
    if (found == vplc->symbol_by_instance.end() || vplc->old_firmware)
    {
        return nowhere(PATH_UNKNOWN);
    }
    const VplcSymbol& symbol = vplc->symbols[found->second];
    if (symbol.tag >= 0)
    {
        int tag = symbol.tag == vplc->crossed[0]   ? vplc->crossed[1]
                  : symbol.tag == vplc->crossed[1] ? vplc->crossed[0]
                                                   : symbol.tag;
        return walk(vplc, tag, target.steps, 0);
    }
    std::vector<VplcStep> steps = { VplcStep{ lower_case(symbol.name), 0 } };
    steps.insert(steps.end(), target.steps.begin(), target.steps.end());
    return find_place(vplc, steps);
}

static VplcPlace walk(const Vplc* vplc, int tag, const std::vector<VplcStep>& steps, size_t at)
{
    VplcPlace place = {};
    place.tag = tag;
    place.type = vplc->tags[tag].type;
    place.count = vplc->tags[tag].count;
    place.bit = -1;
    bool array = place.count > 1;
    const int* dimensions = vplc->tags[tag].dimensions;
    if (dimensions[1] != 0 && at < steps.size() && steps[at].name.empty())
    {
        int element = 0;
        for (int d = 0; d < 3 && dimensions[d] != 0; d++, at++)
        {
            if (at >= steps.size() || !steps[at].name.empty() ||
                steps[at].index >= (unsigned)dimensions[d])
            {
                return nowhere(PATH_UNKNOWN);
            }
            element = element * dimensions[d] + (int)steps[at].index;
        }
        place.offset = (int64_t)element * type_size(vplc, place.type);
        place.count -= element;
        place.indexed = true;
    }
    for (; at < steps.size(); at++)
    {
        const VplcStep& step = steps[at];
        if (step.name.empty())
        {
            if (place.indexed || place.bit >= 0 || step.index >= (unsigned)place.count)
            {
                return nowhere(PATH_UNKNOWN);
            }
            place.offset += (int64_t)step.index * type_size(vplc, place.type);
            place.count -= (int)step.index;
            place.indexed = true;
            continue;
        }
        const VplcStructureType* structure = structure_type(vplc, place.type);
        const VplcMember* member =
            structure != nullptr ? find_member(*structure, step.name) : nullptr;
        if (member == nullptr || (array && !place.indexed))
        {
            return nowhere(PATH_SEGMENT_ERROR);
        }
        place.type = member->type;
        place.offset += member->offset;
        place.count = std::max(member->count, 1);
        place.indexed = false;
        place.bit = member->type == TAG_BOOL ? member->bit : -1;
        array = member->count > 0;
    }
    return place;
}

// For the program's own paths: an element of a DWORD is a BOOL, counted as Studio counts them.
static VplcPlace find_for_program(const Vplc* vplc, const char* path)
{
    std::vector<VplcStep> steps;
    if (!split_path(path, steps))
    {
        return nowhere(PATH_SEGMENT_ERROR);
    }
    VplcPlace place = find_place(vplc, steps);
    if (!steps.empty() && steps.back().name.empty())
    {
        unsigned index = steps.back().index;
        std::vector<VplcStep> array(steps.begin(), steps.end() - 1);
        VplcPlace whole = find_place(vplc, array);
        if (whole.status == OK && whole.type == VPLC_DWORD && !whole.indexed)
        {
            steps.back().index = index / 32;
            place = find_place(vplc, steps);
            place.bit = place.status == OK ? (int)(index % 32) : -1;
        }
    }
    return place;
}

// Any structure with a DINT LEN and SINTs in DATA is a string, as in Studio.
static bool find_text(const Vplc* vplc, const VplcPlace& place, int64_t& length_at,
                      int64_t& data_at, int& capacity)
{
    const VplcStructureType* structure = structure_type(vplc, place.type);
    const VplcMember* length = structure != nullptr ? find_member(*structure, "len") : nullptr;
    const VplcMember* data = structure != nullptr ? find_member(*structure, "data") : nullptr;
    if (length == nullptr || data == nullptr || length->type != TAG_DINT || length->count != 0 ||
        data->type != VPLC_SINT)
    {
        return false;
    }
    length_at = place.offset + length->offset;
    data_at = place.offset + data->offset;
    capacity = std::max(data->count, 1);
    return true;
}

// ---------------------------------------------------------------------------
//  Sockets.
// ---------------------------------------------------------------------------

static void accept_clients(Vplc* vplc)
{
    int sock = net_accept(vplc->listener);
    while (sock >= 0)
    {
        if ((int)vplc->clients.size() >= MAX_CLIENTS)
        {
            net_close(sock);
        }
        else
        {
            VplcClient client = {};
            client.id = ++vplc->last_client_id;
            client.sock = sock;
            vplc->clients.push_back(client);
        }
        sock = net_accept(vplc->listener);
    }
}

static void tick_client(Vplc* vplc, VplcClient& client)
{
    // A client that does not take its answers gets no more of them.
    for (int i = 0; i < FRAMES_PER_TICK && flush(client) && !client.closing; i++)
    {
        int have = (int)client.received.size();
        int want = HEADER_SIZE;
        if (have >= HEADER_SIZE)
        {
            want += client.received[2] | (client.received[3] << 8);
        }
        if (want > MAX_FRAME)
        {
            client.closing = true;
            return;
        }
        if (have < want)
        {
            unsigned char chunk[MAX_FRAME];
            int got = net_recv(client.sock, chunk, want - have);
            if (got <= 0)
            {
                client.closing = got < 0;
                return;
            }
            client.received.insert(client.received.end(), chunk, chunk + got);
            i--; // not a whole frame yet
            continue;
        }

        Bytes frame;
        frame.swap(client.received);
        answer_frame(vplc, client, VplcReader{ frame.data(), (int)frame.size(), 0, true });
    }
}

// True when nothing is left to send.
static bool flush(VplcClient& client)
{
    while (!client.unsent.empty())
    {
        int sent = send((SOCKET)client.sock, (const char*)client.unsent.data(),
                        (int)client.unsent.size(), 0);
        if (sent <= 0)
        {
            client.closing = sent == 0 || WSAGetLastError() != WSAEWOULDBLOCK;
            return false;
        }
        client.unsent.erase(client.unsent.begin(), client.unsent.begin() + sent);
    }
    return true;
}

static void tick_udp(Vplc* vplc)
{
    for (int i = 0; i < DATAGRAMS_PER_TICK; i++)
    {
        unsigned char data[HEADER_SIZE];
        sockaddr_in from = {};
        int from_len = (int)sizeof(from);
        int got =
            recvfrom(vplc->udp, (char*)data, (int)sizeof(data), 0, (sockaddr*)&from, &from_len);
        if (got < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
        {
            return;
        }
        VplcReader reader = { data, std::max(got, 0), 0, true };
        unsigned command = take(reader, 2);
        if (got != HEADER_SIZE || command != ENCAP_LIST_IDENTITY || vplc->silent)
        {
            continue;
        }
        Bytes body;
        Bytes reply;
        put_list_identity(vplc, body);
        put_header(reply, command, 0, OK, data + 12, (int)body.size());
        reply.insert(reply.end(), body.begin(), body.end());
        sendto(vplc->udp, (const char*)reply.data(), (int)reply.size(), 0, (sockaddr*)&from,
               from_len);
    }
}

static void expire_connections(Vplc* vplc)
{
    int64_t now = plc_monotonic_ms();
    for (size_t i = vplc->connections.size(); i-- > 0;)
    {
        if (now - vplc->connections[i].used_ms > vplc->connections[i].timeout_ms)
        {
            vplc->connections.erase(vplc->connections.begin() + (ptrdiff_t)i);
        }
    }
}

// ---------------------------------------------------------------------------
//  Encapsulation. [proto 2]
// ---------------------------------------------------------------------------

static void put_header(Bytes& out, unsigned command, unsigned session, unsigned status,
                       const unsigned char* context, int len)
{
    put(out, command, 2);
    put(out, (unsigned)len, 2);
    put(out, session, 4);
    put(out, status, 4);
    out.insert(out.end(), context, context + 8); // comes back as it was sent
    put(out, 0, 4);
}

static void send_frame(VplcClient& client, unsigned command, unsigned status,
                       const unsigned char* context, const Bytes& data)
{
    put_header(client.unsent, command, client.session, status, context, (int)data.size());
    client.unsent.insert(client.unsent.end(), data.begin(), data.end());
    flush(client);
}

static void answer_frame(Vplc* vplc, VplcClient& client, VplcReader frame)
{
    unsigned command = take(frame, 2);
    take(frame, 2); // the length, which got us this many bytes
    unsigned session = take(frame, 4);
    take(frame, 4);
    const unsigned char* context = frame.data + frame.at;
    take_part(frame, 8);
    take(frame, 4);
    VplcReader body = take_part(frame, left(frame));

    vplc->requests++;
    if (vplc->silent || command == ENCAP_NOP)
    {
        return;
    }

    Bytes reply;
    switch (command)
    {
        case ENCAP_LIST_IDENTITY:
            put_list_identity(vplc, reply);
            send_frame(client, command, OK, context, reply);
            return;

        case ENCAP_REGISTER:
        {
            unsigned version = take(body, 2);
            take(body, 2);
            unsigned status = !body.ok ? ENCAP_MALFORMED : version != 1 ? ENCAP_BAD_VERSION : OK;
            if (status == OK)
            {
                client.session = ++vplc->last_session;
            }
            put(reply, 1, 2);
            put(reply, 0, 2);
            send_frame(client, command, status, context, reply);
            return;
        }

        case ENCAP_UNREGISTER:
            client.closing = true;
            return;

        case ENCAP_SEND_RR_DATA:
        case ENCAP_SEND_UNIT_DATA:
        {
            if (client.session == 0 || session != client.session)
            {
                send_frame(client, command, ENCAP_BAD_SESSION, context, reply);
                return;
            }
            bool connected = command == ENCAP_SEND_UNIT_DATA;
            client.requests += connected && client.requests < INT32_MAX ? 1 : 0;
            if (vplc->quiet_after > 0 && client.requests > vplc->quiet_after)
            {
                return;
            }
            if (answer_packet(vplc, client, body, connected, reply))
            {
                send_frame(client, command, OK, context, reply);
            }
            else if (!connected)
            {
                send_frame(client, command, ENCAP_MALFORMED, context, Bytes());
            }
            return; // a connected packet that makes no sense is dropped without a word
        }
    }
    send_frame(client, command, ENCAP_BAD_COMMAND, context, reply);
}

static unsigned identity_status(const Vplc* vplc)
{
    if (vplc->status_word != 0)
    {
        return vplc->status_word;
    }
    switch (vplc->mode)
    {
        case VplcMode::RUN:
            return STATUS_RUN;
        case VplcMode::PROGRAM:
            return STATUS_PROGRAM;
        case VplcMode::FAULTED:
            return STATUS_FAULTED;
    }
    return STATUS_RUN;
}

static void put_identity(const Vplc* vplc, Bytes& out)
{
    constexpr unsigned IDENTITY_ATTRIBUTES = 7;
    for (unsigned attribute = 1; attribute <= IDENTITY_ATTRIBUTES; attribute++)
    {
        put_identity_attribute(vplc, attribute, out);
    }
}

// [proto 13.1] False for one there is not.
static bool put_identity_attribute(const Vplc* vplc, unsigned attribute, Bytes& out)
{
    size_t name_len = strlen(IDENTITY_NAME);
    switch (attribute)
    {
        case 1:
            put(out, IDENTITY_VENDOR, 2);
            return true;
        case 2:
            put(out, IDENTITY_TYPE, 2);
            return true;
        case 3:
            put(out, IDENTITY_PRODUCT, 2);
            return true;
        case 4:
            put(out, vplc->old_firmware ? IDENTITY_OLD_MAJOR : IDENTITY_MAJOR, 1);
            put(out, IDENTITY_MINOR, 1);
            return true;
        case 5:
            put(out, identity_status(vplc), 2);
            return true;
        case 6:
            put(out, IDENTITY_SERIAL, 4);
            return true;
        case 7:
            put(out, (unsigned)name_len, 1);
            out.insert(out.end(), IDENTITY_NAME, IDENTITY_NAME + name_len);
            return true;
    }
    return false;
}

// [proto 13.2] The address inside is the one big-endian thing here.
static void put_list_identity(const Vplc* vplc, Bytes& out)
{
    put(out, 1, 2);
    put(out, ITEM_IDENTITY, 2);
    size_t len_at = out.size();
    put(out, 0, 2);
    size_t start = out.size();
    put(out, 1, 2); // encapsulation version
    put(out, htons(AF_INET), 2);
    put(out, htons(ENIP_PORT), 2);
    put(out, vplc->ip.s_addr, 4);
    put(out, 0, 4);
    put(out, 0, 4);
    put_identity(vplc, out);
    put(out, IDENTITY_STATE, 1);
    put_at(out, len_at, (unsigned)(out.size() - start), 2);
}

// The items of a SendRRData or SendUnitData, and the same wrapping around the answer [proto 2.6].
// False when there is nothing to answer.
static bool answer_packet(Vplc* vplc, VplcClient& client, VplcReader body, bool connected,
                          Bytes& out)
{
    take(body, 4);
    take(body, 2);
    if (take(body, 2) != 2)
    {
        return false;
    }
    unsigned address_type = take(body, 2);
    VplcReader address_item = take_part(body, (int)take(body, 2));
    unsigned data_type = take(body, 2);
    VplcReader request = take_part(body, (int)take(body, 2));
    if (!body.ok)
    {
        return false;
    }

    VplcConnection* connection = nullptr;
    unsigned sequence = 0;
    if (connected)
    {
        unsigned id = take(address_item, 4);
        sequence = take(request, 2);
        for (VplcConnection& candidate : vplc->connections)
        {
            if (candidate.id_ot == id && candidate.owner == client.id)
            {
                connection = &candidate;
            }
        }
        if (address_type != ITEM_CONNECTED_ADDRESS || data_type != ITEM_CONNECTED_DATA ||
            !address_item.ok || !request.ok || connection == nullptr ||
            request.len > connection->size)
        {
            return false;
        }
        connection->used_ms = plc_monotonic_ms();
    }
    else if (address_type != ITEM_NULL || data_type != ITEM_UNCONNECTED_DATA)
    {
        return false;
    }

    put(out, 0, 4);
    put(out, 0, 2);
    put(out, 2, 2);
    Bytes answer;
    if (connected)
    {
        answer_request(vplc, take_part(request, left(request)), connection->size - 2, false,
                       answer);
        put(out, ITEM_CONNECTED_ADDRESS, 2);
        put(out, 4, 2);
        put(out, connection->id_to, 4);
        put(out, ITEM_CONNECTED_DATA, 2);
        put(out, (unsigned)answer.size() + 2, 2);
        put(out, sequence, 2);
    }
    else
    {
        answer_unconnected(vplc, client, request, answer);
        put(out, ITEM_NULL, 2);
        put(out, 0, 2);
        put(out, ITEM_UNCONNECTED_DATA, 2);
        put(out, (unsigned)answer.size(), 2);
    }
    out.insert(out.end(), answer.begin(), answer.end());
    return true;
}

// ---------------------------------------------------------------------------
//  CIP. [proto 3]
// ---------------------------------------------------------------------------

// extended is -1 when there is none.
static void put_status(Bytes& out, unsigned service, unsigned status, int extended)
{
    put(out, service | 0x80, 1);
    put(out, 0, 1);
    put(out, status, 1);
    put(out, extended >= 0 ? 1 : 0, 1);
    if (extended >= 0)
    {
        put(out, (unsigned)extended, 2);
    }
}

// Symbols, element numbers, and a class and instance in front [proto 5].
static VplcTarget take_path(VplcReader path)
{
    VplcTarget target = {};
    while (path.ok && left(path) > 0)
    {
        unsigned segment = take(path, 1);
        if (segment == 0x91)
        {
            int len = (int)take(path, 1);
            VplcReader text = take_part(path, len);
            if (len % 2 != 0)
            {
                take(path, 1);
            }
            if (len == 0)
            {
                return target; // not valid
            }
            target.steps.push_back(
                VplcStep{ lower_case(std::string((const char*)text.data, (size_t)text.len)), 0 });
            continue;
        }

        unsigned kind = segment & 0xFC;
        int size = (segment & 3) == 0 ? 1 : (segment & 3) == 1 ? 2 : 4;
        if ((segment & 3) == 3 || (kind != 0x20 && kind != 0x24 && kind != 0x28))
        {
            return target;
        }
        if (size > 1)
        {
            take(path, 1); // pad
        }
        unsigned value = take(path, size);
        if (kind == 0x28)
        {
            target.steps.push_back(VplcStep{ std::string(), value });
            continue;
        }
        bool in_program =
            target.steps.size() == 1 && target.steps[0].name.rfind("program:", 0) == 0;
        if (!target.steps.empty() && !in_program)
        {
            return target; // an object inside a tag
        }
        target.has_object = true;
        if (kind == 0x20)
        {
            target.object_class = value;
        }
        else
        {
            target.instance = value;
        }
    }
    target.valid = path.ok && (target.has_object || !target.steps.empty());
    return target;
}

static void answer_unconnected(Vplc* vplc, VplcClient& client, VplcReader request, Bytes& out)
{
    VplcReader whole = request;
    unsigned service = take(request, 1);
    VplcTarget target = take_path(take_part(request, (int)take(request, 1) * 2));
    if (!request.ok || !target.valid || target.object_class != CLASS_CONNECTION_MANAGER)
    {
        answer_request(vplc, whole, UNCONNECTED_ROOM, false, out);
        return;
    }
    switch (service)
    {
        case FORWARD_OPEN:
        case LARGE_FORWARD_OPEN:
            forward_open(vplc, client, service, request, out);
            return;
        case FORWARD_CLOSE:
            forward_close(vplc, request, out);
            return;
    }
    put_status(out, service, SERVICE_NOT_SUPPORTED, -1);
}

// Everything a Message Router passes on. room is the largest answer that fits the connection.
static void answer_request(Vplc* vplc, VplcReader request, int room, bool inside_multiple,
                           Bytes& out)
{
    unsigned service = take(request, 1);
    VplcTarget target = take_path(take_part(request, (int)take(request, 1) * 2));
    if (!request.ok || !target.valid)
    {
        put_status(out, service, PATH_SEGMENT_ERROR, -1);
        return;
    }

    bool tag_service =
        service == READ_TAG || service == READ_TAG_FRAGMENTED || service == WRITE_TAG;
    bool by_instance = target.has_object && target.object_class == CLASS_SYMBOL;
    if (by_instance && tag_service && !target.steps.empty() &&
        target.steps[0].name.rfind("program:", 0) == 0)
    {
        put_status(out, service, PATH_SEGMENT_ERROR, -1);
        return;
    }
    if (target.has_object && !(by_instance && tag_service))
    {
        answer_object(vplc, service, target, request, room, inside_multiple, out);
        return;
    }
    if (!tag_service)
    {
        put_status(out, service, SERVICE_NOT_SUPPORTED, -1);
        return;
    }
    if (vplc->downloading)
    {
        put_status(out, service, PATH_UNKNOWN, -1);
        return;
    }
    VplcPlace place =
        by_instance ? find_from_symbol(vplc, target) : find_place(vplc, target.steps);
    if (place.status != OK)
    {
        put_status(out, service, place.status, -1);
    }
    else if (service == WRITE_TAG)
    {
        answer_write(vplc, place, request, out);
    }
    else
    {
        answer_read(vplc, place, service, request, room, out);
    }
}

static void answer_object(Vplc* vplc, unsigned service, const VplcTarget& target, VplcReader body,
                          int room, bool inside_multiple, Bytes& out)
{
    unsigned object_class = target.object_class;
    bool of_program = object_class == CLASS_SYMBOL || object_class == CLASS_TEMPLATE ||
                      object_class == CLASS_CHANGES;
    if (service == GET_INSTANCE_ATTRIBUTE_LIST && object_class == CLASS_SYMBOL &&
        !vplc->downloading && target.steps.size() == 1 &&
        target.steps[0].name.rfind("program:", 0) == 0)
    {
        answer_program_browse(vplc, target.steps[0].name, target.instance, body, room, out);
    }
    else if (!target.steps.empty())
    {
        put_status(out, service, PATH_SEGMENT_ERROR, -1);
    }
    else if (vplc->downloading && of_program)
    {
        put_status(out, service, PATH_UNKNOWN, -1);
    }
    else if (service == MULTIPLE_SERVICE && object_class == CLASS_MESSAGE_ROUTER &&
             !inside_multiple)
    {
        answer_multiple(vplc, body, room, out);
    }
    else if (service == GET_INSTANCE_ATTRIBUTE_LIST && object_class == CLASS_SYMBOL)
    {
        answer_browse(vplc, target.instance, body, room, out);
    }
    else if (service == READ_TAG && object_class == CLASS_TEMPLATE)
    {
        answer_read_template(vplc, target.instance, body, room, out);
    }
    else if (service == GET_ATTRIBUTE_LIST && object_class == CLASS_CHANGES && vplc->locked)
    {
        put_status(out, service, STATE_CONFLICT, -1);
    }
    else if (service == GET_ATTRIBUTE_LIST &&
             (object_class == CLASS_SYMBOL || object_class == CLASS_TEMPLATE ||
              object_class == CLASS_IDENTITY ||
              (object_class == CLASS_CHANGES && !vplc->no_change_markers)))
    {
        answer_attribute_list(vplc, target, body, out);
    }
    else if (service == GET_ATTRIBUTES_ALL && object_class == CLASS_IDENTITY)
    {
        put_status(out, service, OK, -1);
        put_identity(vplc, out);
    }
    else
    {
        put_status(out, service, SERVICE_NOT_SUPPORTED, -1);
    }
}

// Count, then for each attribute its number, its own status and its value [PM020, step 3].
static void answer_attribute_list(const Vplc* vplc, const VplcTarget& target, VplcReader body,
                                  Bytes& out)
{
    constexpr int MOST_ATTRIBUTES = 32;
    bool there =
        target.object_class == CLASS_SYMBOL ? vplc->symbol_by_instance.count(target.instance) > 0
        : target.object_class == CLASS_TEMPLATE ? find_template(vplc, target.instance) != nullptr
                                                : target.instance == 1;
    if (!there)
    {
        put_status(out, GET_ATTRIBUTE_LIST, PATH_UNKNOWN, -1);
        return;
    }
    int count = (int)take(body, 2);
    if (!body.ok || count < 1 || count > MOST_ATTRIBUTES || left(body) < 2 * count)
    {
        put_status(out, GET_ATTRIBUTE_LIST, NOT_ENOUGH_DATA, -1);
        return;
    }
    put_status(out, GET_ATTRIBUTE_LIST, OK, -1);
    bool odd = vplc->odd_marker_count && target.object_class == CLASS_CHANGES;
    put(out, odd ? 2 : (unsigned)count, 2);
    for (int i = 0; i < count; i++)
    {
        unsigned attribute = take(body, 2);
        Bytes value;
        bool known = put_attribute(vplc, target, attribute, value);
        put(out, attribute, 2);
        put(out, known ? OK : ATTRIBUTE_NOT_SUPPORTED, 2);
        out.insert(out.end(), value.begin(), value.end());
        if (!known)
        {
            out[2] = ATTRIBUTE_LIST_ERROR;
        }
    }
}

// For an instance that is there. False for an attribute that is not.
static bool put_attribute(const Vplc* vplc, const VplcTarget& target, unsigned attribute,
                          Bytes& out)
{
    switch (target.object_class)
    {
        case CLASS_IDENTITY:
            return put_identity_attribute(vplc, attribute, out);

        case CLASS_SYMBOL:
        {
            auto found = vplc->symbol_by_instance.find(target.instance);
            return put_symbol_attribute(vplc, vplc->symbols[found->second], attribute, out);
        }

        case CLASS_TEMPLATE:
        {
            const VplcStructureType& structure = *find_template(vplc, target.instance);
            switch (attribute)
            {
                case 1:
                    put(out, structure.handle, 2);
                    return true;
                case 2:
                    put(out, (unsigned)structure.members.size(), 2);
                    return true;
                case 4:
                {
                    size_t bytes = template_data(vplc, structure).size() + TEMPLATE_OVERHEAD;
                    put(out, (unsigned)(bytes / 4), 4);
                    return true;
                }
                case 5:
                    put(out, (unsigned)structure.size, 4);
                    return true;
            }
            return false;
        }

        // What each marker follows is not documented. Here they differ, so that a client which
        // looks at only some of them is caught out.
        case CLASS_CHANGES:
        {
            unsigned moves = vplc->stuck_markers ? 0u : 1u;
            switch (attribute)
            {
                case 1:
                    put(out, 5, 2);
                    return true;
                case 2:
                    put(out, 1 + moves * vplc->download_changes, 2);
                    return true;
                case 3:
                    put(out, 0xC580B203 + moves * vplc->tag_changes * 0x01000193, 4);
                    return true;
                case 4:
                    put(out, 0xC580B203 + moves * vplc->download_changes * 0x01000193, 4);
                    return true;
                case 10:
                    put(out, 0xB847DEF8 + moves * vplc->type_changes * 0x01000193, 4);
                    return true;
            }
            return false;
        }
    }
    return false;
}

// Offset, byte count; eight bytes a member and the names come back [PM020, step 3].
static void answer_read_template(const Vplc* vplc, unsigned instance, VplcReader body, int room,
                                 Bytes& out)
{
    const VplcStructureType* structure = find_template(vplc, instance);
    int64_t offset = take(body, 4);
    int64_t count = take(body, 2);
    if (structure == nullptr)
    {
        put_status(out, READ_TAG, PATH_UNKNOWN, -1);
        return;
    }
    if (structure->no_definition)
    {
        put_status(out, READ_TAG, PRIVILEGE_VIOLATION, -1);
        return;
    }
    if (!body.ok)
    {
        put_status(out, READ_TAG, NOT_ENOUGH_DATA, -1);
        return;
    }
    Bytes data = template_data(vplc, *structure);
    if (count == 0 || offset + count > (int64_t)data.size())
    {
        put_status(out, READ_TAG, GENERAL_ERROR, EXT_PAST_END);
        return;
    }
    int64_t sent = std::min(count, (int64_t)room - 4);
    if (sent <= 0)
    {
        put_status(out, READ_TAG, REPLY_TOO_LARGE, -1);
        return;
    }
    put_status(out, READ_TAG, sent < count ? PARTIAL : OK, -1);
    out.insert(out.end(), data.begin() + (ptrdiff_t)offset,
               data.begin() + (ptrdiff_t)(offset + sent));
}

static void answer_multiple(Vplc* vplc, VplcReader body, int room, Bytes& out)
{
    int list_len = left(body);
    const unsigned char* list = body.data + body.at;
    int count = (int)take(body, 2);
    std::vector<int> offsets;
    for (int i = 0; i < count && body.ok; i++)
    {
        offsets.push_back((int)take(body, 2));
    }
    offsets.push_back(list_len);
    bool good = body.ok && count > 0;
    for (int i = 0; i < count && good; i++)
    {
        good = offsets[i] >= 2 + 2 * count && offsets[i] < offsets[i + 1] && offsets[i] < list_len;
    }
    int table = 2 + 2 * count;
    constexpr int SMALLEST_ANSWER = 6; // a status with its extended word
    if (!good || 4 + table + count * SMALLEST_ANSWER > room)
    {
        put_status(out, MULTIPLE_SERVICE, good ? REPLY_TOO_LARGE : NOT_ENOUGH_DATA, -1);
        return;
    }

    put_status(out, MULTIPLE_SERVICE, OK, -1);
    size_t start = out.size();
    put(out, (unsigned)count, 2);
    out.resize(start + (size_t)table);
    for (int i = 0; i < count; i++)
    {
        put_at(out, start + 2 + 2 * (size_t)i, (unsigned)(out.size() - start), 2);
        // Every answer may fill what is left, less a short one for each that follows.
        int member_room = room - (int)out.size() - (count - 1 - i) * SMALLEST_ANSWER;
        Bytes member;
        answer_request(vplc, VplcReader{ list + offsets[i], offsets[i + 1] - offsets[i], 0, true },
                       member_room, true, member);
        if ((int)member.size() > member_room)
        {
            unsigned service = member[0];
            member.clear();
            put_status(member, service, REPLY_TOO_LARGE, -1);
        }
        if (member[2] != OK)
        {
            out[2] = EMBEDDED_ERROR;
        }
        out.insert(out.end(), member.begin(), member.end());
    }
}

static void answer_read(const Vplc* vplc, const VplcPlace& place, unsigned service,
                        VplcReader body, int room, Bytes& out)
{
    int64_t count = take(body, 2);
    int64_t offset = service == READ_TAG_FRAGMENTED ? take(body, 4) : 0;
    const VplcStructureType* structure = structure_type(vplc, place.type);
    int64_t size = type_size(vplc, place.type);
    if (!body.ok)
    {
        put_status(out, service, NOT_ENOUGH_DATA, -1);
        return;
    }
    if (vplc->tags[place.tag].secret || (structure != nullptr && never_whole(vplc, place.type)))
    {
        put_status(out, service, PRIVILEGE_VIOLATION, -1);
        return;
    }
    // Plain values are never cut in two. A structure is, between its 32-bit words.
    int64_t piece = structure != nullptr ? 4 : size;
    if (count == 0 || count > place.count || offset >= count * size || offset % piece != 0)
    {
        put_status(out, service, GENERAL_ERROR, EXT_PAST_END);
        return;
    }

    int header = structure != nullptr ? 8 : 6; // the status and the type
    int64_t rest = count * size - offset;
    int64_t sent = std::min(rest, (int64_t)std::max(room - header, 0) / piece * piece);
    if (sent <= 0)
    {
        put_status(out, service, REPLY_TOO_LARGE, -1);
        return;
    }
    put_status(out, service, sent < rest ? PARTIAL : OK, -1);
    if (structure != nullptr)
    {
        put(out, STRUCTURE_TAG, 2);
        put(out, structure->handle, 2);
    }
    else
    {
        // A BOOL says which bit of its byte it is [PM020, p. 13].
        unsigned bit = place.type == TAG_BOOL ? (unsigned)(std::max(place.bit, 0) % 8) << 8 : 0;
        put(out, type_word(vplc, place.type) | bit, 2);
    }
    const unsigned char* data = &vplc->tags[place.tag].data[(size_t)(place.offset + offset)];
    if (place.type == TAG_BOOL)
    {
        put(out, ((data[0] >> std::max(place.bit, 0)) & 1) != 0 ? 0xFF : 0, 1);
        return;
    }
    out.insert(out.end(), data, data + sent);
}

static void answer_write(Vplc* vplc, const VplcPlace& place, VplcReader body, Bytes& out)
{
    VplcTag& tag = vplc->tags[place.tag];
    const VplcStructureType* structure = structure_type(vplc, place.type);
    unsigned type = take(body, 2);
    bool right_type = type == type_word(vplc, place.type);
    if (structure != nullptr)
    {
        right_type = type == STRUCTURE_TAG && take(body, 2) == structure->handle;
    }
    int64_t count = take(body, 2);
    int64_t size = type_size(vplc, place.type) * count;
    if (tag.read_only)
    {
        put_status(out, WRITE_TAG, PRIVILEGE_VIOLATION, -1);
    }
    else if (!body.ok)
    {
        put_status(out, WRITE_TAG, NOT_ENOUGH_DATA, -1);
    }
    else if (!right_type)
    {
        put_status(out, WRITE_TAG, GENERAL_ERROR, EXT_TYPE);
    }
    else if (count == 0 || count > place.count)
    {
        put_status(out, WRITE_TAG, GENERAL_ERROR, EXT_PAST_END);
    }
    else if (left(body) != size)
    {
        put_status(out, WRITE_TAG, left(body) < size ? NOT_ENOUGH_DATA : TOO_MUCH_DATA, -1);
    }
    else
    {
        unsigned char* data = &tag.data[(size_t)place.offset];
        const unsigned char* from = body.data + body.at;
        if (place.type == TAG_BOOL)
        {
            unsigned mask = 1u << std::max(place.bit, 0);
            data[0] = (unsigned char)(from[0] != 0 ? data[0] | mask : data[0] & ~mask);
        }
        else
        {
            memcpy(data, from, (size_t)size);
        }
        put_status(out, WRITE_TAG, OK, -1);
    }
}

static int dimension_count(const Vplc* vplc, const VplcSymbol& symbol)
{
    if (symbol.tag < 0 || vplc->tags[symbol.tag].dimensions[1] == 0)
    {
        return 1;
    }
    return vplc->tags[symbol.tag].dimensions[2] == 0 ? 2 : 3;
}

static bool put_symbol_attribute(const Vplc* vplc, const VplcSymbol& symbol, unsigned attribute,
                                 Bytes& out)
{
    const VplcTag* tag = symbol.tag >= 0 ? &vplc->tags[symbol.tag] : nullptr;
    switch (attribute)
    {
        case 1:
            put(out, (unsigned)symbol.name.size(), 2);
            out.insert(out.end(), symbol.name.begin(), symbol.name.end());
            return true;
        case 2:
            put(out,
                (tag != nullptr ? type_word(vplc, tag->type) : symbol.type) |
                    (symbol.array ? SYMBOL_ONE_DIMENSION * (unsigned)dimension_count(vplc, symbol)
                                  : 0),
                2);
            return true;
        case 7: // bytes in an element
            put(out, tag != nullptr ? (unsigned)type_size(vplc, tag->type) : 0, 2);
            return true;
        case 8: // elements in each of three dimensions
            if (tag != nullptr && dimension_count(vplc, symbol) > 1)
            {
                for (int size : tag->dimensions)
                {
                    put(out, (unsigned)size, 4);
                }
                return true;
            }
            put(out, tag != nullptr && symbol.array ? (unsigned)tag->count : 0, 4);
            put(out, 0, 4);
            put(out, 0, 4);
            return true;
    }
    return false;
}

// Every symbol's attributes, from an instance number on [PM020, step 1].
static void answer_browse(const Vplc* vplc, unsigned instance, VplcReader body, int room,
                          Bytes& out)
{
    list_symbols(vplc, vplc->symbols, vplc->symbol_by_instance, instance, body, room, out);
}

// A program's own tags: numbers of their own, and names without the program [proto 10.3].
static void answer_program_browse(const Vplc* vplc, const std::string& program, unsigned instance,
                                  VplcReader body, int room, Bytes& out)
{
    std::map<int, std::string> found; // by tag, in the order they were added
    for (const auto& entry : vplc->tag_by_name)
    {
        if (entry.first.rfind(program + ".", 0) == 0)
        {
            found[entry.second] = vplc->tags[entry.second].name.substr(program.size() + 1);
        }
    }
    if (found.empty())
    {
        put_status(out, GET_INSTANCE_ATTRIBUTE_LIST, PATH_UNKNOWN, -1);
        return;
    }

    std::vector<VplcSymbol> symbols;
    std::map<unsigned, int> by_instance;
    for (const auto& entry : found)
    {
        if (entry.second.find('.') != std::string::npos)
        {
            continue; // one member of something: "Program:Main.Station.Clear"
        }
        VplcSymbol symbol = {};
        symbol.name = entry.second;
        symbol.tag = entry.first;
        symbol.array = vplc->tags[entry.first].count > 1;
        symbol.instance = (unsigned)entry.first + 1;
        by_instance[symbol.instance] = (int)symbols.size();
        symbols.push_back(symbol);
    }
    list_symbols(vplc, symbols, by_instance, instance, body, room, out);
}

// Rockwell warns against reading these, or anything with one inside, in one piece [PM020, p. 33].
static bool never_whole(const Vplc* vplc, int type)
{
    int index = type - FIRST_TYPE;
    if (index < 0 || index >= (int)vplc->types.size())
    {
        return false;
    }
    const VplcStructureType& structure = vplc->types[index];
    bool predefined =
        structure.instance >= PREDEFINED_TEMPLATE && structure.instance < PREDEFINED_TEMPLATE + 3;
    bool found =
        structure.has_secret || predefined || structure.name.find(':') != std::string::npos;
    for (const VplcMember& member : structure.members)
    {
        found = found || never_whole(vplc, member.type);
    }
    return found;
}

static void list_symbols(const Vplc* vplc, const std::vector<VplcSymbol>& symbols,
                         const std::map<unsigned, int>& by_instance, unsigned instance,
                         VplcReader body, int room, Bytes& out)
{
    constexpr int MOST_ATTRIBUTES = 8;
    int count = (int)take(body, 2);
    std::vector<unsigned> attributes;
    for (int i = 0; i < count && i < MOST_ATTRIBUTES && body.ok; i++)
    {
        attributes.push_back(take(body, 2));
        unsigned last = attributes.back();
        if (last != 1 && last != 2 && last != 7 && last != 8)
        {
            put_status(out, GET_INSTANCE_ATTRIBUTE_LIST, ATTRIBUTE_LIST_ERROR, -1);
            return;
        }
    }
    if (!body.ok || count == 0 || count > MOST_ATTRIBUTES)
    {
        put_status(out, GET_INSTANCE_ATTRIBUTE_LIST, NOT_ENOUGH_DATA, -1);
        return;
    }

    put_status(out, GET_INSTANCE_ATTRIBUTE_LIST, OK, -1);
    for (auto at = by_instance.lower_bound(instance); at != by_instance.end(); ++at)
    {
        size_t before = out.size();
        put(out, at->first, 4);
        for (unsigned attribute : attributes)
        {
            put_symbol_attribute(vplc, symbols[at->second], attribute, out);
        }
        if ((int)out.size() > room)
        {
            out.resize(before);
            out[2] = PARTIAL;
            return;
        }
    }
}

// ---------------------------------------------------------------------------
//  Opening and closing connections. [proto 4]
// ---------------------------------------------------------------------------

static void forward_open(Vplc* vplc, VplcClient& client, unsigned service, VplcReader body,
                         Bytes& out)
{
    bool large = service == LARGE_FORWARD_OPEN;
    int parameter_size = large ? 4 : 2;
    unsigned size_mask = large ? 0xFFFF : 0x1FF;
    if (large && vplc->refuse_large_open)
    {
        put_status(out, service, SERVICE_NOT_SUPPORTED, -1);
        return;
    }

    VplcConnection connection = {};
    take(body, 2); // priority and ticks
    take(body, 4);
    connection.id_to = take(body, 4);
    connection.serial = take(body, 2);
    connection.vendor = take(body, 2);
    connection.originator = take(body, 4);
    unsigned multiplier = take(body, 1);
    take_part(body, 3);
    unsigned interval_ot = take(body, 4);
    unsigned size_ot = take(body, parameter_size) & size_mask;
    unsigned interval_to = take(body, 4);
    unsigned size_to = take(body, parameter_size) & size_mask;
    unsigned transport = take(body, 1);
    VplcReader path = take_part(body, (int)take(body, 1) * 2);
    if (!body.ok)
    {
        put_status(out, service, NOT_ENOUGH_DATA, -1);
        return;
    }

    // Slot 0, the processor's Message Router: 01 00 20 02 24 01, or without the first two.
    const unsigned char router[] = { 0x01, 0x00, 0x20, 0x02, 0x24, 0x01 };
    bool here = (path.len == 6 && memcmp(path.data, router, 6) == 0) ||
                (path.len == 4 && memcmp(path.data, router + 2, 4) == 0);
    int most = large ? LARGE_MAX : SMALL_MAX;
    int smallest = (int)std::min(size_ot, size_to);
    int widest = (int)std::max(size_ot, size_to);

    int refused = -1;
    if (!here)
    {
        refused = EXT_LINK_ADDRESS;
    }
    else if ((transport & 0x0F) != 3) // class 3: asked and answered
    {
        refused = EXT_TRANSPORT;
    }
    else if (multiplier > SHIFT_LIMIT || interval_ot == 0)
    {
        refused = EXT_PARAMETER;
    }
    else if (smallest < SMALLEST_CONNECTION || widest > most)
    {
        refused = EXT_SIZE;
    }
    for (const VplcConnection& held : vplc->connections)
    {
        if (refused < 0 && held.serial == connection.serial && held.vendor == connection.vendor &&
            held.originator == connection.originator)
        {
            refused = EXT_IN_USE;
        }
    }
    if (refused < 0 && (int)vplc->connections.size() >= vplc->connection_limit)
    {
        refused = EXT_NO_CONNECTIONS;
    }
    if (refused >= 0)
    {
        put_status(out, service, CONNECTION_FAILURE, refused);
        return;
    }

    connection.owner = client.id;
    connection.id_ot = ++vplc->last_connection_id;
    connection.size = smallest;
    connection.timeout_ms = (int64_t)interval_ot * ((int64_t)4 << multiplier) / 1000;
    connection.used_ms = plc_monotonic_ms();
    vplc->connections.push_back(connection);

    put_status(out, service, OK, -1);
    put(out, connection.id_ot, 4);
    put(out, connection.id_to, 4);
    put(out, connection.serial, 2);
    put(out, connection.vendor, 2);
    put(out, connection.originator, 4);
    put(out, interval_ot, 4);
    put(out, interval_to, 4);
    put(out, 0, 2);
}

static void forward_close(Vplc* vplc, VplcReader body, Bytes& out)
{
    take(body, 2);
    unsigned serial = take(body, 2);
    unsigned vendor = take(body, 2);
    unsigned originator = take(body, 4);
    if (!body.ok)
    {
        put_status(out, FORWARD_CLOSE, NOT_ENOUGH_DATA, -1);
        return;
    }
    for (size_t i = 0; i < vplc->connections.size(); i++)
    {
        const VplcConnection& held = vplc->connections[i];
        if (held.serial == serial && held.vendor == vendor && held.originator == originator)
        {
            vplc->connections.erase(vplc->connections.begin() + (ptrdiff_t)i);
            put_status(out, FORWARD_CLOSE, OK, -1);
            put(out, serial, 2);
            put(out, vendor, 2);
            put(out, originator, 4);
            put(out, 0, 2);
            return;
        }
    }
    put_status(out, FORWARD_CLOSE, CONNECTION_FAILURE, EXT_NOT_FOUND);
}
