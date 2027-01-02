// Bulk reading. Section 16 of docs/library-design.md is the design. The bytes are from Rockwell's
// 1756-PM020D, Logix5000 Data Access, cited here as [PM page].
//
// Top to bottom: the message builder, connecting, the lookup (change markers, tags, UDT
// definitions), the plan (what to read, and where each value sits in the answer), and the reading.

#include "bulk.hpp"

#include "abcip.hpp"
#include "net.hpp"
#include "plc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#pragma comment(lib, "winmm.lib")

constexpr int RETRY_MS = 5000;
constexpr int MODE_MS = 1000;             // how often the mode is asked for
constexpr int DOWNLOAD_PAUSE_MS = 500;    // between looks while a download runs
constexpr int LOOKUP_PAUSE_MS = 2000;     // after a lookup that failed
constexpr int STALE_MS = 5000;            // values go bad when nothing was read for this long
constexpr int LATE_MS = 2000;             // an answer older than this is not news
constexpr int MARKERS_GIVE_UP_MS = 30000; // then see if it can be read by name
constexpr int BY_NAME_RELOOK_MS = 30000;  // by name, when something may have come right
constexpr int BY_NAME_RARELY_MS = 300000; // by name, otherwise
constexpr int RELOOK_SHARE = 20;          // but looking up takes at most one part in so many
constexpr int RELOOK_MS = 10000;          // at most this often, for an answer of the wrong kind
constexpr int PLAN_SLICE_US = 1000;
constexpr size_t PLAN_LOOK_EVERY = 64; // items between looks at the clock
constexpr int MIN_MESSAGE = 400;

constexpr int MAX_LEAVES = 50000;        // for one request
constexpr int MAX_READS = 10000;         // for one request: it is read member by member
constexpr int MAX_WORK = 3 * MAX_LEAVES; // members looked at for one request; a definition may lie
constexpr int MAX_DEPTH = 16;
constexpr int MAX_ELEMENTS = 65535; // the count is 16 bits
constexpr uint32_t MAX_DEFINITION = 1 << 20;
constexpr uint32_t MAX_STRUCTURE = 16 << 20;
constexpr int OLD_REVISION = 21; // reading by instance came with this one [PM 9]

// CIP services.
constexpr uint8_t GET_ATTRIBUTES_ALL = 0x01;
constexpr uint8_t GET_ATTRIBUTE_LIST = 0x03;
constexpr uint8_t MULTIPLE = 0x0A;
constexpr uint8_t READ_TAG = 0x4C; // Read Template too, on the Template class
constexpr uint8_t READ_FRAGMENTED = 0x52;
constexpr uint8_t LIST_INSTANCES = 0x55;

// CIP general statuses.
constexpr int STATUS_OK = 0x00;
constexpr int STATUS_SEGMENT = 0x04;
constexpr int STATUS_UNKNOWN_PATH = 0x05;
constexpr int STATUS_MORE = 0x06;
constexpr int STATUS_STATE_CONFLICT = 0x10;
constexpr int STATUS_TOO_LARGE = 0x11;
constexpr int STATUS_ROUTE_TOO_LARGE = 0x1B;
constexpr int STATUS_ASKED_TOO_LARGE = 0x1A;
constexpr int STATUS_EMBEDDED = 0x1E;

// The symbol type word [PM 44].
constexpr uint16_t TYPE_STRUCTURE = 0x8000;
constexpr uint16_t TYPE_SYSTEM = 0x1000;
constexpr uint16_t TYPE_ID_MASK = 0x0FFF;
constexpr int TYPE_DIMENSION_SHIFT = 13;
constexpr uint16_t TEMPLATE_FIRST = 0x100; // user-defined ones [PM 45]
constexpr uint16_t TEMPLATE_LAST = 0xEFF;
constexpr uint16_t STRUCTURE_REPLY = 0x02A0; // then the structure's handle [PM 52]

constexpr uint8_t CIP_BOOL = 0xC1;
constexpr uint8_t CIP_SINT = 0xC2;
constexpr uint8_t CIP_DINT = 0xC4;
constexpr uint8_t CIP_DWORD = 0xD3;  // an array of these is a BOOL array [PM 51]
constexpr uint8_t SLOT_TEXT = 0xA0;  // ours: a string structure
constexpr uint8_t WHOLE_BYTE = 0xFF; // ours: a BOOL by itself, not a bit of something

// Bytes of a message of reads around the reads themselves. Asked: service, path size, path, count.
// Answered: header, count.
constexpr int ASK_BASE = 8;
constexpr int ANSWER_BASE = 6;
constexpr int ANSWER_MARKERS = 42;
constexpr int ANSWER_IDENTITY = 60; // 19 and a name of up to 32 letters
// And of one read: its offset, service, path size and element count; its offset, header and type.
// A structure's type is 2 longer.
constexpr int ASK_READ = 6;
constexpr int ANSWER_READ = 8;
constexpr int DATA_OVERHEAD = ANSWER_BASE + 2 + ANSWER_MARKERS + 2 + ANSWER_IDENTITY + 2 + 8;

// Get_Attribute_List of 1, 2, 3, 4 and 10 on class 0xAC [PM 55].
static const uint8_t ASK_MARKERS[] = {
    GET_ATTRIBUTE_LIST, 3, 0x20, 0xAC, 0x25, 0, 1, 0, 5, 0, 1, 0, 2, 0, 3, 0, 4, 0, 10, 0
};
static const uint8_t ASK_IDENTITY[] = { GET_ATTRIBUTES_ALL, 2, 0x20, 0x01, 0x24, 1 };
static const char* const LOCKED = "locked"; // the markers of a controller under CPU Lock

enum class BulkStep
{
    DOWN,
    CONNECT,
    IDENTITY,
    PAUSE,   // then MARKERS
    MARKERS, // the lookup starts here
    TAGS,
    DEFINITION_SIZE,
    DEFINITION,
    MARKERS_AGAIN,
    PLAN,
    READ,
};

enum class BulkFlight
{
    NONE,
    LOOKUP,
    READS,
    FRAGMENT,
};

struct BulkMember
{
    std::string name;
    uint16_t type = 0;
    uint16_t info = 0; // array size, or a BOOL's bit
    uint32_t offset = 0;
    bool hidden = false;
};

// A structure's definition, as the PLC gives it.
struct BulkDefinition
{
    std::string error; // why it can't be used
    std::string name;
    uint16_t handle = 0;
    uint32_t member_count = 0;
    uint32_t size = 0;
    uint32_t bytes = 0; // of the definition itself
    std::vector<BulkMember> members;
    int text_size = -1; // characters, for a string
    int whole = -1;     // may it be read in one piece? Not worked out yet
};

struct BulkSymbol
{
    bool found = false;
    bool in_program = false;
    std::string name; // as the PLC spells it
    uint32_t instance = 0;
    uint16_t type = 0;
    uint32_t dimensions[3] = {};
};

// Where one leaf's value sits in the answer to a read.
struct BulkSlot
{
    uint32_t offset = 0;
    uint32_t text_size = 0;
    int leaf = 0;
    int read = 0;
    int single = -1; // while planning: its read is not settled yet
    uint8_t type = 0;
    uint8_t bit = WHOLE_BYTE;
};

// One Read Tag request.
struct BulkRead
{
    std::string path; // the request path's bytes
    int rate = 0;
    int first_slot = 0;
    int slot_count = 0;
    uint32_t bytes = 0; // expected
    uint16_t elements = 0;
    uint16_t type = 0; // the CIP type, or the structure's handle
    uint16_t definition = 0;
    bool structure = false;
    bool fragmented = false;
};

// Everything polled at one rate.
struct BulkRate
{
    int period_ms = 0;
    std::vector<int> reads;
    std::vector<int> requests;
    std::vector<int> again; // reads to repeat in this round
    size_t next = 0;
    int unanswered = 0; // reads of this round not finished yet
    bool active = false;
    int64_t due_ms = 0;
    int64_t spent_ns = 0;
    int busy_percent = 0;
};

struct BulkRequestState
{
    int reads = 0;      // in a round
    int unanswered = 0; // of this round
    bool failed = false;
};

struct BulkLayout
{
    std::vector<BulkLeaf> leaves;
    std::vector<BulkRequest> requests;
    std::vector<BulkRequestState> states;
    std::vector<BulkRead> reads;
    std::vector<BulkSlot> slots;
    std::vector<BulkRate> rates;
};

// Something in the PLC that a name leads to.
struct BulkReason
{
    BulkProblem problem = BulkProblem::NONE;
    std::string text;
};

// A structure on the way to a target.
struct BulkAround
{
    size_t wire_len = 0; // its own name is this much of the target's
    uint16_t id = 0;
    uint32_t offset = 0;  // in the structure before it in the list
    size_t array_len = 0; // for an element of an array: the array's name is this much
    uint32_t element = 0;
};

struct BulkTarget
{
    std::string name; // as the leaf will be called
    std::string wire; // as the PLC is asked for it
    uint16_t type = 0;
    uint32_t dimensions[3] = {};
    int dimension_count = 0;
    int bit = -1;           // of an integer
    int packed = -1;        // a BOOL's bit in the structure it is a member of
    std::string array_wire; // for one element of a plain array: the array
    uint32_t element = 0;
    std::vector<BulkAround> around; // the structures it is in, outermost first
    uint32_t offset = 0;            // from the start of the last of them
};

// A value asked for by itself. It gets a read of its own, or a place in a structure's.
struct BulkSingle
{
    std::string path;
    int structure = -1;  // the BulkStructure it is in
    uint32_t offset = 0; // and where
    uint32_t size = 0;
    uint16_t type = 0;       // as in BulkRead
    uint16_t definition = 0; // of a string
    bool text = false;
    bool follows = false; // the next element of the array the single before it is in
    int packed = -1;
    int rate = 0;
    int read = -1;
    uint32_t read_offset = 0;
};

// One structure in the PLC with something in it that was asked for at one rate.
struct BulkStructure
{
    std::string path;
    int around = -1;     // the structure this one is in
    uint32_t offset = 0; // and where
    uint32_t size = 0;
    uint16_t handle = 0;
    uint16_t definition = 0;
    int rate = 0;
    int previous = -1;  // the element before it in an array
    int64_t cost = 0;   // in bytes, of what was asked for in it, the cheapest way
    bool whole = false; // and that is to read all of it
    int top = -1;       // the outermost one around it, or itself, that is read whole
    uint32_t top_offset = 0;
    int read = -1;
    uint32_t read_offset = 0;
};

enum class BulkPlanStage
{
    REQUESTS,   // every request to leaves, singles and the structures round them
    STRUCTURES, // which of them are read whole
    SINGLES,    // a read for each of the rest
    SLOTS,
    TIDY,
    FINISH,
};

// The planning's own notes, gone when it is done.
struct BulkPlan
{
    BulkPlanStage stage = BulkPlanStage::REQUESTS;
    size_t at = 0; // in this stage
    std::vector<BulkSingle> singles;
    std::unordered_map<std::string, int> single_by_name; // wire name and period
    std::vector<BulkStructure> structures;
    std::unordered_map<std::string, int> structure_by_name;
    std::string array_wire; // of the last single, when it was an element
    uint32_t next_element = 0;
};

struct Bulk
{
    Plc plc = {};
    BulkStatus status;
    std::vector<BulkEvent> events;
    BulkLayout now;  // what bulk_leaves and bulk_requests show
    BulkLayout next; // being planned

    BulkStep step = BulkStep::DOWN;
    BulkFlight flight = BulkFlight::NONE;
    int64_t sent_us = 0;
    int64_t retry_ms = 0;
    int64_t pause_until_ms = 0;
    bool told_bad = false; // the values are bad and everyone was told
    int limit = 0;         // longest message, lowered when the PLC says too large

    // The lookup.
    bool want_lookup = false;
    bool old_plc = false;
    bool ids_refused = false;
    bool markers_doubted = false;  // "path unknown" for long: a long download, or no such markers
    int lookup_requests = 0;       // how many of the requests it is for
    int64_t lookup_started_ms = 0; // the first try of it
    int64_t lookup_began_ms = 0;   // this try
    int64_t lookup_done_ms = 0;
    int64_t lookup_took_ms = 0;
    int64_t read_ms = 0;       // when something was last read
    int64_t look_check_ms = 0; // by name: when to think about looking again
    std::string markers;       // the PLC's change markers when the lookup began
    std::unordered_map<std::string, BulkSymbol> symbols; // the wanted ones, by lower-case name
    std::vector<std::string> scopes;                     // "" the controller, or "Program:Main"
    std::vector<int> scope_wanted;
    size_t scope = 0;
    uint32_t list_from = 0;
    bool list_sizes = true; // attribute 8, the array dimensions
    std::unordered_map<uint16_t, BulkDefinition> definitions;
    std::vector<uint16_t> queue; // definitions to fetch
    size_t queue_at = 0;
    std::vector<uint8_t> definition_data;
    std::unordered_set<uint16_t> refused_whole; // structures the PLC would not give in one piece
    std::string refused_markers;                // the markers when it refused them
    BulkPlan plan;
    int plan_work = 0;           // for the request being planned
    int plan_reads = 0;          // and how many reads it has
    bool plan_by_number = false; // its tag can be asked for by instance
    uint32_t plan_instance = 0;
    int slot_read = 0;    // the read that new slots belong to
    int slot_single = -1; // or the single

    // Reading.
    size_t rate_turn = 0;
    int64_t mode_due_ms = 0;
    int64_t busy_since_us = 0; // time from here on is not charged to any rate yet
    std::vector<int> flying;   // reads in the message under way
    bool flying_markers = false;
    bool flying_mode = false;
    std::vector<uint8_t> message;
    std::vector<uint8_t> body;
    int large_read = -1; // read in pieces
    bool large_complete = false;
    std::vector<uint8_t> large_data;
};

static void lister_ask(BulkLister* lister);
static void lister_take(BulkLister* lister, int status, unsigned ext, const uint8_t* data,
                        int size);
static void lister_take_list(BulkLister* lister, int status, unsigned ext, const uint8_t* data,
                             int size);
static void lister_add(BulkLister* lister, const BulkSymbol& entry);
static BulkListed describe(BulkLister* lister, uint16_t type, const uint32_t* dimensions);
static void lister_finish_definition(BulkLister* lister);
static void lister_end(BulkLister* lister, const std::string& error);
static int64_t clock_us();
static void put_u8(std::vector<uint8_t>& out, unsigned value);
static void put_u16(std::vector<uint8_t>& out, unsigned value);
static void put_u32(std::vector<uint8_t>& out, uint32_t value);
static uint16_t get_u16(const uint8_t* data);
static uint32_t get_u32(const uint8_t* data);
static uint64_t get_u64(const uint8_t* data);
static std::string lower(const std::string& text);
static bool name_is(const std::string& a, const std::string& b);
static void put_instance_path(std::vector<uint8_t>& out, uint8_t class_id, uint32_t instance);

static void tell(Bulk* bulk, BulkEventKind kind, int request);
static void set_state(Bulk* bulk, BulkState state, const std::string& error);
static void go_bad(Bulk* bulk);
static void go_down(Bulk* bulk, const std::string& reason);
static void tick_connect(Bulk* bulk);
static void send(Bulk* bulk, BulkFlight flight);

static void start_lookup(Bulk* bulk, int pause_ms);
static void begin_lookup(Bulk* bulk);
static void fail_lookup(Bulk* bulk, const std::string& reason, int pause_ms);
static void send_lookup(Bulk* bulk);
static void take_lookup(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size);
static void take_identity(Bulk* bulk, int status, const uint8_t* data, int size);
static std::string read_markers(int status, const uint8_t* data, int size, bool& refused);
static void take_markers(Bulk* bulk, int status, const uint8_t* data, int size);
static void want_symbol(Bulk* bulk, std::unordered_map<std::string, int>& known,
                        const std::string& scope, const std::string& base);
static void find_scopes(Bulk* bulk);
static void send_list(Bulk* bulk);
static void put_list_request(std::vector<uint8_t>& message, const std::string& scope,
                             uint32_t from, bool sizes);
static bool take_list_entry(const uint8_t* data, size_t size, size_t& at, bool sizes,
                            BulkSymbol& entry);
static void take_list(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size);
static void next_scope(Bulk* bulk);
static void want_definition(Bulk* bulk, uint16_t type);
static void next_definition(Bulk* bulk);
static void put_definition_size_request(std::vector<uint8_t>& message, uint16_t id);
static void put_definition_request(std::vector<uint8_t>& message, uint16_t id, uint32_t bytes,
                                   uint32_t have);
static void take_definition_size(Bulk* bulk, int status, const uint8_t* data, int size);
static bool parse_definition_size(BulkDefinition& definition, int status, const uint8_t* data,
                                  int size);
static void take_definition(Bulk* bulk, int status, const uint8_t* data, int size);
static std::string parse_definition(BulkDefinition& definition, const std::vector<uint8_t>& data);

static void split_name(const std::string& name, std::string& scope, std::string& base,
                       size_t& end);
static void begin_plan(Bulk* bulk);
static void tick_plan(Bulk* bulk);
static void finish_plan(Bulk* bulk);
static void weigh_structures(BulkPlan& plan);
static void place_structure(Bulk* bulk, BulkStructure& structure);
static void place_single(Bulk* bulk, size_t index);
static void place_slot(Bulk* bulk, BulkSlot& slot);
static int new_read(Bulk* bulk, const std::string& path, int rate, uint16_t type, uint32_t bytes);
static bool grow_read(Bulk* bulk, int read, uint32_t end, uint32_t size);
static void group_slots(BulkLayout& layout);
static std::string atomic_name(uint16_t type, bool array);
static std::string target_type(const Bulk* bulk, const BulkTarget& target);
static void plan_request(Bulk* bulk, int request);
static bool fail(BulkReason& reason, BulkProblem problem, const std::string& text);
static bool find_target(Bulk* bulk, const std::string& name, BulkTarget& target,
                        BulkReason& reason);
static uint32_t element_size(const Bulk* bulk, uint16_t type);
static bool step_index(BulkTarget& target, const std::string& name, size_t& at,
                       uint32_t element_size, BulkReason& reason);
static bool step_member(Bulk* bulk, BulkTarget& target, const std::string& name, size_t& at,
                        BulkReason& reason);
static void expand(Bulk* bulk, int request, const BulkTarget& target, int depth);
static void expand_atomic(Bulk* bulk, int request, const BulkTarget& target);
static void add_single(Bulk* bulk, int request, const BulkTarget& target,
                       const BulkDefinition* text);
static int find_structure(Bulk* bulk, const BulkTarget& target, int period_ms, int rate,
                          uint32_t offset, uint32_t size);
static bool make_path(Bulk* bulk, int request, const std::string& wire, std::string& sent);
static int find_rate(Bulk* bulk, int period_ms);
static void expand_whole(Bulk* bulk, int request, const BulkTarget& target,
                         const BulkDefinition& definition);
static void expand_members(Bulk* bulk, int request, const BulkTarget& target,
                           const BulkDefinition& definition, int depth);
static void flatten(Bulk* bulk, int request, const BulkDefinition& definition, uint32_t offset,
                    const std::string& prefix, int depth);
static bool reads_whole(Bulk* bulk, uint16_t id, int depth);
static bool is_odd_name(const std::string& name);
static bool is_too_much(Bulk* bulk, int request);
static int add_leaf(Bulk* bulk, int request, const std::string& name, BulkType type);
static bool add_slot(Bulk* bulk, int request, const std::string& name, uint8_t type,
                     uint32_t offset, uint8_t bit, uint32_t text_size);
static int add_read(Bulk* bulk, int request, const std::string& wire, uint16_t type,
                    uint32_t elements, uint32_t bytes);
static void finish_read(Bulk* bulk, int read);
static void note(Bulk* bulk, int request, const std::string& text);
static int type_size(uint8_t type);
static BulkType leaf_type(uint8_t type);
static uint64_t element_count(const BulkTarget& target);
static std::string element_text(const BulkTarget& target, uint64_t element);

static bool is_time_to_look(Bulk* bulk);
static void tick_read(Bulk* bulk);
static void send_reads(Bulk* bulk);
static void send_fragment(Bulk* bulk);
static int next_read(BulkRate& rate, bool take);
static void take_reads(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size);
static bool check_markers(Bulk* bulk, int status, const uint8_t* data, int size);
static void take_mode(Bulk* bulk, int status, const uint8_t* data, int size);
static void take_read(Bulk* bulk, int read, int status, unsigned ext, const uint8_t* data,
                      int size);
static void take_fragment(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size);
static const char* check_answer(const BulkRead& read, const uint8_t* data, int size, int& header);
static void store_read(Bulk* bulk, int read, const uint8_t* values);
static void store_value(BulkValue& value, const BulkSlot& slot, const uint8_t* data);
static void fail_read(Bulk* bulk, int read, BulkProblem problem, const std::string& reason);
static BulkProblem status_problem(int status, unsigned ext);
static void done_read(Bulk* bulk, int read);
static void spread_time(Bulk* bulk);
static void update_busy(Bulk* bulk);
static int64_t next_action_ms(const Bulk* bulk);

// ---------------------------------------------------------------------------
//  The interface.
// ---------------------------------------------------------------------------

Bulk* bulk_create(const char* name, const char* address)
{
    timeBeginPeriod(1);
    Bulk* bulk = new Bulk;
    bulk->plc.protocol = PROTO_ABCIP;
    bulk->plc.sock = -1;
    snprintf(bulk->plc.name, sizeof(bulk->plc.name), "%s", name);
    snprintf(bulk->plc.address, sizeof(bulk->plc.address), "%s", address);
    return bulk;
}

void bulk_destroy(Bulk* bulk)
{
    if (bulk == nullptr)
    {
        return;
    }
    abcip_disconnect(&bulk->plc);
    delete bulk;
    timeEndPeriod(1);
}

int bulk_add(Bulk* bulk, const char* name, int period_ms)
{
    BulkRequest request;
    request.name = name;
    request.period_ms = std::max(period_ms, MIN_PERIOD_MS);
    bulk->now.requests.push_back(request);
    bulk->now.states.push_back(BulkRequestState());
    bulk->want_lookup = true;
    return (int)bulk->now.requests.size() - 1;
}

void bulk_tick(Bulk* bulk)
{
    bulk->events.clear();

    if (bulk->step == BulkStep::DOWN || bulk->step == BulkStep::CONNECT)
    {
        tick_connect(bulk);
        return;
    }

    // Before any answer is taken: what was shown until now has not been looked at for that long.
    if (!bulk->told_bad && plc_monotonic_ms() - bulk->read_ms > STALE_MS)
    {
        go_bad(bulk);
    }

    if (bulk->flight != BulkFlight::NONE)
    {
        int status = 0;
        unsigned ext = 0;
        const unsigned char* data = nullptr;
        int size = 0;
        int ready = abcip_request_poll(&bulk->plc, &status, &ext, &data, &size);
        if (ready < 0)
        {
            go_down(bulk, plc_last_error());
            return;
        }
        if (ready == 0)
        {
            return;
        }

        int64_t took_us = clock_us() - bulk->sent_us;
        bulk->status.round_trip_us = (int)took_us;
        BulkFlight flight = bulk->flight;
        bulk->flight = BulkFlight::NONE;
        if (took_us > LATE_MS * 1000LL && flight != BulkFlight::LOOKUP)
        {
            // The computer slept, or the caller's loop was held up: the values are from back then.
            start_lookup(bulk, 0);
            flight = BulkFlight::NONE;
        }
        switch (flight)
        {
            case BulkFlight::NONE:
                break;
            case BulkFlight::LOOKUP:
                take_lookup(bulk, status, ext, data, size);
                break;
            case BulkFlight::READS:
                spread_time(bulk);
                take_reads(bulk, status, ext, data, size);
                break;
            case BulkFlight::FRAGMENT:
                spread_time(bulk);
                take_fragment(bulk, status, ext, data, size);
                break;
        }
    }

    switch (bulk->step)
    {
        case BulkStep::DOWN:
        case BulkStep::CONNECT:
            break;

        case BulkStep::PAUSE:
            if (plc_monotonic_ms() >= bulk->pause_until_ms)
            {
                begin_lookup(bulk);
                send_lookup(bulk);
            }
            break;

        case BulkStep::IDENTITY:
        case BulkStep::MARKERS:
        case BulkStep::TAGS:
        case BulkStep::DEFINITION_SIZE:
        case BulkStep::DEFINITION:
        case BulkStep::MARKERS_AGAIN:
            send_lookup(bulk);
            break;

        case BulkStep::PLAN:
            tick_plan(bulk);
            break;

        case BulkStep::READ:
            tick_read(bulk);
            break;
    }
}

const std::vector<BulkEvent>& bulk_events(const Bulk* bulk)
{
    return bulk->events;
}

const std::vector<BulkRequest>& bulk_requests(const Bulk* bulk)
{
    return bulk->now.requests;
}

const std::vector<BulkLeaf>& bulk_leaves(const Bulk* bulk)
{
    return bulk->now.leaves;
}

const BulkStatus& bulk_status(const Bulk* bulk)
{
    return bulk->status;
}

void bulk_wait(Bulk* const* bulks, int count, int max_ms)
{
    std::vector<int> socks;
    int64_t now = plc_monotonic_ms();
    int64_t wake = now + max_ms;
    for (int i = 0; i < count; i++)
    {
        if (bulks[i]->flight != BulkFlight::NONE)
        {
            socks.push_back(bulks[i]->plc.sock);
        }
        wake = std::min(wake, next_action_ms(bulks[i]));
    }
    if (wake > now)
    {
        net_wait(socks.data(), (int)socks.size(), (int)(wake - now));
    }
}

void bulk_watch(const Bulk* bulk, std::vector<NetWatch>& watches)
{
    if (bulk->flight != BulkFlight::NONE)
    {
        watches.push_back({ bulk->plc.sock, false });
    }
}

int bulk_until_due(const Bulk* bulk)
{
    int64_t until = next_action_ms(bulk) - plc_monotonic_ms();
    return (int)std::clamp(until, (int64_t)0, (int64_t)RETRY_MS);
}

bool bulk_is_idle(const Bulk* bulk)
{
    if (bulk->step != BulkStep::READ)
    {
        return true;
    }
    for (const BulkRate& rate : bulk->now.rates)
    {
        if (rate.active)
        {
            return false;
        }
    }
    return !bulk->want_lookup;
}

// ---------------------------------------------------------------------------
//  The list of everything, for a person to choose from.
// ---------------------------------------------------------------------------

enum class ListerStep
{
    CONNECT,
    LIST,
    DEFINITION_SIZE,
    DEFINITION,
    OVER,
};

struct BulkLister
{
    Plc plc = {};
    ListerStep step = ListerStep::CONNECT;
    bool begun = false;
    bool cancelled = false;
    std::string error;
    std::vector<uint8_t> message;

    std::vector<std::string> scopes = { "" }; // then each program
    size_t scope = 0;
    uint32_t from = 0;
    bool sizes = true; // the PLC knows attribute 8

    std::vector<BulkListed> tags;
    std::vector<BulkListedStructure> structures;
    std::vector<uint16_t> ids; // of the structures, in their order
    std::unordered_map<uint16_t, int> known;
    size_t at = 0; // the structure being looked up
    BulkDefinition definition;
    std::vector<uint8_t> definition_data;
};

BulkLister* bulk_lister_create(const char* address)
{
    timeBeginPeriod(1);
    BulkLister* lister = new BulkLister;
    lister->plc.protocol = PROTO_ABCIP;
    lister->plc.sock = -1;
    snprintf(lister->plc.name, sizeof(lister->plc.name), "%s", address);
    snprintf(lister->plc.address, sizeof(lister->plc.address), "%s", address);
    return lister;
}

void bulk_lister_destroy(BulkLister* lister)
{
    if (lister != nullptr)
    {
        abcip_drop(&lister->plc);
        delete lister;
        timeEndPeriod(1);
    }
}

void bulk_lister_cancel(BulkLister* lister)
{
    lister->cancelled = true;
}

const std::string& bulk_lister_error(const BulkLister* lister)
{
    return lister->error;
}

std::vector<BulkListed>& bulk_lister_tags(BulkLister* lister)
{
    return lister->tags;
}

std::vector<BulkListedStructure>& bulk_lister_structures(BulkLister* lister)
{
    return lister->structures;
}

bool bulk_lister_tick(BulkLister* lister)
{
    if (lister->step == ListerStep::CONNECT)
    {
        int result =
            lister->begun ? abcip_connect_poll(&lister->plc) : abcip_connect_begin(&lister->plc);
        lister->begun = true;
        if (result < 0)
        {
            lister_end(lister, plc_last_error());
        }
        else if (result == 1)
        {
            lister->step = ListerStep::LIST;
            lister_ask(lister);
        }
    }
    else if (lister->step != ListerStep::OVER)
    {
        int status = 0;
        unsigned ext = 0;
        const unsigned char* data = nullptr;
        int size = 0;
        int ready = abcip_request_poll(&lister->plc, &status, &ext, &data, &size);
        if (ready < 0)
        {
            lister_end(lister, plc_last_error());
        }
        else if (ready == 1)
        {
            lister_take(lister, status, ext, data, size);
            lister_ask(lister);
        }
    }
    return lister->step != ListerStep::OVER;
}

// The next message, for whatever step it is at.
static void lister_ask(BulkLister* lister)
{
    if (lister->cancelled && lister->step != ListerStep::OVER)
    {
        lister_end(lister, "stopped");
        return;
    }
    std::vector<uint8_t>& message = lister->message;
    message.clear();
    if (lister->step == ListerStep::LIST)
    {
        put_list_request(message, lister->scopes[lister->scope], lister->from, lister->sizes);
    }
    else if (lister->step == ListerStep::DEFINITION_SIZE)
    {
        put_definition_size_request(message, lister->ids[lister->at]);
    }
    else if (lister->step == ListerStep::DEFINITION)
    {
        put_definition_request(message, lister->ids[lister->at], lister->definition.bytes,
                               (uint32_t)lister->definition_data.size());
    }
    else
    {
        return;
    }
    if (abcip_request_begin(&lister->plc, message.data(), (int)message.size()) < 0)
    {
        lister_end(lister, plc_last_error());
    }
}

static void lister_take(BulkLister* lister, int status, unsigned ext, const uint8_t* data,
                        int size)
{
    if (lister->step == ListerStep::LIST)
    {
        lister_take_list(lister, status, ext, data, size);
        return;
    }
    BulkDefinition& definition = lister->definition;
    if (lister->step == ListerStep::DEFINITION_SIZE)
    {
        if (parse_definition_size(definition, status, data, size))
        {
            lister->step = ListerStep::DEFINITION;
            return;
        }
        lister_finish_definition(lister);
        return;
    }

    std::vector<uint8_t>& whole = lister->definition_data;
    bool good = (status == STATUS_OK || status == STATUS_MORE) && size > 0 &&
                whole.size() + (size_t)size <= definition.bytes;
    if (good)
    {
        whole.insert(whole.end(), data, data + size);
        if (status == STATUS_MORE && whole.size() < definition.bytes)
        {
            return;
        }
        parse_definition(definition, whole);
    }
    lister_finish_definition(lister);
}

static void lister_take_list(BulkLister* lister, int status, unsigned ext, const uint8_t* data,
                             int size)
{
    if (status != STATUS_OK && status != STATUS_MORE)
    {
        if (lister->sizes && status != STATUS_UNKNOWN_PATH && status != STATUS_SEGMENT)
        {
            lister->sizes = false; // perhaps it does not know attribute 8
            return;
        }
        if (lister->scope == 0)
        {
            char text[160];
            abcip_status_text(status, ext, text, (int)sizeof(text));
            lister_end(lister, std::string("can't list the tags: ") +
                                   (status == STATUS_UNKNOWN_PATH // [PM 54]
                                        ? "a program download may be in progress"
                                        : text));
            return;
        }
        status = STATUS_OK; // a program without tags may say that it is not there
        size = 0;
    }

    size_t at = 0;
    bool any = false;
    BulkSymbol entry;
    while (at < (size_t)size)
    {
        if (!take_list_entry(data, (size_t)size, at, lister->sizes, entry))
        {
            lister_end(lister, "malformed list of tags");
            return;
        }
        any = true;
        lister_add(lister, entry);
    }
    if (status == STATUS_MORE)
    {
        if (!any || entry.instance < lister->from || entry.instance == 0xFFFFFFFF)
        {
            lister_end(lister, "the list of tags goes nowhere");
            return;
        }
        lister->from = entry.instance + 1;
        return;
    }

    lister->scope++;
    lister->from = 0;
    if (lister->scope == lister->scopes.size())
    {
        lister->step = ListerStep::DEFINITION_SIZE;
        if (lister->ids.empty())
        {
            lister_end(lister, "");
        }
    }
}

static void lister_add(BulkLister* lister, const BulkSymbol& entry)
{
    const std::string& scope = lister->scopes[lister->scope];
    if (scope.empty() && name_is(entry.name.substr(0, 8), "Program:"))
    {
        lister->scopes.push_back(entry.name);
        return;
    }
    if ((entry.type & TYPE_SYSTEM) != 0 || entry.name.compare(0, 2, "__") == 0)
    {
        return;
    }
    BulkListed listed = describe(lister, entry.type, entry.dimensions);
    listed.name = scope.empty() ? entry.name : scope + "." + entry.name;
    lister->tags.push_back(listed);
}

// All but the name. A structure that is new goes on the list of those to look up.
static BulkListed describe(BulkLister* lister, uint16_t type, const uint32_t* dimensions)
{
    BulkListed listed;
    bool structure = (type & TYPE_STRUCTURE) != 0;
    int count = (type >> TYPE_DIMENSION_SHIFT) & 3;
    bool bits = !structure && (type & 0xFF) == CIP_DWORD && count > 0;
    for (int d = 0; d < count; d++)
    {
        uint64_t elements = (uint64_t)dimensions[d] * (bits && d == count - 1 ? 32 : 1);
        listed.dimensions[d] = (int)std::min(elements, (uint64_t)INT32_MAX);
    }
    if (!structure)
    {
        listed.type = atomic_name(type, count > 0);
        listed.tag_type = bits ? -1 : abcip_tag_type_for(type & 0xFF);
        return listed;
    }
    uint16_t id = type & TYPE_ID_MASK;
    auto entry = lister->known.emplace(id, (int)lister->ids.size());
    if (entry.second)
    {
        lister->ids.push_back(id);
        lister->structures.push_back(BulkListedStructure());
    }
    listed.structure = entry.first->second;
    return listed;
}

// On to the next structure. One whose definition makes no sense just has no name and no members.
static void lister_finish_definition(BulkLister* lister)
{
    std::vector<BulkListed> members;
    for (const BulkMember& member : lister->definition.members)
    {
        if (!member.hidden && (member.type & TYPE_SYSTEM) == 0)
        {
            uint32_t dimensions[3] = { member.info, 1, 1 }; // arrays in a UDT have one dimension
            members.push_back(describe(lister, member.type, dimensions)); // may add a structure
            members.back().name = member.name;
        }
    }
    BulkListedStructure& structure = lister->structures[lister->at];
    structure.name = lister->definition.name;
    structure.is_text = lister->definition.text_size >= 0;
    structure.members.swap(members);

    lister->definition = BulkDefinition();
    lister->definition_data.clear();
    lister->step = ListerStep::DEFINITION_SIZE;
    lister->at++;
    if (lister->at == lister->ids.size())
    {
        lister_end(lister, "");
    }
}

// Without an error, names are put to the structures first.
static void lister_end(BulkLister* lister, const std::string& error)
{
    lister->step = ListerStep::OVER;
    lister->error = error;
    abcip_drop(&lister->plc);
    std::vector<std::vector<BulkListed>*> lists = { &lister->tags };
    for (BulkListedStructure& structure : lister->structures)
    {
        lists.push_back(&structure.members);
    }
    for (std::vector<BulkListed>* list : lists)
    {
        for (BulkListed& listed : *list)
        {
            if (listed.structure >= 0)
            {
                const BulkListedStructure& structure = lister->structures[listed.structure];
                listed.type = structure.name.empty() ? "a structure" : structure.name;
                listed.is_udt = !structure.is_text;
            }
        }
    }
}

bool bulk_list(const char* address, std::vector<BulkListed>& out, std::string& error)
{
    BulkLister* lister = bulk_lister_create(address);
    while (bulk_lister_tick(lister))
    {
        net_wait(&lister->plc.sock, 1, lister->step == ListerStep::CONNECT ? 5 : 50);
    }
    error = lister->error;
    out.clear();
    if (error.empty())
    {
        out.swap(lister->tags);
    }
    bulk_lister_destroy(lister);
    return error.empty();
}

// ---------------------------------------------------------------------------
//  Bytes. Everything is little-endian.
// ---------------------------------------------------------------------------

static int64_t clock_us()
{
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (int64_t)((double)now.QuadPart * 1000000.0 / (double)frequency.QuadPart);
}

static void put_u8(std::vector<uint8_t>& out, unsigned value)
{
    out.push_back((uint8_t)(value & 0xFF));
}

static void put_u16(std::vector<uint8_t>& out, unsigned value)
{
    put_u8(out, value);
    put_u8(out, value >> 8);
}

static void put_u32(std::vector<uint8_t>& out, uint32_t value)
{
    put_u16(out, value & 0xFFFF);
    put_u16(out, value >> 16);
}

static uint16_t get_u16(const uint8_t* data)
{
    return (uint16_t)(data[0] | (data[1] << 8));
}

static uint32_t get_u32(const uint8_t* data)
{
    return (uint32_t)get_u16(data) | ((uint32_t)get_u16(data + 2) << 16);
}

static uint64_t get_u64(const uint8_t* data)
{
    return (uint64_t)get_u32(data) | ((uint64_t)get_u32(data + 4) << 32);
}

// Names in a Logix processor are ASCII and ignore case.
static std::string lower(const std::string& text)
{
    std::string out = text;
    for (char& letter : out)
    {
        if (letter >= 'A' && letter <= 'Z')
        {
            letter = (char)(letter - 'A' + 'a');
        }
    }
    return out;
}

static bool name_is(const std::string& a, const std::string& b)
{
    return a.size() == b.size() && lower(a) == lower(b);
}

static void put_instance_path(std::vector<uint8_t>& out, uint8_t class_id, uint32_t instance)
{
    put_u8(out, 0x20);
    put_u8(out, class_id);
    if (instance <= 0xFFFF)
    {
        put_u16(out, 0x0025);
        put_u16(out, instance);
    }
    else
    {
        put_u16(out, 0x0026);
        put_u32(out, instance);
    }
}

// ---------------------------------------------------------------------------
//  State and the connection.
// ---------------------------------------------------------------------------

static void tell(Bulk* bulk, BulkEventKind kind, int request)
{
    BulkEvent event;
    event.kind = kind;
    event.request = request;
    bulk->events.push_back(event);
}

static void set_state(Bulk* bulk, BulkState state, const std::string& error)
{
    if (bulk->status.state != state || bulk->status.error != error)
    {
        bulk->status.state = state;
        bulk->status.error = error;
        tell(bulk, BulkEventKind::STATE, -1);
    }
}

// Every value is bad from here on, and every request is told once.
static void go_bad(Bulk* bulk)
{
    bulk->told_bad = true;
    for (BulkLeaf& leaf : bulk->now.leaves)
    {
        leaf.value.good = false;
    }
    for (size_t i = 0; i < bulk->now.requests.size(); i++)
    {
        tell(bulk, BulkEventKind::UPDATED, (int)i);
    }
    for (BulkRate& rate : bulk->now.rates)
    {
        rate.due_ms = plc_monotonic_ms(); // a slow one must not stay bad until its turn
    }
}

static void go_down(Bulk* bulk, const std::string& reason)
{
    abcip_drop(&bulk->plc);
    bulk->plc.connected = 0;
    bulk->step = BulkStep::DOWN;
    bulk->flight = BulkFlight::NONE;
    bulk->retry_ms = plc_monotonic_ms() + RETRY_MS;
    bulk->status.mode = BulkMode::UNKNOWN;
    bulk->status.busy_percent = 0;
    set_state(bulk, BulkState::DOWN, reason);
    if (!bulk->told_bad)
    {
        go_bad(bulk);
    }
}

static void tick_connect(Bulk* bulk)
{
    int result = 0;
    if (bulk->step == BulkStep::DOWN)
    {
        if (plc_monotonic_ms() < bulk->retry_ms)
        {
            return;
        }
        bulk->step = BulkStep::CONNECT;
        set_state(bulk, BulkState::CONNECTING, bulk->status.error);
        result = abcip_connect_begin(&bulk->plc);
    }
    else
    {
        result = abcip_connect_poll(&bulk->plc);
    }

    if (result < 0)
    {
        go_down(bulk, plc_last_error());
    }
    else if (result == 1)
    {
        bulk->plc.connected = 1;
        bulk->limit = abcip_max_message(&bulk->plc);
        bulk->old_plc = false;
        bulk->ids_refused = false;
        bulk->markers_doubted = false;
        bulk->read_ms = plc_monotonic_ms();
        bulk->list_sizes = true;
        bulk->refused_whole.clear();
        bulk->definitions.clear();
        bulk->lookup_started_ms = plc_monotonic_ms();
        bulk->step = BulkStep::IDENTITY;
        set_state(bulk, BulkState::LOOKING_UP, bulk->status.error);
        send_lookup(bulk);
    }
}

// Sends bulk->message.
static void send(Bulk* bulk, BulkFlight flight)
{
    bulk->flight = flight;
    bulk->sent_us = clock_us();
    if (abcip_request_begin(&bulk->plc, bulk->message.data(), (int)bulk->message.size()) < 0)
    {
        go_down(bulk, plc_last_error());
    }
}

// ---------------------------------------------------------------------------
//  The lookup: the change markers, every wanted tag's number and type, the definitions of the
//  structures among them, and the markers again. Only then is anything believed.
// ---------------------------------------------------------------------------

static void start_lookup(Bulk* bulk, int pause_ms)
{
    bulk->step = BulkStep::PAUSE;
    bulk->flight = BulkFlight::NONE;
    bulk->pause_until_ms = plc_monotonic_ms() + pause_ms;
    bulk->lookup_started_ms = plc_monotonic_ms();
    bulk->large_read = -1;
    bulk->flying.clear();
    set_state(bulk, BulkState::LOOKING_UP, bulk->status.error);
}

static void begin_lookup(Bulk* bulk)
{
    bulk->want_lookup = false;
    bulk->lookup_requests = (int)bulk->now.requests.size();
    bulk->status.lookups++;
    bulk->lookup_began_ms = plc_monotonic_ms();
    bulk->status.by_name = bulk->old_plc || bulk->ids_refused;
    bulk->markers.clear();
    bulk->step = BulkStep::MARKERS;
    if (bulk->status.by_name)
    {
        find_scopes(bulk);
    }
}

// Tries again later. The time it has taken so far keeps counting.
static void fail_lookup(Bulk* bulk, const std::string& reason, int pause_ms)
{
    bulk->ids_refused = false;
    bulk->step = BulkStep::PAUSE;
    bulk->pause_until_ms = plc_monotonic_ms() + pause_ms;
    set_state(bulk, BulkState::LOOKING_UP, reason);
}

static void send_lookup(Bulk* bulk)
{
    std::vector<uint8_t>& message = bulk->message;
    message.clear();
    switch (bulk->step)
    {
        case BulkStep::IDENTITY:
            message.assign(ASK_IDENTITY, ASK_IDENTITY + sizeof(ASK_IDENTITY));
            break;

        case BulkStep::MARKERS:
        case BulkStep::MARKERS_AGAIN:
            message.assign(ASK_MARKERS, ASK_MARKERS + sizeof(ASK_MARKERS));
            break;

        case BulkStep::TAGS:
            send_list(bulk);
            return;

        case BulkStep::DEFINITION_SIZE: // [PM 47]
            put_definition_size_request(message, bulk->queue[bulk->queue_at]);
            break;

        case BulkStep::DEFINITION:
            put_definition_request(message, bulk->queue[bulk->queue_at],
                                   bulk->definitions[bulk->queue[bulk->queue_at]].bytes,
                                   (uint32_t)bulk->definition_data.size());
            break;

        case BulkStep::DOWN:
        case BulkStep::CONNECT:
        case BulkStep::PAUSE:
        case BulkStep::PLAN:
        case BulkStep::READ:
            return;
    }
    send(bulk, BulkFlight::LOOKUP);
}

static void take_lookup(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size)
{
    switch (bulk->step)
    {
        case BulkStep::IDENTITY:
            take_identity(bulk, status, data, size);
            break;
        case BulkStep::MARKERS:
        case BulkStep::MARKERS_AGAIN:
            take_markers(bulk, status, data, size);
            break;
        case BulkStep::TAGS:
            take_list(bulk, status, ext, data, size);
            break;
        case BulkStep::DEFINITION_SIZE:
            take_definition_size(bulk, status, data, size);
            break;
        case BulkStep::DEFINITION:
            take_definition(bulk, status, data, size);
            break;
        case BulkStep::DOWN:
        case BulkStep::CONNECT:
        case BulkStep::PAUSE:
        case BulkStep::PLAN:
        case BulkStep::READ:
            break;
    }
}

// Vendor, type, product, revision, status, serial number, name [proto 13.1].
static void take_identity(Bulk* bulk, int status, const uint8_t* data, int size)
{
    if (status == STATUS_OK && size >= 10)
    {
        bulk->old_plc = data[6] < OLD_REVISION;
        take_mode(bulk, status, data, size);
    }
    bulk->lookup_started_ms = plc_monotonic_ms();
    begin_lookup(bulk);
}

// The count that comes with the markers is not to be trusted: the manual's example says 2, and has
// all five [PM 55].
static bool has_markers(const uint8_t* data, int size)
{
    constexpr int PLACES[][2] = { { 2, 1 }, { 8, 2 }, { 14, 3 }, { 22, 4 }, { 30, 10 } };
    if (size >= 2 && get_u16(data) == 5)
    {
        return true;
    }
    bool all = size == 38;
    for (const int* place : PLACES)
    {
        all = all && get_u16(data + place[0]) == place[1] && get_u16(data + place[0] + 2) == 0;
    }
    return all;
}

// The markers as one string to compare with the last one. Empty: a download is under way.
static std::string read_markers(int status, const uint8_t* data, int size, bool& refused)
{
    refused = false;
    if (status == STATUS_STATE_CONFLICT) // CPU Lock: nothing can change while it lasts [PM 56]
    {
        return LOCKED;
    }
    if (status == STATUS_UNKNOWN_PATH)
    {
        return "";
    }
    if (status != STATUS_OK || !has_markers(data, size))
    {
        refused = true;
        return "";
    }
    return std::string((const char*)data, (size_t)size);
}

static void take_markers(Bulk* bulk, int status, const uint8_t* data, int size)
{
    bool refused = false;
    std::string markers = read_markers(status, data, size, refused);
    int64_t waited = plc_monotonic_ms() - bulk->lookup_started_ms;
    if (refused)
    {
        bulk->markers_doubted = false;
        bulk->ids_refused = true; // without them an old number could be another tag
        begin_lookup(bulk);
        return;
    }
    // "Path unknown" means a download is running [PM 54], but a PLC without the markers might say
    // the same. If its tags can be listed it is not a download. Asked again now and then.
    if (markers.empty() && (bulk->markers_doubted || waited > MARKERS_GIVE_UP_MS))
    {
        bulk->markers_doubted = true;
        bulk->ids_refused = true;
        begin_lookup(bulk);
        return;
    }
    if (markers.empty())
    {
        fail_lookup(bulk, "a program download is in progress", DOWNLOAD_PAUSE_MS);
        return;
    }

    bulk->markers_doubted = false;
    if (bulk->step == BulkStep::MARKERS)
    {
        bulk->markers = markers;
        if (bulk->refused_markers != markers)
        {
            bulk->refused_whole.clear();
            bulk->refused_markers = markers;
        }
        find_scopes(bulk);
        return;
    }
    if (markers != bulk->markers) // it changed while we looked
    {
        begin_lookup(bulk);
        return;
    }
    begin_plan(bulk);
}

// "\Main.Motor.Speed" or "Program:Main.Motor.Speed" -> "Program:Main", "Motor", and where the rest
// of the name starts.
static void split_name(const std::string& name, std::string& scope, std::string& base, size_t& end)
{
    size_t start = 0;
    scope.clear();
    bool studio = !name.empty() && name[0] == '\\';
    if (studio || name_is(name.substr(0, 8), "Program:"))
    {
        size_t dot = name.find('.');
        if (dot != std::string::npos)
        {
            scope = studio ? "Program:" + name.substr(1, dot - 1) : name.substr(0, dot);
            start = dot + 1;
        }
    }
    end = name.find_first_of(".[", start);
    if (end == std::string::npos)
    {
        end = name.size();
    }
    base = name.substr(start, end - start);
}

// known: the scopes so far, by lower-case name.
static void want_symbol(Bulk* bulk, std::unordered_map<std::string, int>& known,
                        const std::string& scope, const std::string& base)
{
    std::string scope_key = lower(scope);
    auto entry = known.find(scope_key);
    if (entry == known.end())
    {
        entry = known.emplace(scope_key, (int)bulk->scopes.size()).first;
        bulk->scopes.push_back(scope);
        bulk->scope_wanted.push_back(0);
    }
    BulkSymbol symbol;
    symbol.name = base;
    symbol.in_program = !scope.empty();
    if (bulk->symbols.emplace(scope_key + "." + lower(base), symbol).second)
    {
        bulk->scope_wanted[entry->second]++;
    }
}

// Works out which tags to look for, and where.
static void find_scopes(Bulk* bulk)
{
    bulk->symbols.clear();
    bulk->definitions.clear();
    bulk->scopes.clear();
    bulk->scope_wanted.clear();
    bulk->queue.clear();
    bulk->queue_at = 0;
    std::unordered_map<std::string, int> known;
    for (int i = 0; i < bulk->lookup_requests; i++)
    {
        std::string scope;
        std::string base;
        size_t end = 0;
        split_name(bulk->now.requests[i].name, scope, base, end);
        if (base.empty())
        {
            continue;
        }

        want_symbol(bulk, known, scope, base);
        if (!scope.empty())
        {
            want_symbol(bulk, known, "", scope); // for the spelling of the program's name
        }
    }
    bulk->scope = 0;
    bulk->list_from = 0;
    bulk->step = BulkStep::TAGS;
    if (bulk->scopes.empty())
    {
        next_definition(bulk);
    }
}

// Get_Instance_Attribute_List on the Symbol class [PM 41], with the array dimensions besides.
static void send_list(Bulk* bulk)
{
    put_list_request(bulk->message, bulk->scopes[bulk->scope], bulk->list_from, bulk->list_sizes);
    send(bulk, BulkFlight::LOOKUP);
}

// sizes: with attribute 8, the array dimensions.
static void put_list_request(std::vector<uint8_t>& message, const std::string& scope,
                             uint32_t from, bool sizes)
{
    std::vector<uint8_t> path;
    if (!scope.empty())
    {
        size_t length = std::min(scope.size(), (size_t)255);
        put_u8(path, 0x91);
        put_u8(path, (unsigned)length);
        path.insert(path.end(), scope.begin(), scope.begin() + length);
        if (length % 2 != 0)
        {
            put_u8(path, 0);
        }
    }
    put_instance_path(path, 0x6B, from);

    put_u8(message, LIST_INSTANCES);
    put_u8(message, (unsigned)(path.size() / 2));
    message.insert(message.end(), path.begin(), path.end());
    put_u16(message, sizes ? 3 : 2);
    put_u16(message, 1); // name
    put_u16(message, 2); // type
    if (sizes)
    {
        put_u16(message, 8);
    }
}

// Takes the entry at at and moves on. False if it reaches past the end.
static bool take_list_entry(const uint8_t* data, size_t size, size_t& at, bool sizes,
                            BulkSymbol& entry)
{
    size_t tail = sizes ? 14 : 2;
    if (at + 6 > size || at + 6 + get_u16(data + at + 4) + tail > size)
    {
        return false;
    }
    size_t length = get_u16(data + at + 4);
    entry.instance = get_u32(data + at);
    entry.name.assign((const char*)data + at + 6, length);
    at += 6 + length;
    entry.type = get_u16(data + at);
    for (int i = 0; i < 3; i++)
    {
        entry.dimensions[i] = sizes ? get_u32(data + at + 2 + (size_t)i * 4) : 0;
    }
    at += tail;
    return true;
}

static void take_list(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size)
{
    bool in_program = !bulk->scopes[bulk->scope].empty();
    if (status != STATUS_OK && status != STATUS_MORE)
    {
        if (bulk->list_sizes && status != STATUS_UNKNOWN_PATH && status != STATUS_SEGMENT)
        {
            bulk->list_sizes = false; // perhaps it does not know attribute 8
            return;
        }
        if (in_program) // no such program: its tags are simply not found
        {
            next_scope(bulk);
            return;
        }
        char text[160];
        abcip_status_text(status, ext, text, (int)sizeof(text));
        fail_lookup(bulk,
                    bulk->markers_doubted ? "a program download is in progress"
                                          : std::string("can't list the tags: ") + text,
                    LOOKUP_PAUSE_MS);
        return;
    }

    std::string prefix = lower(bulk->scopes[bulk->scope]) + ".";
    size_t at = 0;
    uint32_t last = 0;
    bool any = false;
    BulkSymbol listed;
    listed.found = true;
    listed.in_program = in_program;
    while (at < (size_t)size)
    {
        if (!take_list_entry(data, (size_t)size, at, bulk->list_sizes, listed))
        {
            go_down(bulk, std::string("plc '") + bulk->plc.name + "': malformed list of tags");
            return;
        }
        auto wanted = bulk->symbols.find(prefix + lower(listed.name));
        if (wanted != bulk->symbols.end() && !wanted->second.found)
        {
            wanted->second = listed;
            bulk->scope_wanted[bulk->scope]--;
        }
        last = listed.instance;
        any = true;
    }

    if (status == STATUS_OK || bulk->scope_wanted[bulk->scope] == 0)
    {
        next_scope(bulk);
        return;
    }
    if (!any || last < bulk->list_from || last == 0xFFFFFFFF)
    {
        go_down(bulk, std::string("plc '") + bulk->plc.name + "': the list of tags goes nowhere");
        return;
    }
    bulk->list_from = last + 1;
}

static void next_scope(Bulk* bulk)
{
    bulk->scope++;
    bulk->list_from = 0;
    if (bulk->scope < bulk->scopes.size())
    {
        return;
    }
    for (const auto& entry : bulk->symbols)
    {
        if (entry.second.found)
        {
            want_definition(bulk, entry.second.type);
        }
    }
    next_definition(bulk);
}

static void want_definition(Bulk* bulk, uint16_t type)
{
    if ((type & TYPE_STRUCTURE) == 0 || (type & TYPE_SYSTEM) != 0)
    {
        return;
    }
    uint16_t id = type & TYPE_ID_MASK;
    if (bulk->definitions.emplace(id, BulkDefinition()).second)
    {
        bulk->queue.push_back(id);
    }
}

// To the next definition not fetched yet, or on when there is none.
static void next_definition(Bulk* bulk)
{
    bulk->definition_data.clear();
    if (bulk->queue_at < bulk->queue.size())
    {
        bulk->step = BulkStep::DEFINITION_SIZE;
    }
    else if (bulk->status.by_name)
    {
        begin_plan(bulk);
    }
    else
    {
        bulk->step = BulkStep::MARKERS_AGAIN;
    }
}

// [PM 47]
static void put_definition_size_request(std::vector<uint8_t>& message, uint16_t id)
{
    put_u8(message, GET_ATTRIBUTE_LIST);
    put_u8(message, 3);
    put_instance_path(message, 0x6C, id);
    put_u16(message, 4);
    put_u16(message, 4); // the definition's size, in 32-bit words
    put_u16(message, 5); // the structure's size, in bytes
    put_u16(message, 2); // how many members
    put_u16(message, 1); // the handle
}

// The rest of it, from the bytes already here on [PM 50].
static void put_definition_request(std::vector<uint8_t>& message, uint16_t id, uint32_t bytes,
                                   uint32_t have)
{
    put_u8(message, READ_TAG);
    put_u8(message, 3);
    put_instance_path(message, 0x6C, id);
    put_u32(message, have);
    put_u16(message, std::min(bytes - have, (uint32_t)0xFFFF));
}

static void take_definition_size(Bulk* bulk, int status, const uint8_t* data, int size)
{
    BulkDefinition& definition = bulk->definitions[bulk->queue[bulk->queue_at]];
    if (!parse_definition_size(definition, status, data, size))
    {
        definition.error = "the PLC does not give its definition";
        bulk->queue_at++;
        next_definition(bulk);
        return;
    }
    bulk->step = BulkStep::DEFINITION;
}

static bool parse_definition_size(BulkDefinition& definition, int status, const uint8_t* data,
                                  int size)
{
    uint32_t words = 0;
    int found = 0;
    size_t at = 2;
    size_t end = (size_t)size;
    while (status == STATUS_OK && at + 4 <= end)
    {
        uint16_t attribute = get_u16(data + at);
        bool good = get_u16(data + at + 2) == 0;
        size_t width = attribute == 4 || attribute == 5 ? 4 : 2;
        at += 4;
        if (!good || at + width > end)
        {
            break;
        }
        uint32_t value = width == 4 ? get_u32(data + at) : get_u16(data + at);
        at += width;
        found++;
        switch (attribute)
        {
            case 1:
                definition.handle = (uint16_t)value;
                break;
            case 2:
                definition.member_count = value;
                break;
            case 4:
                words = value;
                break;
            case 5:
                definition.size = value;
                break;
        }
    }

    bool sane = found == 4 && words >= 6 && words <= MAX_DEFINITION / 4 && definition.size > 0 &&
                definition.size <= MAX_STRUCTURE;
    definition.bytes = sane ? words * 4 - 23 : 0; // [PM 48]
    return sane;
}

static void take_definition(Bulk* bulk, int status, const uint8_t* data, int size)
{
    BulkDefinition& definition = bulk->definitions[bulk->queue[bulk->queue_at]];
    std::vector<uint8_t>& whole = bulk->definition_data;
    bool good = (status == STATUS_OK || status == STATUS_MORE) && size > 0 &&
                whole.size() + (size_t)size <= definition.bytes;
    if (good)
    {
        whole.insert(whole.end(), data, data + size);
        if (status == STATUS_MORE && whole.size() < definition.bytes)
        {
            return; // from where this one ended. The manual's "+ 1" would skip a byte [PM 48]
        }
        definition.error = parse_definition(definition, whole);
    }
    else
    {
        definition.error = "the PLC does not give its definition";
    }

    for (const BulkMember& member : definition.members)
    {
        want_definition(bulk, member.type);
    }
    bulk->queue_at++;
    next_definition(bulk);
}

// Eight bytes a member, then the structure's name, then the members' [PM 49-51]. Returns what is
// wrong with it, or nothing.
static std::string parse_definition(BulkDefinition& definition, const std::vector<uint8_t>& data)
{
    size_t count = definition.member_count;
    size_t at = count * 8;
    if (count == 0 || at >= data.size())
    {
        return "its definition makes no sense";
    }

    std::vector<std::string> names;
    while (names.size() < count + 1)
    {
        size_t end = at;
        while (end < data.size() && data[end] != 0)
        {
            end++;
        }
        if (at >= data.size())
        {
            return "its definition lacks member names";
        }
        names.emplace_back((const char*)data.data() + at, end - at);
        at = end + 1;
    }
    definition.name = names[0].substr(0, names[0].find(';'));

    std::vector<BulkMember> members(count);
    for (size_t i = 0; i < count; i++)
    {
        const uint8_t* entry = data.data() + i * 8;
        BulkMember& member = members[i];
        member.name = names[i + 1];
        member.info = get_u16(entry);
        member.type = get_u16(entry + 2);
        member.offset = get_u32(entry + 4);
        member.hidden = member.name.empty() || member.name.compare(0, 10, "ZZZZZZZZZZ") == 0 ||
                        member.name.compare(0, 2, "__") == 0;
    }

    const BulkMember& first = members[0];
    if (count == 2 && first.type == CIP_DINT && first.offset == 0 && name_is(first.name, "LEN") &&
        members[1].type == (0x2000 | CIP_SINT) && members[1].offset == 4 &&
        name_is(members[1].name, "DATA") && 4 + (uint32_t)members[1].info <= definition.size)
    {
        definition.text_size = members[1].info;
    }
    definition.members.swap(members);
    return "";
}

// ---------------------------------------------------------------------------
//  The plan: every request becomes leaves, and reads with a slot for each leaf.
// ---------------------------------------------------------------------------

static void begin_plan(Bulk* bulk)
{
    bulk->step = BulkStep::PLAN;
    bulk->next = BulkLayout();
    bulk->plan = BulkPlan();
    bulk->next.requests = bulk->now.requests;
    for (BulkRequest& request : bulk->next.requests)
    {
        request.first_leaf = 0;
        request.leaf_count = 0;
        request.type.clear();
        request.error.clear();
        request.problem = BulkProblem::NONE;
        request.note.clear();
    }
    bulk->next.states.assign(bulk->next.requests.size(), BulkRequestState());
}

// A slice of the planning, so that a great many tags do not hold up the caller's loop.
static void tick_plan(Bulk* bulk)
{
    int64_t stop_us = clock_us() + PLAN_SLICE_US;
    BulkPlan& plan = bulk->plan;
    switch (plan.stage)
    {
        case BulkPlanStage::REQUESTS:
            while (plan.at < (size_t)bulk->lookup_requests)
            {
                plan_request(bulk, (int)plan.at++);
                if (clock_us() >= stop_us)
                {
                    return;
                }
            }
            weigh_structures(plan);
            break;

        case BulkPlanStage::STRUCTURES:
            while (plan.at < plan.structures.size())
            {
                place_structure(bulk, plan.structures[plan.at++]);
                if (plan.at % PLAN_LOOK_EVERY == 0 && clock_us() >= stop_us)
                {
                    return;
                }
            }
            break;

        case BulkPlanStage::SINGLES:
            while (plan.at < plan.singles.size())
            {
                place_single(bulk, plan.at++);
                if (plan.at % PLAN_LOOK_EVERY == 0 && clock_us() >= stop_us)
                {
                    return;
                }
            }
            break;

        case BulkPlanStage::SLOTS:
            while (plan.at < bulk->next.slots.size())
            {
                place_slot(bulk, bulk->next.slots[plan.at++]);
                if (plan.at % PLAN_LOOK_EVERY == 0 && clock_us() >= stop_us)
                {
                    return;
                }
            }
            break;

        case BulkPlanStage::TIDY: // with very many tags this takes a while: a tick for each
            if (!plan.single_by_name.empty())
            {
                plan.single_by_name.clear();
                return;
            }
            if (!plan.structure_by_name.empty())
            {
                plan.structure_by_name.clear();
                plan.structures.clear();
                return;
            }
            plan.singles.clear();
            break;

        case BulkPlanStage::FINISH:
            finish_plan(bulk);
            return;
    }
    plan.stage = (BulkPlanStage)((int)plan.stage + 1);
    plan.at = 0;
}

static void finish_plan(Bulk* bulk)
{
    // Asked for while this lookup was under way: they wait for the next one.
    for (size_t i = bulk->next.requests.size(); i < bulk->now.requests.size(); i++)
    {
        bulk->next.requests.push_back(bulk->now.requests[i]);
        bulk->next.states.push_back(BulkRequestState());
    }

    group_slots(bulk->next);
    for (const BulkRead& read : bulk->next.reads)
    {
        int last = -1;
        for (int i = 0; i < read.slot_count; i++)
        {
            int request = bulk->next.leaves[bulk->next.slots[read.first_slot + i].leaf].request;
            if (request != last)
            {
                if (bulk->next.states[request].reads == 0)
                {
                    bulk->next.rates[read.rate].requests.push_back(request);
                }
                bulk->next.states[request].reads++;
                last = request;
            }
        }
    }

    std::swap(bulk->now, bulk->next);
    bulk->next = BulkLayout();
    bulk->symbols.clear();
    bulk->step = BulkStep::READ;
    bulk->lookup_done_ms = plc_monotonic_ms();
    bulk->lookup_took_ms = bulk->lookup_done_ms - bulk->lookup_began_ms;
    bulk->mode_due_ms = bulk->lookup_done_ms + MODE_MS;
    bulk->rate_turn = 0;
    bulk->large_read = -1;
    bulk->told_bad = false;
    bulk->read_ms = bulk->lookup_done_ms;
    for (BulkRate& rate : bulk->now.rates)
    {
        rate.due_ms = bulk->lookup_done_ms;
    }
    tell(bulk, BulkEventKind::LAYOUT, -1);
    set_state(bulk, BulkState::READING, "");
}

// Puts the slots of each read side by side: a bit may have joined a read long after it was
// planned. Their order within a read stays, so those of one request stay together.
static void group_slots(BulkLayout& layout)
{
    for (BulkRead& read : layout.reads)
    {
        read.slot_count = 0;
    }
    bool sorted = true;
    for (size_t i = 0; i < layout.slots.size(); i++)
    {
        layout.reads[layout.slots[i].read].slot_count++;
        sorted = sorted && (i == 0 || layout.slots[i].read >= layout.slots[i - 1].read);
    }
    std::vector<int> next(layout.reads.size());
    int first = 0;
    for (size_t i = 0; i < layout.reads.size(); i++)
    {
        layout.reads[i].first_slot = first;
        next[i] = first;
        first += layout.reads[i].slot_count;
    }
    if (sorted)
    {
        return;
    }
    std::vector<BulkSlot> grouped(layout.slots.size());
    for (const BulkSlot& slot : layout.slots)
    {
        grouped[next[slot.read]++] = slot;
    }
    layout.slots.swap(grouped);
}

// An array of DWORD is what the PLC makes of an array of BOOL.
static std::string atomic_name(uint16_t type, bool array)
{
    return array && (type & 0xFF) == CIP_DWORD ? "BOOL" : abcip_cip_type_name(type & 0xFF);
}

// "DINT", "REAL[4,8]", or a UDT's name.
static std::string target_type(const Bulk* bulk, const BulkTarget& target)
{
    if (target.bit >= 0)
    {
        return "BOOL";
    }

    bool array = target.dimension_count > 0;
    bool structure = (target.type & TYPE_STRUCTURE) != 0;
    std::string text;
    if (structure)
    {
        auto entry = bulk->definitions.find(target.type & TYPE_ID_MASK);
        bool named = entry != bulk->definitions.end() && !entry->second.name.empty();
        text = named ? entry->second.name : "a structure";
    }
    else
    {
        text = atomic_name(target.type, array);
    }
    bool bits = !structure && array && (target.type & 0xFF) == CIP_DWORD;
    for (int d = 0; d < target.dimension_count; d++)
    {
        uint64_t size =
            (uint64_t)target.dimensions[d] * (bits && d == target.dimension_count - 1 ? 32 : 1);
        text += d == 0 ? "[" : ",";
        text += size > 0 ? std::to_string(size) : ""; // a PLC that does not tell
    }
    return array ? text + "]" : text;
}

static void plan_request(Bulk* bulk, int index)
{
    BulkRequest& request = bulk->next.requests[index];
    request.first_leaf = (int)bulk->next.leaves.size();
    bulk->plan_work = 0;
    bulk->plan_reads = 0;
    BulkTarget target;
    BulkReason reason;
    if (find_target(bulk, request.name, target, reason))
    {
        request.type = target_type(bulk, target);
        expand(bulk, index, target, 0);
    }
    request.leaf_count = (int)bulk->next.leaves.size() - request.first_leaf;
    if (request.leaf_count == 0 && reason.text.empty())
    {
        fail(reason, BulkProblem::UNUSABLE,
             request.note.empty() ? "there is nothing in it to read" : request.note);
    }
    request.problem = reason.problem;
    request.error = reason.text;
}

static bool fail(BulkReason& reason, BulkProblem problem, const std::string& text)
{
    reason.problem = problem;
    reason.text = text;
    return false;
}

// Follows the name from the tag through indexes and members.
// 0 for a structure without a usable definition.
static uint32_t element_size(const Bulk* bulk, uint16_t type)
{
    if ((type & TYPE_STRUCTURE) == 0)
    {
        return (uint32_t)type_size((uint8_t)type);
    }
    auto entry = bulk->definitions.find(type & TYPE_ID_MASK);
    return entry == bulk->definitions.end() ? 0 : entry->second.size;
}

static bool find_target(Bulk* bulk, const std::string& name, BulkTarget& target,
                        BulkReason& reason)
{
    std::string scope;
    std::string base;
    size_t at = 0;
    split_name(name, scope, base, at);
    auto entry = bulk->symbols.find(lower(scope) + "." + lower(base));
    if (base.empty())
    {
        return fail(reason, BulkProblem::UNUSABLE, "its name makes no sense");
    }
    if (entry == bulk->symbols.end() || !entry->second.found)
    {
        return fail(reason, BulkProblem::NOT_FOUND,
                    "there is no such tag in the PLC, or it allows no access from outside");
    }
    const BulkSymbol& symbol = entry->second;
    if ((symbol.type & TYPE_SYSTEM) != 0)
    {
        return fail(reason, BulkProblem::UNUSABLE, "it is a system tag");
    }

    if (!scope.empty())
    {
        target.name = bulk->symbols["." + lower(scope)].name + "."; // the program's own name
    }
    target.name += symbol.name;
    target.wire = target.name;
    // The manual gives numbers for controller tags only.
    bulk->plan_by_number = !bulk->status.by_name && scope.empty();
    bulk->plan_instance = symbol.instance;
    target.type = symbol.type;
    target.dimension_count = (symbol.type >> TYPE_DIMENSION_SHIFT) & 3;
    memcpy(target.dimensions, symbol.dimensions, sizeof(target.dimensions));

    while (at < name.size())
    {
        if (target.bit >= 0)
        {
            return fail(reason, BulkProblem::UNUSABLE, "a bit has nothing inside it");
        }
        bool ok = name[at] == '['
                      ? step_index(target, name, at, element_size(bulk, target.type), reason)
                      : step_member(bulk, target, name, at, reason);
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

// "[3]" or "[1,2,3]".
static bool step_index(BulkTarget& target, const std::string& name, size_t& at,
                       uint32_t element_size, BulkReason& reason)
{
    uint64_t index[3] = {};
    int count = 0;
    size_t i = at + 1;
    for (;;)
    {
        size_t start = i;
        while (i < name.size() && name[i] >= '0' && name[i] <= '9' && i - start < 10)
        {
            index[count] = index[count] * 10 + (uint64_t)(name[i] - '0');
            i++;
        }
        count++;
        if (i == start || i >= name.size() || (name[i] != ',' && name[i] != ']') ||
            (name[i] == ',' && count == 3))
        {
            return fail(reason, BulkProblem::UNUSABLE, "its index makes no sense");
        }
        if (name[i++] == ']')
        {
            break;
        }
    }
    if (i < name.size() && name[i] != '.')
    {
        return fail(reason, BulkProblem::UNUSABLE, "its name makes no sense");
    }
    if (count != target.dimension_count)
    {
        return fail(reason, BulkProblem::NOT_FOUND,
                    target.dimension_count == 0 ? "it is not an array"
                                                : "it does not have that many dimensions");
    }

    bool bits = (target.type & TYPE_STRUCTURE) == 0 && (target.type & 0xFF) == CIP_DWORD;
    uint64_t flat = 0;
    for (int d = 0; d < count; d++)
    {
        uint64_t size = (uint64_t)target.dimensions[d] * (bits && d == count - 1 ? 32 : 1);
        if (target.dimensions[d] != 0 && index[d] >= size)
        {
            return fail(reason, BulkProblem::NOT_FOUND, "its index is past the end of the array");
        }
        flat = flat * size + index[d];
    }
    target.array_wire = count == 1 && !bits ? target.wire : "";
    target.element = (uint32_t)flat;
    target.offset += (uint32_t)(bits ? flat / 32 * 4 : flat * element_size);
    target.name += "[" + std::to_string(index[0]);
    for (int d = 1; d < count; d++)
    {
        target.name += "," + std::to_string(index[d]);
    }
    target.name += "]";
    if (bits) // 32 BOOLs to each element
    {
        target.bit = (int)(index[count - 1] % 32);
        index[count - 1] /= 32;
    }
    target.wire += "[" + std::to_string(index[0]);
    for (int d = 1; d < count; d++)
    {
        target.wire += "," + std::to_string(index[d]);
    }
    target.wire += "]";
    target.dimension_count = 0;
    at = i;
    return true;
}

// ".Speed", or ".5" for a bit.
static bool step_member(Bulk* bulk, BulkTarget& target, const std::string& name, size_t& at,
                        BulkReason& reason)
{
    size_t end = name.find_first_of(".[", at + 1);
    std::string part = name.substr(at + 1, end == std::string::npos ? end : end - at - 1);
    at = end == std::string::npos ? name.size() : end;
    if (part.empty() || target.dimension_count != 0)
    {
        return fail(reason, BulkProblem::UNUSABLE,
                    part.empty() ? "its name makes no sense"
                                 : "it is an array, and needs an index");
    }

    if ((target.type & TYPE_STRUCTURE) == 0)
    {
        uint8_t type = (uint8_t)target.type;
        bool number =
            part.size() <= 2 && part.find_first_not_of("0123456789") == std::string::npos;
        int bit = number ? atoi(part.c_str()) : 0;
        if (!number || type == CIP_BOOL || leaf_type(type) != BulkType::INTEGER ||
            bit >= type_size(type) * 8)
        {
            return fail(reason, BulkProblem::NOT_FOUND, "there is no '" + part + "' in it");
        }
        target.name += "." + std::to_string(bit);
        target.bit = bit;
        return true;
    }

    auto entry = bulk->definitions.find(target.type & TYPE_ID_MASK);
    if (entry == bulk->definitions.end() || !entry->second.error.empty())
    {
        return fail(reason, BulkProblem::UNUSABLE,
                    entry == bulk->definitions.end() ? "it is a system structure"
                                                     : entry->second.error);
    }
    const BulkDefinition& definition = entry->second;
    for (const BulkMember& member : definition.members)
    {
        if (name_is(member.name, part))
        {
            BulkAround around;
            around.wire_len = target.wire.size();
            around.id = target.type & TYPE_ID_MASK;
            around.offset = target.offset;
            around.array_len = target.array_wire.size();
            around.element = target.element;
            target.around.push_back(around);
            target.offset = member.offset;
            bool packed = (member.type & TYPE_STRUCTURE) == 0 &&
                          ((member.type >> TYPE_DIMENSION_SHIFT) & 3) == 0 &&
                          (uint8_t)member.type == CIP_BOOL;
            target.packed = packed ? member.info : -1;
            target.name += "." + member.name;
            target.wire += "." + member.name;
            target.type = member.type;
            target.dimension_count = (member.type >> TYPE_DIMENSION_SHIFT) & 3;
            target.dimensions[0] = member.info;
            target.dimensions[1] = target.dimensions[2] = 1; // arrays in a UDT have one dimension
            target.array_wire.clear();
            return true;
        }
    }
    return fail(reason, BulkProblem::NOT_FOUND, "there is no '" + part + "' in it");
}

static uint64_t element_count(const BulkTarget& target)
{
    uint64_t count = 1;
    for (int d = 0; d < target.dimension_count; d++)
    {
        count *= target.dimensions[d];
        if (count > MAX_LEAVES)
        {
            return (uint64_t)MAX_LEAVES + 1; // no need to know by how much
        }
    }
    return count;
}

// "[1,2]" for the flat element number.
static std::string element_text(const BulkTarget& target, uint64_t element)
{
    uint64_t index[3] = {};
    for (int d = target.dimension_count - 1; d >= 0; d--)
    {
        index[d] = d == 0 ? element : element % target.dimensions[d];
        element /= target.dimensions[d];
    }
    std::string text = "[" + std::to_string(index[0]);
    for (int d = 1; d < target.dimension_count; d++)
    {
        text += "," + std::to_string(index[d]);
    }
    return text + "]";
}

static void expand(Bulk* bulk, int request, const BulkTarget& target, int depth)
{
    for (int d = 0; d < target.dimension_count; d++)
    {
        if (target.dimensions[d] == 0)
        {
            note(bulk, request, "its size is not known; name the elements one by one");
            return;
        }
    }
    if ((target.type & TYPE_STRUCTURE) == 0)
    {
        expand_atomic(bulk, request, target);
        return;
    }

    uint16_t id = target.type & TYPE_ID_MASK;
    auto entry = bulk->definitions.find(id);
    if (entry == bulk->definitions.end() || !entry->second.error.empty() || depth >= MAX_DEPTH)
    {
        note(bulk, request,
             target.name + ": " +
                 (entry == bulk->definitions.end() || depth >= MAX_DEPTH
                      ? std::string("structures inside it can't be followed")
                      : entry->second.error));
        return;
    }
    if (reads_whole(bulk, id, 0) && entry->second.text_size >= 0 && target.dimension_count == 0)
    {
        add_single(bulk, request, target, &entry->second);
        return;
    }
    if (reads_whole(bulk, id, 0))
    {
        expand_whole(bulk, request, target, entry->second);
    }
    else
    {
        expand_members(bulk, request, target, entry->second, depth);
    }
}

// Rockwell allows reading a UDT of the user's own in one piece, and no other structure: not
// timers, Add-On Instructions or module tags, nor a UDT with one of them inside [PM 33, 39, 46].
// Strings are of the forbidden kind too, but every client reads them whole and their shape is
// known.
static bool reads_whole(Bulk* bulk, uint16_t id, int depth)
{
    auto entry = bulk->definitions.find(id);
    if (entry == bulk->definitions.end() || !entry->second.error.empty() || depth >= MAX_DEPTH)
    {
        return false;
    }
    BulkDefinition& definition = entry->second;
    if (definition.whole >= 0)
    {
        return definition.whole == 1;
    }
    definition.whole = 0; // also the answer if it turns out to be inside itself
    if (bulk->refused_whole.count(id) != 0)
    {
        return false;
    }
    if (definition.text_size < 0)
    {
        if (id < TEMPLATE_FIRST || id > TEMPLATE_LAST || is_odd_name(definition.name) ||
            is_odd_name(definition.members[0].name))
        {
            return false;
        }
        for (const BulkMember& member : definition.members)
        {
            if ((member.type & TYPE_STRUCTURE) != 0 &&
                !reads_whole(bulk, member.type & TYPE_ID_MASK, depth + 1))
            {
                return false;
            }
        }
    }
    definition.whole = 1;
    return true;
}

static bool is_odd_name(const std::string& name)
{
    return name.compare(0, 2, "__") == 0 || name.find(':') != std::string::npos;
}

static void expand_atomic(Bulk* bulk, int request, const BulkTarget& target)
{
    uint8_t type = (uint8_t)target.type;
    uint32_t size = (uint32_t)type_size(type);
    if (size == 0)
    {
        char text[32];
        snprintf(text, sizeof(text), "type 0x%02X", type);
        note(bulk, request, target.name + " is of a kind that can't be read (" + text + ")");
        return;
    }

    if (target.dimension_count == 0)
    {
        add_single(bulk, request, target, nullptr);
        return;
    }

    uint64_t total = element_count(target);
    uint64_t most =
        std::min((uint64_t)(bulk->limit - DATA_OVERHEAD) / size, (uint64_t)MAX_ELEMENTS);
    bool more = true;
    for (uint64_t start = 0; start < total && more; start += most)
    {
        uint64_t count = std::min(most, total - start);
        int read = add_read(bulk, request, target.wire + element_text(target, start), type,
                            (uint32_t)count, (uint32_t)count * size);
        if (read < 0)
        {
            return;
        }
        for (uint64_t i = 0; i < count && more; i++)
        {
            uint32_t offset = (uint32_t)(i * size);
            if (type != CIP_DWORD)
            {
                more = add_slot(bulk, request, target.name + element_text(target, start + i), type,
                                offset, WHOLE_BYTE, 0);
                continue;
            }
            for (uint32_t bit = 0; bit < 32 && more; bit++)
            {
                std::string name =
                    target.name + "[" + std::to_string((start + i) * 32 + bit) + "]";
                more = add_slot(bulk, request, name, CIP_BOOL, offset + bit / 8,
                                (uint8_t)(bit % 8), 0);
            }
        }
        finish_read(bulk, read);
    }
}

// One value: a plain one, a bit, or a string, whose definition is given. What was asked for
// before, such as the integer a bit is in, is not read twice.
static void add_single(Bulk* bulk, int request, const BulkTarget& target,
                       const BulkDefinition* text)
{
    BulkPlan& plan = bulk->plan;
    uint8_t type = (uint8_t)target.type;
    uint8_t slot_type = text != nullptr ? SLOT_TEXT : target.bit >= 0 ? CIP_BOOL : type;
    uint32_t inside = target.bit >= 0 ? (uint32_t)target.bit / 8 : 0;
    uint8_t bit = target.bit >= 0 ? (uint8_t)(target.bit % 8) : WHOLE_BYTE;
    uint32_t text_size = text != nullptr ? (uint32_t)text->text_size : 0;
    int period_ms = bulk->next.requests[request].period_ms;

    std::string key = target.wire;
    key.append((const char*)&period_ms, sizeof(period_ms));
    auto known = plan.single_by_name.find(key);
    if (known != plan.single_by_name.end())
    {
        bulk->slot_single = known->second;
        add_slot(bulk, request, target.name, slot_type, inside, bit, text_size);
        return;
    }

    BulkSingle single;
    if (!make_path(bulk, request, target.wire, single.path))
    {
        return;
    }
    bulk->slot_single = (int)plan.singles.size();
    if (!add_slot(bulk, request, target.name, slot_type, inside, bit, text_size))
    {
        return;
    }
    single.size = text != nullptr ? text->size : (uint32_t)type_size(type);
    single.type = text != nullptr ? text->handle : type;
    single.definition = text != nullptr ? (uint16_t)(target.type & TYPE_ID_MASK) : (uint16_t)0;
    single.text = text != nullptr;
    single.packed = target.packed;
    single.offset = target.offset;
    single.rate = find_rate(bulk, period_ms);
    single.follows = text == nullptr && !target.array_wire.empty() && !plan.singles.empty() &&
                     plan.array_wire == target.array_wire && plan.next_element == target.element &&
                     plan.singles.back().rate == single.rate;
    single.structure =
        find_structure(bulk, target, period_ms, single.rate, single.offset,
                       single.packed >= 0 ? (uint32_t)single.packed / 8 + 1 : single.size);
    if (single.structure >= 0)
    {
        int64_t alone = ASK_READ + (int64_t)single.path.size() + ANSWER_READ +
                        (single.text ? 2 : 0) + single.size;
        plan.structures[single.structure].cost += single.follows ? single.size : alone;
    }
    plan.array_wire = target.array_wire;
    plan.next_element = target.element + 1;
    plan.single_by_name.emplace(std::move(key), (int)plan.singles.size());
    plan.singles.push_back(std::move(single));
    bulk->plan_reads++;
}

// The innermost structure around a target that may be read whole and fits a message, or -1. One
// larger than a message is left alone: it would come in pieces, and a string or a LINT could be
// half old and half new.
static int find_structure(Bulk* bulk, const BulkTarget& target, int period_ms, int rate,
                          uint32_t offset, uint32_t size)
{
    BulkPlan& plan = bulk->plan;
    int around = -1;
    for (const BulkAround& step : target.around)
    {
        auto entry = bulk->definitions.find(step.id);
        if (entry == bulk->definitions.end() || !reads_whole(bulk, step.id, 0) ||
            entry->second.size > (uint32_t)(bulk->limit - DATA_OVERHEAD))
        {
            around = -1;
            continue;
        }

        std::string key = target.wire.substr(0, step.wire_len);
        std::string wire = key;
        key.append((const char*)&period_ms, sizeof(period_ms));
        auto known = plan.structure_by_name.find(key);
        if (known != plan.structure_by_name.end())
        {
            around = known->second;
            continue;
        }
        BulkStructure structure;
        if (!make_path(bulk, -1, wire, structure.path))
        {
            around = -1;
            continue;
        }
        structure.size = entry->second.size;
        structure.handle = entry->second.handle;
        structure.definition = step.id;
        structure.rate = rate;
        structure.offset = step.offset;
        bool inside =
            around >= 0 && (uint64_t)step.offset + structure.size <= plan.structures[around].size;
        structure.around = inside ? around : -1;
        if (step.array_len > 0 && step.element > 0)
        {
            std::string before =
                wire.substr(0, step.array_len) + "[" + std::to_string(step.element - 1) + "]";
            before.append((const char*)&period_ms, sizeof(period_ms));
            auto previous = plan.structure_by_name.find(before);
            structure.previous = previous != plan.structure_by_name.end() ? previous->second : -1;
        }
        around = (int)plan.structures.size();
        plan.structure_by_name.emplace(std::move(key), around);
        plan.structures.push_back(std::move(structure));
    }
    bool fits = around >= 0 && (uint64_t)offset + size <= plan.structures[around].size;
    return fits ? around : -1;
}

// From the innermost outward: is all of a structure fewer bytes than what was asked for in it?
// Both directions count. A tenth is no real difference, and then the smaller reads win.
static void weigh_structures(BulkPlan& plan)
{
    for (size_t i = plan.structures.size(); i-- > 0;) // one inside another comes after it
    {
        BulkStructure& structure = plan.structures[i];
        int64_t all = ASK_READ + (int64_t)structure.path.size() + ANSWER_READ + 2 + structure.size;
        structure.whole = all * 10 < structure.cost * 9;
        if (structure.around >= 0)
        {
            plan.structures[structure.around].cost += structure.whole ? all : structure.cost;
        }
    }
    for (size_t i = 0; i < plan.structures.size(); i++)
    {
        BulkStructure& structure = plan.structures[i];
        int around = structure.around;
        if (around >= 0 && plan.structures[around].top >= 0)
        {
            structure.top = plan.structures[around].top;
            structure.top_offset = plan.structures[around].top_offset + structure.offset;
        }
        else if (structure.whole)
        {
            structure.top = (int)i;
        }
    }
}

// A read for a structure that is read whole by itself, or a place behind the element before it.
static void place_structure(Bulk* bulk, BulkStructure& structure)
{
    std::vector<BulkStructure>& structures = bulk->plan.structures;
    if (structure.top < 0 || &structures[structure.top] != &structure)
    {
        return;
    }
    if (structure.previous >= 0)
    {
        const BulkStructure& previous = structures[structure.previous];
        if (previous.read >= 0 && previous.definition == structure.definition &&
            grow_read(bulk, previous.read, previous.read_offset + previous.size, structure.size))
        {
            structure.read = previous.read;
            structure.read_offset = previous.read_offset + previous.size;
            return;
        }
    }
    structure.read =
        new_read(bulk, structure.path, structure.rate, structure.handle, structure.size);
    bulk->next.reads[structure.read].structure = true;
    bulk->next.reads[structure.read].definition = structure.definition;
}

static void place_single(Bulk* bulk, size_t index)
{
    std::vector<BulkSingle>& singles = bulk->plan.singles;
    BulkSingle& single = singles[index];
    if (single.structure >= 0 && bulk->plan.structures[single.structure].top >= 0)
    {
        return; // it comes with the structure
    }
    if (single.follows)
    {
        const BulkSingle& previous = singles[index - 1];
        if (previous.read >= 0 && previous.type == single.type &&
            grow_read(bulk, previous.read, previous.read_offset + previous.size, single.size))
        {
            single.read = previous.read;
            single.read_offset = previous.read_offset + previous.size;
            return;
        }
    }
    single.read = new_read(bulk, single.path, single.rate, single.type, single.size);
    bulk->next.reads[single.read].structure = single.text;
    bulk->next.reads[single.read].definition = single.definition;
    bulk->next.reads[single.read].fragmented =
        single.size > (uint32_t)(bulk->limit - DATA_OVERHEAD);
}

static void place_slot(Bulk* bulk, BulkSlot& slot)
{
    if (slot.single < 0)
    {
        return;
    }
    const BulkSingle& single = bulk->plan.singles[slot.single];
    if (single.read >= 0)
    {
        slot.read = single.read;
        slot.offset += single.read_offset;
        return;
    }
    const BulkStructure& inner = bulk->plan.structures[single.structure];
    const BulkStructure& top = bulk->plan.structures[inner.top];
    slot.read = top.read;
    slot.offset += top.read_offset + inner.top_offset + single.offset;
    if (single.packed >= 0) // asked for by itself it is a byte, in the structure a bit
    {
        slot.offset += (uint32_t)single.packed / 8;
        slot.bit = (uint8_t)(single.packed % 8);
    }
}

static int new_read(Bulk* bulk, const std::string& path, int rate, uint16_t type, uint32_t bytes)
{
    BulkRead read;
    read.path = path;
    read.rate = rate;
    read.bytes = bytes;
    read.elements = 1;
    read.type = type;
    int index = (int)bulk->next.reads.size();
    bulk->next.reads.push_back(std::move(read));
    bulk->next.rates[rate].reads.push_back(index);
    return index;
}

// Adds the next element to a read, if the read ends at end and a message still holds it.
static bool grow_read(Bulk* bulk, int index, uint32_t end, uint32_t size)
{
    BulkRead& read = bulk->next.reads[index];
    if (read.bytes != end || read.elements >= MAX_ELEMENTS ||
        read.bytes + size > (uint32_t)(bulk->limit - DATA_OVERHEAD))
    {
        return false;
    }
    read.elements++;
    read.bytes += size;
    return true;
}

static void expand_whole(Bulk* bulk, int request, const BulkTarget& target,
                         const BulkDefinition& definition)
{
    uint64_t total = element_count(target);
    uint64_t room = (uint64_t)(bulk->limit - DATA_OVERHEAD);
    uint64_t most =
        std::max(std::min(room / definition.size, (uint64_t)MAX_ELEMENTS), (uint64_t)1);
    for (uint64_t start = 0; start < total; start += most)
    {
        uint64_t count = std::min(most, total - start);
        std::string wire = target.wire;
        if (target.dimension_count > 0)
        {
            wire += element_text(target, start);
        }
        int read = add_read(bulk, request, wire, definition.handle, (uint32_t)count,
                            (uint32_t)count * definition.size);
        if (read < 0)
        {
            return;
        }
        bulk->next.reads[read].structure = true;
        bulk->next.reads[read].definition = target.type & TYPE_ID_MASK;
        bulk->next.reads[read].fragmented = definition.size > room;

        for (uint64_t i = 0; i < count; i++)
        {
            std::string name = target.name;
            if (target.dimension_count > 0)
            {
                name += element_text(target, start + i);
            }
            uint32_t offset = (uint32_t)i * definition.size;
            if (definition.text_size >= 0)
            {
                add_slot(bulk, request, name, SLOT_TEXT, offset, 0,
                         (uint32_t)definition.text_size);
            }
            else
            {
                flatten(bulk, request, definition, offset, name, 0);
            }
        }
        finish_read(bulk, read);
        if (is_too_much(bulk, request))
        {
            return;
        }
    }
}

// Every visible member of a structure read whole becomes a slot.
static void flatten(Bulk* bulk, int request, const BulkDefinition& definition, uint32_t offset,
                    const std::string& prefix, int depth)
{
    for (const BulkMember& member : definition.members)
    {
        if (is_too_much(bulk, request))
        {
            return;
        }
        if (member.hidden)
        {
            continue;
        }
        bool array = ((member.type >> TYPE_DIMENSION_SHIFT) & 3) != 0;
        uint32_t count = array ? member.info : 1;
        uint8_t type = (uint8_t)member.type;
        const BulkDefinition* inner = nullptr;
        uint64_t size = 0;
        if ((member.type & TYPE_STRUCTURE) != 0)
        {
            auto entry = bulk->definitions.find(member.type & TYPE_ID_MASK);
            if (entry == bulk->definitions.end() || depth >= MAX_DEPTH)
            {
                continue;
            }
            inner = &entry->second;
            size = inner->size;
        }
        else
        {
            size = (uint64_t)type_size(type);
        }

        std::string name = prefix + "." + member.name;
        bool packed = inner == nullptr && type == CIP_BOOL && !array;
        uint64_t reach = packed ? (uint64_t)member.info / 8 + 1 : size * count;
        if (size == 0 || member.offset + reach > definition.size)
        {
            note(bulk, request, name + " can't be read: its place or kind makes no sense");
            continue;
        }

        uint32_t at = offset + member.offset;
        for (uint32_t i = 0; i < count; i++, at += (uint32_t)size)
        {
            std::string leaf = array ? name + "[" + std::to_string(i) + "]" : name;
            bool more = true;
            if (inner != nullptr && inner->text_size >= 0)
            {
                more = add_slot(bulk, request, leaf, SLOT_TEXT, at, 0, (uint32_t)inner->text_size);
            }
            else if (inner != nullptr)
            {
                flatten(bulk, request, *inner, at, leaf, depth + 1);
                more = !is_too_much(bulk, request);
            }
            else if (packed)
            {
                more = add_slot(bulk, request, leaf, CIP_BOOL, at + member.info / 8,
                                (uint8_t)(member.info % 8), 0);
            }
            else if (array && type == CIP_DWORD)
            {
                for (uint32_t bit = 0; bit < 32 && more; bit++)
                {
                    more = add_slot(bulk, request, name + "[" + std::to_string(i * 32 + bit) + "]",
                                    CIP_BOOL, at + bit / 8, (uint8_t)(bit % 8), 0);
                }
            }
            else
            {
                more = add_slot(bulk, request, leaf, type, at, WHOLE_BYTE, 0);
            }
            if (!more)
            {
                return;
            }
        }
    }
}

// The other way: each member by its own name.
static void expand_members(Bulk* bulk, int request, const BulkTarget& target,
                           const BulkDefinition& definition, int depth)
{
    uint64_t total = element_count(target);
    for (uint64_t i = 0; i < total; i++)
    {
        std::string element = target.dimension_count > 0 ? element_text(target, i) : "";
        size_t before = bulk->next.leaves.size();
        for (const BulkMember& member : definition.members)
        {
            if (is_too_much(bulk, request))
            {
                return;
            }
            if (member.hidden)
            {
                continue;
            }
            BulkTarget inner;
            inner.name = target.name + element + "." + member.name;
            inner.wire = target.wire + element + "." + member.name;
            inner.type = member.type;
            inner.dimension_count = (member.type >> TYPE_DIMENSION_SHIFT) & 3;
            inner.dimensions[0] = member.info;
            inner.dimensions[1] = inner.dimensions[2] = 1;
            if (inner.dimension_count == 0 || member.info != 0)
            {
                expand(bulk, request, inner, depth + 1);
            }
        }
        if (bulk->next.leaves.size() == before)
        {
            return; // nothing in the first one, so nothing in any
        }
    }
}

// Counts the work of planning a request, and says when to give up on the rest of it.
static bool is_too_much(Bulk* bulk, int request)
{
    bulk->plan_work++;
    bool too_much = bulk->plan_work > MAX_WORK || bulk->plan_reads >= MAX_READS;
    if (too_much)
    {
        note(bulk, request, "it is too large to take apart; split it up");
    }
    return too_much ||
           (int)bulk->next.leaves.size() - bulk->next.requests[request].first_leaf >= MAX_LEAVES;
}

// -1 when the request has as many as it may.
static int add_leaf(Bulk* bulk, int request, const std::string& name, BulkType type)
{
    std::vector<BulkLeaf>& leaves = bulk->next.leaves;
    if ((int)leaves.size() - bulk->next.requests[request].first_leaf >= MAX_LEAVES)
    {
        note(bulk, request,
             "only its first " + std::to_string(MAX_LEAVES) + " values are read; split it up");
        return -1;
    }
    leaves.emplace_back();
    leaves.back().name = name;
    leaves.back().request = request;
    leaves.back().value.type = type;
    return (int)leaves.size() - 1;
}

static bool add_slot(Bulk* bulk, int request, const std::string& name, uint8_t type,
                     uint32_t offset, uint8_t bit, uint32_t text_size)
{
    int leaf =
        add_leaf(bulk, request, name, type == SLOT_TEXT ? BulkType::STRING : leaf_type(type));
    if (leaf < 0)
    {
        return false;
    }
    if (type != SLOT_TEXT && leaf_type(type) == BulkType::INTEGER)
    {
        bulk->next.leaves[leaf].bits = type_size(type) * 8;
    }
    BulkSlot slot;
    slot.offset = offset;
    slot.text_size = text_size;
    slot.leaf = leaf;
    slot.read = bulk->slot_read;
    slot.single = bulk->slot_single;
    slot.type = type;
    slot.bit = bit;
    bulk->next.slots.push_back(slot);
    return true;
}

// Returns the read's index, or -1 if its name can't be sent. Slots follow, then finish_read.
static int add_read(Bulk* bulk, int request, const std::string& wire, uint16_t type,
                    uint32_t elements, uint32_t bytes)
{
    BulkRead read;
    if (!make_path(bulk, request, wire, read.path))
    {
        return -1;
    }
    read.rate = find_rate(bulk, bulk->next.requests[request].period_ms);
    read.first_slot = (int)bulk->next.slots.size();
    read.bytes = bytes;
    read.elements = (uint16_t)elements;
    read.type = type;
    bulk->next.reads.push_back(read);
    bulk->plan_reads++;
    bulk->slot_read = (int)bulk->next.reads.size() - 1;
    bulk->slot_single = -1;
    return bulk->slot_read;
}

// The bytes of the request path. False if it can't be sent; the request, if there is one, is told.
static bool make_path(Bulk* bulk, int request, const std::string& wire, std::string& sent)
{
    unsigned char path[2 * MAX_NAME + 8];
    int length = abcip_build_tag_path(wire.c_str(), path, (int)sizeof(path));
    if (length < 0)
    {
        if (request >= 0)
        {
            note(bulk, request, plc_last_error());
        }
        return false;
    }

    std::vector<uint8_t> number;
    int skip = 0;
    if (bulk->plan_by_number)
    {
        put_instance_path(number, 0x6B, bulk->plan_instance);
        skip = 2 + path[1] + (path[1] & 1); // the tag's own name
    }
    sent.assign(number.begin(), number.end());
    sent.append((const char*)path + skip, (size_t)(length - skip));
    int asked = ASK_BASE + 2 + (int)sizeof(ASK_MARKERS) + 2 + (int)sizeof(ASK_IDENTITY) +
                ASK_READ + (int)sent.size();
    if (asked > bulk->limit || sent.size() > 510)
    {
        if (request >= 0)
        {
            note(bulk, request, wire + ": the name is too long for this connection");
        }
        return false;
    }
    return true;
}

static int find_rate(Bulk* bulk, int period_ms)
{
    std::vector<BulkRate>& rates = bulk->next.rates;
    size_t rate = 0;
    while (rate < rates.size() && rates[rate].period_ms != period_ms)
    {
        rate++;
    }
    if (rate == rates.size())
    {
        rates.emplace_back();
        rates.back().period_ms = period_ms;
    }
    return (int)rate;
}

static void finish_read(Bulk* bulk, int index)
{
    BulkRead& read = bulk->next.reads[index];
    read.slot_count = (int)bulk->next.slots.size() - read.first_slot;
    if (read.slot_count == 0)
    {
        bulk->next.reads.pop_back(); // it is always the last one
        return;
    }
    bulk->next.rates[read.rate].reads.push_back(index);
}

// Something the owner of the request should know. The first one is kept.
static void note(Bulk* bulk, int request, const std::string& text)
{
    if (bulk->next.requests[request].note.empty())
    {
        bulk->next.requests[request].note = text;
    }
}

// 0 for a type this does not read.
static int type_size(uint8_t type)
{
    switch (type)
    {
        case CIP_BOOL:
        case CIP_SINT:
        case 0xC6: // USINT
        case 0xD1: // BYTE
            return 1;
        case 0xC3: // INT
        case 0xC7: // UINT
        case 0xD2: // WORD
            return 2;
        case CIP_DINT:
        case 0xC8: // UDINT
        case 0xCA: // REAL
        case CIP_DWORD:
            return 4;
        case 0xC5: // LINT
        case 0xC9: // ULINT
        case 0xCB: // LREAL
        case 0xD4: // LWORD
            return 8;
    }
    return 0;
}

static BulkType leaf_type(uint8_t type)
{
    if (type == CIP_BOOL)
    {
        return BulkType::BOOL;
    }
    return type == 0xCA || type == 0xCB ? BulkType::REAL : BulkType::INTEGER;
}

// ---------------------------------------------------------------------------
//  Reading. One message under way at a time, as full as it gets in both directions.
// ---------------------------------------------------------------------------

// Read by name, there is nothing that tells of a new tag or a new program.
static bool is_time_to_look(Bulk* bulk)
{
    int64_t now = plc_monotonic_ms();
    if (now < bulk->look_check_ms)
    {
        return false;
    }
    bulk->look_check_ms = now + MODE_MS;

    bool hopeful = bulk->markers_doubted;
    for (const BulkRequest& request : bulk->now.requests)
    {
        hopeful = hopeful || !request.error.empty();
    }
    int64_t apart_ms = std::max((int64_t)(hopeful ? BY_NAME_RELOOK_MS : BY_NAME_RARELY_MS),
                                bulk->lookup_took_ms * RELOOK_SHARE);
    return now - bulk->lookup_done_ms > apart_ms;
}

static void tick_read(Bulk* bulk)
{
    if (bulk->want_lookup || (bulk->status.by_name && is_time_to_look(bulk)))
    {
        bulk->ids_refused = false; // the markers may be there by now
        start_lookup(bulk, 0);
        return;
    }

    bool idle = true;
    for (const BulkRate& rate : bulk->now.rates)
    {
        idle = idle && !rate.active;
    }
    if (idle)
    {
        bulk->busy_since_us = clock_us();
    }

    int64_t now = plc_monotonic_ms();
    for (BulkRate& rate : bulk->now.rates)
    {
        if (rate.active || rate.reads.empty() || now < rate.due_ms)
        {
            continue;
        }
        rate.active = true;
        rate.next = 0;
        rate.again.clear();
        rate.unanswered = (int)rate.reads.size();
        rate.spent_ns = 0;
        rate.due_ms =
            std::max((rate.due_ms / rate.period_ms + 1) * rate.period_ms, now); // behind: at once
        for (int request : rate.requests)
        {
            bulk->now.states[request].unanswered = bulk->now.states[request].reads;
            bulk->now.states[request].failed = false;
        }
    }

    if (bulk->large_read >= 0 && !bulk->large_complete)
    {
        send_fragment(bulk);
        return;
    }
    send_reads(bulk);
}

// The next read of this round, or -1.
static int next_read(BulkRate& rate, bool take)
{
    if (!rate.active)
    {
        return -1;
    }
    if (!rate.again.empty())
    {
        int read = rate.again.back();
        if (take)
        {
            rate.again.pop_back();
        }
        return read;
    }
    if (rate.next < rate.reads.size())
    {
        int read = rate.reads[rate.next];
        rate.next += take ? 1 : 0;
        return read;
    }
    return -1;
}

static void send_reads(Bulk* bulk)
{
    std::vector<uint8_t>& body = bulk->body;
    std::vector<int> starts;
    body.clear();
    bulk->flying.clear();
    bulk->flying_markers = !bulk->status.by_name;
    bulk->flying_mode = plc_monotonic_ms() >= bulk->mode_due_ms;

    int asked = ASK_BASE;
    int answered = ANSWER_BASE;
    if (bulk->flying_markers)
    {
        starts.push_back((int)body.size());
        body.insert(body.end(), ASK_MARKERS, ASK_MARKERS + sizeof(ASK_MARKERS));
        asked += 2 + (int)sizeof(ASK_MARKERS);
        answered += 2 + ANSWER_MARKERS;
    }
    if (bulk->flying_mode)
    {
        starts.push_back((int)body.size());
        body.insert(body.end(), ASK_IDENTITY, ASK_IDENTITY + sizeof(ASK_IDENTITY));
        asked += 2 + (int)sizeof(ASK_IDENTITY);
        answered += 2 + ANSWER_IDENTITY;
        bulk->mode_due_ms = plc_monotonic_ms() + MODE_MS;
    }

    // The rates take turns at going first, so that a long round does not hold up a short one.
    std::vector<BulkRate>& rates = bulk->now.rates;
    bool full = false;
    for (size_t turn = 0; turn < rates.size() && !full; turn++)
    {
        BulkRate& rate = rates[(bulk->rate_turn + turn) % rates.size()];
        int index = next_read(rate, false);
        while (index >= 0)
        {
            const BulkRead& read = bulk->now.reads[index];
            if (read.fragmented)
            {
                // The mode goes before it, or one large tag after another would keep it out.
                if (bulk->flying.empty() && bulk->large_read < 0 && !bulk->flying_mode)
                {
                    next_read(rate, true);
                    bulk->rate_turn++;
                    bulk->large_read = index;
                    bulk->large_complete = false;
                    bulk->large_data.clear();
                    send_fragment(bulk);
                    return;
                }
                break;
            }
            int ask = 2 + 2 + (int)read.path.size() + 2;
            int answer = 2 + 4 + (read.structure ? 4 : 2) + (int)read.bytes;
            if (asked + ask > bulk->limit || answered + answer > bulk->limit)
            {
                full = true;
                break;
            }
            next_read(rate, true);
            asked += ask;
            answered += answer;
            starts.push_back((int)body.size());
            put_u8(body, READ_TAG);
            put_u8(body, (unsigned)(read.path.size() / 2));
            body.insert(body.end(), read.path.begin(), read.path.end());
            put_u16(body, read.elements);
            bulk->flying.push_back(index);
            index = next_read(rate, false);
        }
    }
    bulk->rate_turn++;

    // A large read that is complete is only believed once the markers say nothing changed.
    bool wanted = bulk->flying_mode || !bulk->flying.empty() || bulk->large_read >= 0;
    if (!wanted)
    {
        return;
    }

    std::vector<uint8_t>& message = bulk->message;
    message.clear();
    put_u8(message, MULTIPLE);
    put_u8(message, 2);
    put_u16(message, 0x0220); // the Message Router
    put_u16(message, 0x0124);
    put_u16(message, (unsigned)starts.size());
    for (int start : starts)
    {
        put_u16(message, (unsigned)(2 + 2 * (int)starts.size() + start));
    }
    message.insert(message.end(), body.begin(), body.end());
    send(bulk, BulkFlight::READS);
}

static void send_fragment(Bulk* bulk)
{
    const BulkRead& read = bulk->now.reads[bulk->large_read];
    std::vector<uint8_t>& message = bulk->message;
    message.clear();
    put_u8(message, READ_FRAGMENTED);
    put_u8(message, (unsigned)(read.path.size() / 2));
    message.insert(message.end(), read.path.begin(), read.path.end());
    put_u16(message, read.elements);
    put_u32(message, (uint32_t)bulk->large_data.size());
    send(bulk, BulkFlight::FRAGMENT);
}

static void take_reads(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size)
{
    if (status == STATUS_UNKNOWN_PATH && bulk->flying_markers)
    {
        start_lookup(bulk, DOWNLOAD_PAUSE_MS);
        return;
    }
    if (status == STATUS_TOO_LARGE || status == STATUS_ROUTE_TOO_LARGE ||
        status == STATUS_ASKED_TOO_LARGE)
    {
        bulk->limit /= 2; // something on the way carries less than was agreed
        if (bulk->limit >= MIN_MESSAGE)
        {
            start_lookup(bulk, 0);
            return;
        }
    }
    if (status != STATUS_OK && status != STATUS_EMBEDDED)
    {
        char text[160];
        abcip_status_text(status, ext, text, (int)sizeof(text));
        go_down(bulk, std::string("plc '") + bulk->plc.name + "': read failed: " + text);
        return;
    }

    std::string malformed = std::string("plc '") + bulk->plc.name + "': malformed reply";
    int expected =
        (int)bulk->flying.size() + (bulk->flying_markers ? 1 : 0) + (bulk->flying_mode ? 1 : 0);
    if (size < 2 || get_u16(data) != expected || 2 + 2 * expected > size)
    {
        go_down(bulk, malformed);
        return;
    }

    int previous_end = 2 + 2 * expected;
    for (int i = 0; i < expected; i++) // all of it is looked at before any of it is believed
    {
        int start = get_u16(data + 2 + 2 * i);
        int end = i + 1 < expected ? get_u16(data + 4 + 2 * i) : size;
        if (start < previous_end || end - start < 4 || end > size ||
            start + 4 + data[start + 3] * 2 > end)
        {
            go_down(bulk, malformed);
            return;
        }
        previous_end = start + 4;
    }

    int at = 0;
    int read_at = 0;
    for (; at < expected; at++)
    {
        int start = get_u16(data + 2 + 2 * at);
        int end = at + 1 < expected ? get_u16(data + 4 + 2 * at) : size;
        const uint8_t* part = data + start;
        int header = 4 + part[3] * 2;
        unsigned part_ext = part[3] > 0 ? get_u16(part + 4) : 0;
        const uint8_t* part_data = part + header;
        int part_size = end - start - header;

        if (bulk->flying_markers && at == 0)
        {
            if (part[0] != (GET_ATTRIBUTE_LIST | 0x80))
            {
                go_down(bulk, malformed);
                return;
            }
            if (!check_markers(bulk, part[2], part_data, part_size))
            {
                return; // the whole message, and a large read before it, are thrown away
            }
        }
        else if (bulk->flying_mode && at == (bulk->flying_markers ? 1 : 0))
        {
            take_mode(bulk, part[2], part_data, part_size);
        }
        else if (part[0] != (READ_TAG | 0x80))
        {
            go_down(bulk, malformed);
            return;
        }
        else
        {
            take_read(bulk, bulk->flying[read_at++], part[2], part_ext, part_data, part_size);
            if (bulk->step != BulkStep::READ)
            {
                return;
            }
        }
    }

    bulk->read_ms = plc_monotonic_ms();
    bulk->told_bad = false;
    if (bulk->large_read >= 0 && bulk->large_complete)
    {
        int read = bulk->large_read;
        bulk->large_read = -1;
        store_read(bulk, read, bulk->large_data.data());
        done_read(bulk, read);
    }
}

// True if nothing changed in the PLC since the lookup. Otherwise a new one is under way.
static bool check_markers(Bulk* bulk, int status, const uint8_t* data, int size)
{
    bool refused = false;
    std::string markers = read_markers(status, data, size, refused);
    if (!refused && markers == bulk->markers)
    {
        return true;
    }
    start_lookup(bulk, !refused && markers.empty() ? DOWNLOAD_PAUSE_MS : 0);
    return false;
}

// Identity status, bits 4 to 7: 6 is running, 7 is connected but idle, 5 a major fault. Bits 10
// and 11 are major faults too. What a Logix processor puts there is from experience of others, not
// from a Rockwell manual: see docs/library-design.md section 16.5.
static void take_mode(Bulk* bulk, int status, const uint8_t* data, int size)
{
    BulkMode mode = BulkMode::UNKNOWN;
    if (status == STATUS_OK && size >= 10)
    {
        uint16_t word = get_u16(data + 8); // after vendor, type, product and revision
        int detail = (word >> 4) & 0x0F;
        if ((word & 0x0C00) != 0 || detail == 5)
        {
            mode = BulkMode::FAULTED;
        }
        else if (detail == 6)
        {
            mode = BulkMode::RUN;
        }
        else if (detail == 7)
        {
            mode = BulkMode::PROGRAM;
        }
    }
    if (mode != bulk->status.mode)
    {
        bulk->status.mode = mode;
        tell(bulk, BulkEventKind::STATE, -1);
    }
}

static void take_read(Bulk* bulk, int index, int status, unsigned ext, const uint8_t* data,
                      int size)
{
    BulkRead& read = bulk->now.reads[index];
    if (status == STATUS_MORE && !read.fragmented)
    {
        read.fragmented = true; // less room than we thought
        bulk->now.rates[read.rate].again.push_back(index);
        return;
    }
    if (status != STATUS_OK)
    {
        char text[160];
        abcip_status_text(status, ext, text, (int)sizeof(text));
        bool gone = status == STATUS_SEGMENT || status == STATUS_UNKNOWN_PATH;
        if (read.structure && !(gone && bulk->status.by_name) &&
            bulk->refused_whole.insert(read.definition).second)
        {
            start_lookup(bulk, 0); // a member may allow no access: ask for each by itself [PM 34]
            return;
        }
        bool was_good = bulk->now.leaves[bulk->now.slots[read.first_slot].leaf].value.good;
        fail_read(bulk, index, status_problem(status, ext), text);
        if (bulk->status.by_name && gone && was_good)
        {
            bulk->want_lookup = true;
        }
        return;
    }

    int header = 0;
    const char* wrong = check_answer(read, data, size, header);
    if (wrong != nullptr || (uint32_t)(size - header) != read.bytes)
    {
        fail_read(bulk, index, BulkProblem::UNUSABLE,
                  wrong != nullptr ? wrong : "the answer has the wrong length");
        if (plc_monotonic_ms() - bulk->lookup_done_ms > RELOOK_MS)
        {
            bulk->want_lookup = true;
        }
        return;
    }
    store_read(bulk, index, data + header);
    done_read(bulk, index);
}

// Whether the answer is of the kind that was planned for. Returns what is wrong, or null.
static const char* check_answer(const BulkRead& read, const uint8_t* data, int size, int& header)
{
    header = read.structure ? 4 : 2;
    if (size < header)
    {
        return "the answer is too short";
    }
    if (read.structure)
    {
        bool same = get_u16(data) == STRUCTURE_REPLY && get_u16(data + 2) == read.type;
        return same ? nullptr : "its structure is not the one that was looked up";
    }
    uint16_t type = get_u16(data);
    if (read.type == CIP_BOOL && (type & 0xFF) == CIP_BOOL) // the bit's position is in there too
    {
        return nullptr;
    }
    return type == read.type ? nullptr : "its type is not the one that was looked up";
}

static void take_fragment(Bulk* bulk, int status, unsigned ext, const uint8_t* data, int size)
{
    int index = bulk->large_read;
    const BulkRead& read = bulk->now.reads[index];
    int header = 0;
    const char* wrong = nullptr;
    char text[160];
    if (status != STATUS_OK && status != STATUS_MORE)
    {
        bulk->large_read = -1;
        take_read(bulk, index, status, ext, data, size);
        return;
    }

    wrong = check_answer(read, data, size, header);
    size_t total = bulk->large_data.size() + (size_t)std::max(size - header, 0);
    bool complete = status == STATUS_OK;
    if (wrong == nullptr &&
        (size == header || total > read.bytes || (complete && total != read.bytes) ||
         (!complete && total == read.bytes)))
    {
        snprintf(text, sizeof(text), "the pieces do not add up");
        wrong = text;
    }
    if (wrong != nullptr)
    {
        bulk->large_read = -1;
        fail_read(bulk, index, BulkProblem::UNUSABLE, wrong);
        if (plc_monotonic_ms() - bulk->lookup_done_ms > RELOOK_MS)
        {
            bulk->want_lookup = true;
        }
        return;
    }

    bulk->large_data.insert(bulk->large_data.end(), data + header, data + size);
    bulk->read_ms = plc_monotonic_ms();
    if (!complete)
    {
        return;
    }
    bulk->large_complete = true;
    if (bulk->status.by_name) // the handle in every piece is the only check there is
    {
        bulk->large_read = -1;
        store_read(bulk, index, bulk->large_data.data());
        done_read(bulk, index);
    }
}

// values holds read.bytes bytes, and no slot reaches past them.
static void store_read(Bulk* bulk, int index, const uint8_t* values)
{
    const BulkRead& read = bulk->now.reads[index];
    for (int i = 0; i < read.slot_count; i++)
    {
        const BulkSlot& slot = bulk->now.slots[read.first_slot + i];
        store_value(bulk->now.leaves[slot.leaf].value, slot, values + slot.offset);
    }
}

static void store_value(BulkValue& value, const BulkSlot& slot, const uint8_t* data)
{
    value.good = true;
    switch (slot.type)
    {
        case CIP_BOOL:
            value.integer = slot.bit == WHOLE_BYTE ? data[0] != 0 : (data[0] >> slot.bit) & 1;
            break;
        case CIP_SINT:
            value.integer = (int8_t)data[0];
            break;
        case 0xC6:
        case 0xD1:
            value.integer = data[0];
            break;
        case 0xC3:
            value.integer = (int16_t)get_u16(data);
            break;
        case 0xC7:
        case 0xD2:
            value.integer = get_u16(data);
            break;
        case CIP_DINT:
            value.integer = (int32_t)get_u32(data);
            break;
        case 0xC8:
        case CIP_DWORD:
            value.integer = get_u32(data);
            break;
        case 0xC5:
        case 0xC9:
        case 0xD4:
            value.integer = (int64_t)get_u64(data);
            break;
        case 0xCA:
        {
            uint32_t bits = get_u32(data);
            float number = 0.0f;
            memcpy(&number, &bits, sizeof(number));
            value.real = number;
            break;
        }
        case 0xCB:
        {
            uint64_t bits = get_u64(data);
            memcpy(&value.real, &bits, sizeof(value.real));
            break;
        }
        case SLOT_TEXT: // the length, then the characters, one byte each
        {
            int32_t length = (int32_t)get_u32(data);
            length = std::max(0, std::min(length, (int32_t)slot.text_size));
            value.text.clear();
            for (int32_t i = 0; i < length; i++)
            {
                uint8_t letter = data[4 + i];
                if (letter < 0x80)
                {
                    value.text += (char)letter;
                }
                else // Latin-1, to UTF-8
                {
                    value.text += (char)(0xC0 | (letter >> 6));
                    value.text += (char)(0x80 | (letter & 0x3F));
                }
            }
            break;
        }
    }
}

// What a CIP status says about the tag. Anything not known to be something else is a refusal: the
// PLC understood, and did not answer with a value.
static BulkProblem status_problem(int status, unsigned ext)
{
    switch (status)
    {
        case STATUS_SEGMENT:
        case STATUS_UNKNOWN_PATH:
        case 0x16: // object does not exist
            return BulkProblem::NOT_FOUND;
        case STATUS_MORE:
        case STATUS_TOO_LARGE:
        case STATUS_ROUTE_TOO_LARGE:
        case 0x08: // service not supported
        case 0x13: // not enough data, too much data, and a path or parameter it can't take
        case 0x15:
        case STATUS_ASKED_TOO_LARGE:
        case 0x20:
        case 0x26:
            return BulkProblem::UNUSABLE;
        case 0xFF: // past the end of the tag, or else a type or size that does not suit
            return ext == 0x2104 || ext == 0x2105 ? BulkProblem::NOT_FOUND : BulkProblem::UNUSABLE;
    }
    return BulkProblem::REFUSED;
}

static void fail_read(Bulk* bulk, int index, BulkProblem problem, const std::string& reason)
{
    const BulkRead& read = bulk->now.reads[index];
    for (int i = 0; i < read.slot_count; i++)
    {
        BulkLeaf& leaf = bulk->now.leaves[bulk->now.slots[read.first_slot + i].leaf];
        leaf.value.good = false;
        BulkRequestState& state = bulk->now.states[leaf.request];
        if (!state.failed)
        {
            state.failed = true;
            bulk->now.requests[leaf.request].error = leaf.name + ": " + reason;
            bulk->now.requests[leaf.request].problem = problem;
        }
    }
    done_read(bulk, index);
}

// Counts the read off, and tells of every request that is complete with it.
static void done_read(Bulk* bulk, int index)
{
    const BulkRead& read = bulk->now.reads[index];
    int last = -1;
    for (int i = 0; i < read.slot_count; i++)
    {
        int request = bulk->now.leaves[bulk->now.slots[read.first_slot + i].leaf].request;
        if (request == last)
        {
            continue;
        }
        last = request;
        BulkRequestState& state = bulk->now.states[request];
        state.unanswered--;
        if (state.unanswered == 0)
        {
            if (!state.failed)
            {
                bulk->now.requests[request].error.clear();
                bulk->now.requests[request].problem = BulkProblem::NONE;
            }
            tell(bulk, BulkEventKind::UPDATED, request);
        }
    }

    BulkRate& rate = bulk->now.rates[read.rate];
    rate.unanswered--;
    if (rate.unanswered == 0)
    {
        rate.active = false;
        rate.busy_percent = (int)(rate.spent_ns / 10000 / rate.period_ms);
        update_busy(bulk);
    }
}

// Charges the time since the last message, or since something became due, to the rates that had a
// read in this one. Time between messages counts: a round that waits for its turn is not free.
static void spread_time(Bulk* bulk)
{
    int64_t now_us = clock_us();
    int64_t spent_ns = (now_us - bulk->busy_since_us) * 1000;
    bulk->busy_since_us = now_us;
    if (bulk->large_read >= 0)
    {
        bulk->now.rates[bulk->now.reads[bulk->large_read].rate].spent_ns += spent_ns;
        return;
    }
    for (int read : bulk->flying)
    {
        bulk->now.rates[bulk->now.reads[read].rate].spent_ns +=
            spent_ns / (int64_t)bulk->flying.size();
    }
}

static void update_busy(Bulk* bulk)
{
    int busy = 0;
    for (const BulkRate& rate : bulk->now.rates)
    {
        busy += rate.busy_percent;
    }
    bulk->status.busy_percent = busy;
}

// When this one next has something to do by itself, for bulk_wait.
static int64_t next_action_ms(const Bulk* bulk)
{
    int64_t now = plc_monotonic_ms();
    switch (bulk->step)
    {
        case BulkStep::DOWN:
            return bulk->retry_ms;
        case BulkStep::CONNECT:
            return now + 2;
        case BulkStep::PAUSE:
            return bulk->pause_until_ms;
        case BulkStep::PLAN:
            return now;
        case BulkStep::IDENTITY:
        case BulkStep::MARKERS:
        case BulkStep::TAGS:
        case BulkStep::DEFINITION_SIZE:
        case BulkStep::DEFINITION:
        case BulkStep::MARKERS_AGAIN:
            return bulk->flight != BulkFlight::NONE ? now + 100 : now;
        case BulkStep::READ:
            break;
    }
    if (bulk->flight != BulkFlight::NONE)
    {
        return now + 100;
    }
    int64_t wake = bulk->want_lookup ? now : bulk->mode_due_ms;
    for (const BulkRate& rate : bulk->now.rates)
    {
        if (rate.active)
        {
            return now;
        }
        if (!rate.reads.empty())
        {
            wake = std::min(wake, rate.due_ms);
        }
    }
    return wake;
}
