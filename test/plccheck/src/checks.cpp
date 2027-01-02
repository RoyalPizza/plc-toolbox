// The checks that need nobody: what the PLC is, what it has, and whether its values are the same
// read by number, as the data logger does, and by name.

#include "checks.hpp"

#include "abcip.hpp"
#include "live.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "report.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <set>

constexpr uint16_t STRUCTURE = 0x8000;
constexpr uint16_t TEMPLATE_MASK = 0x0FFF;
constexpr uint16_t FIRST_TEMPLATE = 0x100; // those of UDTs; past the last one they are predefined
constexpr uint16_t LAST_TEMPLATE = 0xEFF;
constexpr int NUMBERS_SINCE = 21; // the firmware that reads tags by number
constexpr int SOME_LEAVES = 60;   // of one tag that are compared
constexpr int NAMES_A_PERIOD = 20;
constexpr int MOST_TRIES = 4;
constexpr int STRIKES = 2; // wrong this often in a row is wrong
constexpr int ROWS_ON_SCREEN = 40;
constexpr int LEAVES_IN_TABLE = 12; // of one tag
constexpr const char* TEST_PREFIX = "LT_";
constexpr const char* NO_SUCH_TAG = "LT_NoSuchTag";

enum class Group
{
    PLAIN,
    ARRAYS,
    BOOL_ARRAYS,
    STRINGS,
    UDTS,
    NESTED_UDTS,
    TIMERS,
    PROGRAM_TAGS,
    COUNT,
};
constexpr const char* GROUP_NAMES[] = {
    "plain tags", "arrays",      "BOOL arrays",         "strings",
    "UDTs",       "nested UDTs", "timers and counters", "program tags"
};

// The test tags whose values are known.
struct Known
{
    const char* name;
    const char* text;
};
constexpr Known KNOWN[] = {
    { "LT_Bool", "1" },          { "LT_Sint", "-5" },         { "LT_Int", "-1234" },
    { "LT_Dint", "123456" },     { "LT_Lint", "9000000000" }, { "LT_Real", "12.5" },
    { "LT_String", "'Hello'" },  { "LT_Bools[0]", "1" },      { "LT_Bools[1]", "0" },
    { "LT_Bools[5]", "1" },      { "LT_Bools[32]", "0" },     { "LT_Bools[37]", "0" },
    { "LT_Bools[40]", "1" },     { "LT_Bools[63]", "0" },     { "LT_Timer.PRE", "5000" },
    { "LT_Counter.PRE", "100" },
};

volatile long stopping = 0;

static bool starts_with(const std::string& text, const char* start);
static bool is_test_tag(const std::string& name);
static bool is_predefined(uint16_t type);
static bool is_add_on(const ReaderDefinition& definition);
static bool holds(const Reader& reader, const ReaderDefinition& definition, int what, int depth);
static std::vector<std::string> kinds_of(const Reader& reader, const ReaderTag& tag);
static uint64_t bytes_of(const Reader& reader, const ReaderTag& tag);
static uint64_t elements_of(const ReaderTag& tag);
static Group group_of(const Reader& reader, const ReaderTag& tag);
static void note_attributes(Check& check);
static void check_list(Check& check);
static void check_markers(Check& check);
static void note_definitions(const Reader& reader);
static void start_poller(Check& check);
static bool wait_first_read(Check& check);
static int find_leaf(Poller& poller, const std::string& name);
static std::vector<int> wait_updates(Check& check, const std::vector<int>& requests);
static void check_mode(const Check& check);
static void check_by_number(Check& check);
static void check_groups(Check& check);
static void check_live(Check& check);
static void check_known(Check& check);
static void check_bool_arrays(Check& check);
static void check_hidden(Check& check);
static void check_missing(Check& check);
static void check_steady(Check& check);
static void check_round_trips(Check& check);
static void show_values(Check& check);
static std::string leaf_type(const Check& check, int request, const BulkLeaf& leaf);

// ---------------------------------------------------------------------------
//  Helpers.
// ---------------------------------------------------------------------------

static bool starts_with(const std::string& text, const char* start)
{
    return _strnicmp(text.c_str(), start, strlen(start)) == 0;
}

// "LT_Dint" and "Program:Main.LT_Prog".
static bool is_test_tag(const std::string& name)
{
    size_t dot = starts_with(name, "Program:") ? name.find('.') : std::string::npos;
    return starts_with(dot == std::string::npos ? name : name.substr(dot + 1), TEST_PREFIX);
}

// Ticks the poller while it waits.
void check_pass(Check& check, int ms)
{
    Poller& poller = check.poller;
    int64_t end_ms = plc_monotonic_ms() + ms;
    do
    {
        if (poller.bulk != nullptr)
        {
            bulk_tick(poller.bulk);
            int64_t now_ms = plc_monotonic_ms();
            for (const BulkEvent& event : bulk_events(poller.bulk))
            {
                if (event.kind == BulkEventKind::LAYOUT)
                {
                    poller.indexed = false;
                }
                if (event.kind == BulkEventKind::UPDATED)
                {
                    int64_t& last_ms = poller.updated_ms[event.request];
                    if (last_ms > 0)
                    {
                        poller.longest_gap_ms = std::max(poller.longest_gap_ms, now_ms - last_ms);
                    }
                    last_ms = now_ms;
                    poller.updates[event.request]++;
                }
            }
            bulk_wait(&poller.bulk, 1, (int)std::clamp(end_ms - now_ms, (int64_t)0, (int64_t)20));
        }
        else
        {
            net_sleep(5);
        }
    } while (plc_monotonic_ms() < end_ms && !stopping);
}

bool check_reconnect(Check& check, int ms)
{
    int64_t end_ms = plc_monotonic_ms() + ms;
    std::string error;
    while (!check.reader.connected && !stopping)
    {
        if (reader_connect(check.reader, check.options.address.c_str(), error))
        {
            break;
        }
        if (plc_monotonic_ms() > end_ms)
        {
            report_note("no connection: %s", error.c_str());
            return false;
        }
        check_pass(check, 1000);
    }
    return check.reader.connected;
}

// ---------------------------------------------------------------------------
//  What the PLC is and has.
// ---------------------------------------------------------------------------

bool check_identify(Check& check)
{
    std::string error;
    int64_t from_ms = plc_monotonic_ms();
    if (!reader_connect(check.reader, check.options.address.c_str(), error))
    {
        report_row(Result::FAIL, "connect", "%s", error.c_str());
        return false;
    }
    int most = abcip_max_message(&check.reader.plc);
    report_row(Result::PASS, "connect", "in %d ms, %s, messages up to %d bytes",
               (int)(plc_monotonic_ms() - from_ms),
               most > 511 ? "Large Forward Open"
                          : "the small Forward Open (the large was refused)",
               most);
    ReaderIdentity& identity = check.identity;
    if (!reader_identity(check.reader, identity, error))
    {
        report_row(Result::FAIL, "identity", "%s", error.c_str());
        return false;
    }
    report_note("vendor %u, type %u, product %u", identity.vendor, identity.product_type,
                identity.product);
    report_row(Result::PASS, "identity", "%s, firmware %u.%u, serial %08X, status word 0x%04X",
               identity.name.c_str(), identity.major, identity.minor, identity.serial,
               identity.status);
    return true;
}

bool check_plc(Check& check)
{
    check_markers(check);
    check_list(check);
    return !check.reader.tags.empty() && check.reader.connected;
}

// Only what the PLC answers. Whether the library can use it shows in "read by number".
static void check_markers(Check& check)
{
    ReaderMarkers markers = reader_markers(check.reader);
    if (markers.status < 0)
    {
        report_row(Result::FAIL, "change markers", "%s", plc_last_error());
        return;
    }
    report_note("bytes: %s", reader_hex(markers.bytes).c_str());
    if (markers.status == 0x10)
    {
        report_row(Result::PASS, "change markers", "the PLC is locked (0x10): nothing can change");
    }
    else if (markers.status != 0)
    {
        report_row(Result::NOT_SUPPORTED, "change markers", "status 0x%02X on firmware %u",
                   markers.status, check.identity.major);
    }
    else
    {
        bool as_expected = markers.bytes.size() == 38;
        report_row(as_expected ? Result::PASS : Result::FAIL, "change markers", "%d bytes, and %s",
                   (int)markers.bytes.size(),
                   as_expected ? "the manual has 38 as well" : "the manual has 38");
    }
}

static void check_list(Check& check)
{
    Reader& reader = check.reader;
    std::string error;
    int64_t from_ms = plc_monotonic_ms();
    if (!reader_list(reader, error))
    {
        report_row(Result::FAIL, "list of tags", "%s", error.c_str());
        return;
    }
    int took_ms = (int)(plc_monotonic_ms() - from_ms);

    // The library's own list must be the same.
    std::vector<BulkListed> listed;
    bool ok = bulk_list(check.options.address.c_str(), listed, error);
    std::set<std::string> theirs;
    std::set<std::string> ours;
    for (const BulkListed& tag : listed)
    {
        theirs.insert(tag.name);
    }
    for (const ReaderTag& tag : reader.tags)
    {
        ours.insert(tag.name);
    }
    int missing = 0;
    for (const std::string& name : ours)
    {
        missing += theirs.count(name) == 0 ? 1 : 0;
        if (theirs.count(name) == 0 && missing <= 10)
        {
            report_note("the library's list misses %s", name.c_str());
        }
    }
    for (const std::string& name : theirs)
    {
        missing += ours.count(name) == 0 ? 1 : 0;
        if (ours.count(name) == 0 && missing <= 10)
        {
            report_note("only the library's list has %s", name.c_str());
        }
    }
    if (!ok)
    {
        report_row(Result::FAIL, "list of tags", "the library can't list them: %s", error.c_str());
    }
    else
    {
        report_row(
            missing == 0 ? Result::PASS : Result::FAIL, "list of tags",
            "%d tags, %d programs, %d system ones left out, in %d ms; the library's list %s",
            (int)reader.tags.size(), (int)reader.programs.size(), reader.left_out, took_ms,
            missing == 0 ? "is the same" : "differs");
    }

    int arrays = 0;
    int no_size = 0;
    for (const ReaderTag& tag : reader.tags)
    {
        bool array = ((tag.type >> 13) & 3) != 0;
        arrays += array ? 1 : 0;
        no_size += array && tag.sizes[0] == 0 ? 1 : 0;
    }
    if (reader.sizes_refused)
    {
        report_row(Result::NOT_SUPPORTED, "sizes of arrays",
                   "the PLC refuses attribute 8 in the list: whole arrays can't be read");
    }
    else if (arrays == 0)
    {
        report_row(Result::SKIPPED, "sizes of arrays", "the PLC has no array");
    }
    else
    {
        report_row(no_size == 0 ? Result::PASS : Result::FAIL, "sizes of arrays",
                   "%d arrays, %d without a size", arrays, no_size);
    }

    int bad = 0;
    for (const auto& [id, definition] : reader.definitions)
    {
        bad += definition.error.empty() ? 0 : 1;
    }
    note_definitions(reader);
    if (reader.definitions.empty())
    {
        report_row(Result::SKIPPED, "definitions", "the PLC has no structure");
        return;
    }
    report_row(bad < (int)reader.definitions.size() ? Result::PASS : Result::FAIL, "definitions",
               "%d structures, %d of them not given by the PLC", (int)reader.definitions.size(),
               bad);
}

static void note_definitions(const Reader& reader)
{
    for (const auto& [id, definition] : reader.definitions)
    {
        report_note("definition 0x%03X '%s': %u bytes, handle 0x%04X, %d members%s%s", id,
                    definition.name.c_str(), definition.size, definition.handle,
                    (int)definition.members.size(), definition.error.empty() ? "" : ", ",
                    definition.error.c_str());
        for (const ReaderMember& member : definition.members)
        {
            report_note("    at %4u  type 0x%04X  info %u  %s", member.offset, member.type,
                        member.info, member.name.c_str());
        }
    }
}

// ---------------------------------------------------------------------------
//  Kinds, and the two files of --list.
// ---------------------------------------------------------------------------

static bool is_predefined(uint16_t type)
{
    uint16_t id = type & TEMPLATE_MASK;
    return (type & STRUCTURE) != 0 && (id < FIRST_TEMPLATE || id > LAST_TEMPLATE);
}

// Our guess: every Add-On Instruction has these two.
static bool is_add_on(const ReaderDefinition& definition)
{
    int found = 0;
    for (const ReaderMember& member : definition.members)
    {
        found += member.name == "EnableIn" || member.name == "EnableOut" ? 1 : 0;
    }
    return found == 2;
}

// 0: a structure that is not a string. 1: a BOOL. 2: a predefined type or an Add-On Instruction.
static bool holds(const Reader& reader, const ReaderDefinition& definition, int what, int depth)
{
    for (const ReaderMember& member : definition.members)
    {
        const ReaderDefinition* inner = reader_definition(reader, member.type);
        bool is_string = inner != nullptr && reader_is_string(*inner);
        bool one = (what == 0 && inner != nullptr && !is_string) ||
                   (what == 1 && (member.type & STRUCTURE) == 0 && (member.type & 0xFF) == 0xC1) ||
                   (what == 2 && inner != nullptr && !is_string &&
                    (is_predefined(member.type) || is_add_on(*inner)));
        if (one || (inner != nullptr && depth < 8 && holds(reader, *inner, what, depth + 1)))
        {
            return true;
        }
    }
    return false;
}

static std::vector<std::string> kinds_of(const Reader& reader, const ReaderTag& tag)
{
    std::vector<std::string> kinds;
    const ReaderDefinition* definition = reader_definition(reader, tag.type);
    bool array = ((tag.type >> 13) & 3) != 0;
    uint8_t code = (uint8_t)tag.type;
    if (tag.name.find(':') != std::string::npos && !starts_with(tag.name, "Program:"))
    {
        return { "I/O module" };
    }
    if (starts_with(tag.name, "Program:"))
    {
        kinds.push_back("program tag");
    }
    if ((tag.type & STRUCTURE) == 0)
    {
        const char* name = abcip_cip_type_name(code);
        kinds.push_back(array && code == 0xD3 ? "BOOL array" : array ? "array" : name);
        return kinds;
    }
    if (definition == nullptr || !definition->error.empty())
    {
        kinds.push_back("structure without a definition");
        return kinds;
    }
    if (reader_is_string(*definition))
    {
        kinds.push_back(array ? "array of STRING" : "STRING");
        return kinds;
    }
    if (definition->name.find(':') != std::string::npos)
    {
        kinds.push_back("structure of a module");
        return kinds;
    }
    if (is_predefined(tag.type))
    {
        bool timer = definition->name == "TIMER" || definition->name == "COUNTER";
        kinds.push_back(timer ? definition->name : "other predefined type");
        return kinds;
    }
    if (is_add_on(*definition))
    {
        kinds.push_back("Add-On Instruction");
        return kinds;
    }
    kinds.push_back(array ? "array of UDT" : "UDT");
    if (holds(reader, *definition, 0, 0))
    {
        kinds.push_back("nested UDT");
    }
    if (holds(reader, *definition, 1, 0))
    {
        kinds.push_back("UDT with BOOLs");
    }
    if (holds(reader, *definition, 2, 0))
    {
        kinds.push_back("UDT with a predefined type or Add-On in it");
    }
    return kinds;
}

static uint64_t elements_of(const ReaderTag& tag)
{
    uint64_t count = 1;
    for (int d = 0; d < ((tag.type >> 13) & 3); d++)
    {
        count *= std::max(tag.sizes[d], 1u);
    }
    return count;
}

static uint64_t bytes_of(const Reader& reader, const ReaderTag& tag)
{
    const ReaderDefinition* definition = reader_definition(reader, tag.type);
    uint64_t one = definition != nullptr ? std::max(definition->size, 1u) : 4;
    return one * elements_of(tag);
}

void check_write_lists(Check& check)
{
    constexpr const char* WANTED[] = { "BOOL",
                                       "SINT",
                                       "INT",
                                       "DINT",
                                       "LINT",
                                       "REAL",
                                       "STRING",
                                       "array",
                                       "BOOL array",
                                       "UDT",
                                       "nested UDT",
                                       "UDT with BOOLs",
                                       "UDT with a predefined type or Add-On in it",
                                       "array of UDT",
                                       "TIMER",
                                       "COUNTER",
                                       "Add-On Instruction",
                                       "program tag" };
    constexpr size_t A_FEW = 3;
    constexpr uint64_t SMALL_BYTES = 4000; // one message
    const Reader& reader = check.reader;
    std::map<std::string, std::vector<const ReaderTag*>> by_kind;
    std::string list_path = check.options.stem + "-tags.txt";
    std::string pick_path = check.options.stem + "-pick.txt";
    FILE* file = fopen(list_path.c_str(), "wb");
    if (file != nullptr)
    {
        fprintf(file, "%s\n\n", PRIVATE_NOTE);
    }
    for (const ReaderTag& tag : reader.tags)
    {
        std::string text;
        for (const std::string& kind : kinds_of(reader, tag))
        {
            by_kind[kind].push_back(&tag);
            text += (text.empty() ? "" : ", ") + kind;
        }
        if (file != nullptr)
        {
            fprintf(file, "%-50s %-24s %s\n", tag.name.c_str(),
                    reader_type_text(reader, tag).c_str(), text.c_str());
        }
    }
    if (file != nullptr)
    {
        for (const auto& [id, definition] : reader.definitions)
        {
            fprintf(file, "\n%s (0x%03X), %u bytes%s%s\n",
                    definition.name.empty() ? "a structure" : definition.name.c_str(), id,
                    definition.size, definition.error.empty() ? "" : ": ",
                    definition.error.c_str());
            for (const ReaderMember& member : definition.members)
            {
                ReaderTag as_tag;
                as_tag.type = member.type;
                as_tag.sizes[0] = member.info;
                fprintf(file, "    %-46s %s\n", member.name.c_str(),
                        reader_type_text(reader, as_tag).c_str());
            }
        }
        fclose(file);
    }

    std::string none;
    std::string picks;
    std::set<std::string> taken;
    log_output("\nWhat the PLC has:");
    for (const auto& [kind, tags] : by_kind)
    {
        log_output("  %6d  %s", (int)tags.size(), kind.c_str());
        report_note("%d %s", (int)tags.size(), kind.c_str());
    }
    for (const char* kind : WANTED)
    {
        std::vector<const ReaderTag*>& tags = by_kind[kind];
        if (tags.empty())
        {
            none += std::string(none.empty() ? "" : ", ") + kind;
            continue;
        }
        std::stable_sort(tags.begin(), tags.end(), [&](const ReaderTag* a, const ReaderTag* b)
                         { return bytes_of(reader, *a) < bytes_of(reader, *b); });
        picks += std::string("\n# ") + kind + "\n";
        size_t count = 0;
        for (const ReaderTag* tag : tags)
        {
            bool small = count == 0 || bytes_of(reader, *tag) <= SMALL_BYTES;
            if (count < A_FEW && small && taken.insert(tag->name).second)
            {
                picks += tag->name + "\n";
                count++;
            }
        }
        picks += count == 0 ? "# among those above\n" : "";
    }
    file = fopen(pick_path.c_str(), "wb");
    if (file != nullptr)
    {
        fprintf(file,
                "# %s\n#\n# A suggestion: a few small tags of each kind. Take out what should not "
                "be read, add what\n# should, one name to a line, then: plccheck <address> --tags "
                "<this file>\n%s",
                PRIVATE_NOTE, picks.c_str());
        fclose(file);
    }
    if (!none.empty())
    {
        log_output("\nIt has none of: %s", none.c_str());
        report_note("it has none of: %s", none.c_str());
    }
    log_output("\nAll tags:   %s\nSuggestion: %s\n\nNo value was read.", list_path.c_str(),
               pick_path.c_str());
    report_row(file != nullptr ? Result::PASS : Result::FAIL, "lists written",
               file != nullptr ? "all tags, and a suggestion of what to pick; no value was read"
                               : "can't write beside the report");
}

// ---------------------------------------------------------------------------
//  Choosing.
// ---------------------------------------------------------------------------

bool check_pick(Check& check)
{
    const Reader& reader = check.reader;
    if (check.options.tags_file.empty())
    {
        for (const ReaderTag& tag : reader.tags)
        {
            if (is_test_tag(tag.name))
            {
                check.picked.push_back(tag.name);
            }
        }
        if (check.picked.empty())
        {
            report_row(Result::SKIPPED, "values",
                       "the PLC has no test tag (LT_...), and nothing else is read unasked. "
                       "Start with --list, then --tags <file>");
        }
        return !check.picked.empty();
    }

    FILE* file = fopen(check.options.tags_file.c_str(), "rb");
    if (file == nullptr)
    {
        report_row(Result::FAIL, "tags picked", "can't read %s", check.options.tags_file.c_str());
        return false;
    }
    char line[MAX_NAME + 64];
    int missing = 0;
    while (fgets(line, sizeof(line), file) != nullptr)
    {
        std::string name = line;
        name = name.substr(0, name.find('#'));
        if (name.compare(0, 3, "\xEF\xBB\xBF") == 0) // Notepad's mark
        {
            name = name.substr(3);
        }
        while (!name.empty() && isspace((unsigned char)name.back()))
        {
            name.pop_back();
        }
        name = name.substr(std::min(name.find_first_not_of(" \t"), name.size()));
        if (name.empty())
        {
            continue;
        }
        const ReaderTag* tag = reader_find(reader, name);
        if (tag == nullptr)
        {
            report_note("not a tag of this PLC: %s", name.c_str());
            missing++;
        }
        else if (std::find(check.picked.begin(), check.picked.end(), tag->name) ==
                 check.picked.end())
        {
            check.picked.push_back(tag->name);
        }
    }
    fclose(file);
    Result result = check.picked.empty() ? Result::FAIL
                    : missing > 0        ? Result::SKIPPED
                                         : Result::PASS;
    report_row(result, "tags picked", "%d of them, and %d names that are no tag of this PLC",
               (int)check.picked.size(), missing);
    return !check.picked.empty();
}

// ---------------------------------------------------------------------------
//  Reading.
// ---------------------------------------------------------------------------

// Nothing we have says how a safety tag shows in the list, so what the PLC says is kept as it is.
static void note_attributes(Check& check)
{
    constexpr int MOST_TAGS = 50;
    report_note(
        "raw attributes 1 to 11 of each tag. Whether one is a safety tag can't be told: no "
        "manual we have says how the list shows it");
    int count = 0;
    for (const std::string& name : check.picked)
    {
        const ReaderTag* tag = reader_find(check.reader, name);
        if (tag == nullptr || starts_with(name, "Program:") || count++ >= MOST_TAGS)
        {
            continue; // a program's tags have numbers of their own, which mean nothing here
        }
        report_note("    %s: %s", name.c_str(), reader_attributes(check.reader, *tag).c_str());
        if (!check_reconnect(check, 20000) || stopping)
        {
            return;
        }
        check_pass(check, std::max(check.options.every_ms / NAMES_A_PERIOD, 1));
    }
}

void check_values(Check& check)
{
    note_attributes(check);
    start_poller(check);
    if (!wait_first_read(check))
    {
        return;
    }
    check_mode(check);
    check_by_number(check);
    check_groups(check);
    check_live(check);
    check_known(check);
    check_bool_arrays(check);
    check_hidden(check);
    check_missing(check);
    check_steady(check);
    check_round_trips(check);
    show_values(check);
}

static void start_poller(Check& check)
{
    Poller& poller = check.poller;
    poller.bulk = bulk_create("PLC", check.options.address.c_str());
    poller.names = check.picked;
    poller.names.push_back(NO_SUCH_TAG);
    for (const std::string& name : poller.names)
    {
        bulk_add(poller.bulk, name.c_str(), check.options.every_ms);
    }
    poller.updates.assign(poller.names.size(), 0);
    poller.updated_ms.assign(poller.names.size(), 0);
}

// Until every tag was read once, or can't be.
static bool wait_first_read(Check& check)
{
    constexpr int MOST_MS = 60000;
    Poller& poller = check.poller;
    int64_t from_ms = plc_monotonic_ms();
    bool all = false;
    while (!all && !stopping && plc_monotonic_ms() - from_ms < MOST_MS)
    {
        check_pass(check, 10);
        all = bulk_status(poller.bulk).state == BulkState::READING;
        for (size_t i = 0; i < poller.names.size() && all; i++)
        {
            const BulkRequest& request = bulk_requests(poller.bulk)[i];
            all = poller.updates[i] > 0 || request.problem != BulkProblem::NONE;
        }
    }
    if (!all)
    {
        const std::string& error = bulk_status(poller.bulk).error;
        report_row(stopping ? Result::SKIPPED : Result::FAIL, "read by number", "%s",
                   stopping        ? "stopped"
                   : error.empty() ? "not every tag was read within a minute"
                                   : error.c_str());
        return false;
    }
    report_note("all read once after %d ms", (int)(plc_monotonic_ms() - from_ms));
    poller.longest_gap_ms = 0;
    return true;
}

static void check_mode(const Check& check)
{
    constexpr const char* NAMES[] = { "unknown", "RUN", "PROGRAM", "FAULTED" };
    BulkMode mode = bulk_status(check.poller.bulk).mode;
    report_note("which bits mean what is our guess, not from a Rockwell manual");
    report_row(mode == BulkMode::UNKNOWN ? Result::FAIL : Result::PASS, "mode",
               "the library says %s, from status word 0x%04X: compare it with the key",
               NAMES[(int)mode], check.identity.status);
}

static void check_by_number(Check& check)
{
    const BulkStatus& status = bulk_status(check.poller.bulk);
    if (!status.by_name)
    {
        report_row(Result::PASS, "read by number",
                   "the library uses the PLC's numbers and markers");
    }
    else if (check.identity.major < NUMBERS_SINCE)
    {
        report_row(Result::NOT_SUPPORTED, "read by number",
                   "firmware %u has no numbers (21 and later do): read by name",
                   check.identity.major);
    }
    else
    {
        ReaderMarkers markers = reader_markers(check.reader);
        bool refused = markers.status != 0;
        report_row(refused ? Result::NOT_SUPPORTED : Result::FAIL, "read by number",
                   "the library reads by name, as %s",
                   refused ? "the PLC refuses the change markers"
                           : "it did not understand the change markers");
    }
}

static int find_leaf(Poller& poller, const std::string& name)
{
    const std::vector<BulkLeaf>& leaves = bulk_leaves(poller.bulk);
    if (!poller.indexed)
    {
        poller.leaf_by_name.clear();
        for (size_t i = 0; i < leaves.size(); i++)
        {
            poller.leaf_by_name[leaves[i].name] = (int)i;
        }
        poller.indexed = true;
    }
    auto found = poller.leaf_by_name.find(name);
    return found == poller.leaf_by_name.end() ? -1 : found->second;
}

// Until each was read twice more: the first answer may have been asked for before now. Returns
// those that were not.
static std::vector<int> wait_updates(Check& check, const std::vector<int>& requests)
{
    Poller& poller = check.poller;
    std::vector<int> before = poller.updates;
    std::vector<int> late = requests;
    int64_t end_ms = plc_monotonic_ms() + 10000 + 3 * check.options.every_ms;
    while (!late.empty() && !stopping && plc_monotonic_ms() < end_ms)
    {
        check_pass(check, 10);
        late.erase(std::remove_if(late.begin(), late.end(),
                                  [&](int i) { return poller.updates[i] >= before[i] + 2; }),
                   late.end());
    }
    return late;
}

void check_compare(Check& check, const std::vector<int>& requests, Tally& tally)
{
    struct Item
    {
        std::string name;
        int request;
        bool is_bool;
        BulkValue before;
        int strikes;
    };
    Poller& poller = check.poller;
    int pause_ms = std::max(check.options.every_ms / NAMES_A_PERIOD, 1);
    std::set<std::string> distinct;
    std::vector<Item> items;
    std::vector<int> used;
    for (int request : requests)
    {
        const BulkRequest& info = bulk_requests(poller.bulk)[request];
        if (info.problem != BulkProblem::NONE || info.leaf_count == 0)
        {
            continue;
        }
        used.push_back(request);
        int count = std::min(info.leaf_count, SOME_LEAVES); // the first, the last, and between
        for (int i = 0; i < count; i++)
        {
            int at = count == 1 ? 0 : (int)((int64_t)i * (info.leaf_count - 1) / (count - 1));
            const BulkLeaf& leaf = bulk_leaves(poller.bulk)[(size_t)info.first_leaf + at];
            items.push_back(
                { leaf.name, request, leaf.value.type == BulkType::BOOL, BulkValue(), 0 });
        }
    }
    tally.compared += (int)items.size();

    auto read = [&](const Item& item, BulkValue& value, std::string& error)
    {
        check_pass(check, pause_ms);
        return reader_value(check.reader, item.name, item.is_bool, value, error);
    };
    auto wrong = [&](int& count, const std::string& text)
    {
        count++;
        tally.first = tally.first.empty() ? text : tally.first;
        report_note("%s", text.c_str());
    };

    for (int pass = 0; pass < MOST_TRIES && !items.empty() && !stopping; pass++)
    {
        std::vector<Item> again;
        std::vector<Item> readable;
        for (Item& item : items)
        {
            std::string error;
            if (read(item, item.before, error))
            {
                readable.push_back(item);
                continue;
            }
            if (!check.reader.connected)
            {
                tally.lost = true;
                return;
            }
            wrong(tally.unreadable, item.name + " by name: " + error);
        }
        std::vector<int> late = wait_updates(check, used);
        for (Item& item : readable)
        {
            if (stopping)
            {
                break;
            }
            int index = find_leaf(poller, item.name);
            bool is_late = std::find(late.begin(), late.end(), item.request) != late.end();
            BulkValue value = index >= 0 ? bulk_leaves(poller.bulk)[index].value : BulkValue();
            if (index < 0 || is_late || !value.good)
            {
                wrong(tally.unreadable, item.name + " by number: " +
                                            (index < 0 ? "no longer there"
                                             : is_late ? "not read again"
                                                       : "no good value"));
                continue;
            }
            distinct.insert(reader_value_text(value));
            if (reader_same(value, item.before))
            {
                tally.same++;
                continue;
            }
            BulkValue after;
            std::string error;
            if (!read(item, after, error))
            {
                if (!check.reader.connected)
                {
                    tally.lost = true;
                    return;
                }
                wrong(tally.unreadable, item.name + " by name: " + error);
                continue;
            }
            bool between = value.type == after.type && !reader_same(item.before, after) &&
                           std::min(item.before.integer, after.integer) <= value.integer &&
                           value.integer <= std::max(item.before.integer, after.integer) &&
                           std::min(item.before.real, after.real) <= value.real &&
                           value.real <= std::max(item.before.real, after.real) &&
                           value.type != BulkType::STRING;
            if (reader_same(value, after) || between)
            {
                tally.same++;
                continue;
            }
            item.strikes = reader_same(item.before, after) ? item.strikes + 1 : 0;
            if (item.strikes >= STRIKES)
            {
                wrong(tally.different, item.name + ": " + reader_value_text(value) +
                                           " by number, " + reader_value_text(after) + " by name");
            }
            else if (pass == MOST_TRIES - 1)
            {
                tally.changing++;
                report_note("%s changes too fast to compare", item.name.c_str());
            }
            else
            {
                again.push_back(item);
            }
        }
        items.swap(again);
    }
    tally.distinct = (int)distinct.size();
}

std::string check_tally_text(const Tally& tally)
{
    std::string text = std::to_string(tally.compared) + " values, " + std::to_string(tally.same) +
                       " the same by number and by name";
    if (tally.different > 0)
    {
        text += ", " + std::to_string(tally.different) + " WRONG";
    }
    if (tally.unreadable > 0)
    {
        text += ", " + std::to_string(tally.unreadable) + " not read";
    }
    if (tally.changing > 0)
    {
        text += ", " + std::to_string(tally.changing) + " too fast to compare";
    }
    if (tally.lost)
    {
        text += ", and the connection was lost";
    }
    if (!tally.first.empty())
    {
        text += ": " + tally.first;
    }
    else if (tally.compared > 1 && tally.distinct == 1)
    {
        text += "; all have one value, so this says little";
    }
    return text;
}

static Group group_of(const Reader& reader, const ReaderTag& tag)
{
    const ReaderDefinition* definition = reader_definition(reader, tag.type);
    bool array = ((tag.type >> 13) & 3) != 0;
    if (starts_with(tag.name, "Program:"))
    {
        return Group::PROGRAM_TAGS;
    }
    if ((tag.type & STRUCTURE) == 0)
    {
        return !array                      ? Group::PLAIN
               : (uint8_t)tag.type == 0xD3 ? Group::BOOL_ARRAYS
                                           : Group::ARRAYS;
    }
    if (definition != nullptr && reader_is_string(*definition))
    {
        return Group::STRINGS;
    }
    if (is_predefined(tag.type))
    {
        return Group::TIMERS;
    }
    return definition != nullptr && holds(reader, *definition, 0, 0) ? Group::NESTED_UDTS
                                                                     : Group::UDTS;
}

static void check_groups(Check& check)
{
    const std::vector<BulkRequest>& requests = bulk_requests(check.poller.bulk);
    for (int g = 0; g < (int)Group::COUNT; g++)
    {
        std::vector<int> wanted;
        int refused = 0;
        int failed = 0;
        std::string why;
        for (size_t i = 0; i < check.picked.size(); i++)
        {
            const ReaderTag* tag = reader_find(check.reader, check.picked[i]);
            if (tag == nullptr || (int)group_of(check.reader, *tag) != g)
            {
                continue;
            }
            const BulkRequest& request = requests[i];
            if (!request.note.empty())
            {
                report_note("%s: %s", request.name.c_str(), request.note.c_str());
            }
            if (request.problem == BulkProblem::NONE)
            {
                wanted.push_back((int)i);
                continue;
            }
            // It is in the list, so that it is not found is wrong; that it is refused is not.
            bool wrong = request.problem == BulkProblem::NOT_FOUND;
            failed += wrong ? 1 : 0;
            refused += wrong ? 0 : 1;
            report_note("%s can't be read: %s", request.name.c_str(), request.error.c_str());
            why = why.empty() ? request.name + ": " + request.error : why;
        }
        if (stopping || (wanted.empty() && refused + failed == 0))
        {
            report_row(Result::SKIPPED, GROUP_NAMES[g], stopping ? "stopped" : "none picked");
            continue;
        }
        if (wanted.empty())
        {
            report_row(failed > 0 ? Result::FAIL : Result::NOT_SUPPORTED, GROUP_NAMES[g], "%s",
                       why.c_str());
            continue;
        }
        Tally tally;
        check_compare(check, wanted, tally);
        bool ok = failed == 0 && tally.different == 0 && tally.unreadable == 0 && !tally.lost;
        std::string text = std::to_string(wanted.size()) + " tags, " + check_tally_text(tally);
        text += g == (int)Group::PROGRAM_TAGS ? " (the library reads these by name too)" : "";
        text += why.empty() ? "" : "; can't be read: " + why;
        report_row(ok ? Result::PASS : Result::FAIL, GROUP_NAMES[g], "%s", text.c_str());
        check_reconnect(check, 20000);
    }
}

// The way apps with a screen read, for the four types it knows.
static void check_live(Check& check)
{
    constexpr int MOST_TAGS = 50;
    std::unique_ptr<Live> live = std::make_unique<Live>();
    live_init(live.get(), "PLC", PROTO_ABCIP, check.options.address.c_str(),
              std::max(check.options.every_ms / 4, MIN_PERIOD_MS));
    for (const std::string& name : check.picked)
    {
        const ReaderTag* tag = reader_find(check.reader, name);
        int type = tag == nullptr          ? -1
                   : tag->type == 0x00C1   ? TAG_BOOL
                   : tag->type == 0x00C3   ? TAG_INT
                   : tag->type == 0x00C4   ? TAG_DINT
                   : tag->type == 0x00CA   ? TAG_REAL
                   : (tag->type == 0x01C1) ? TAG_BOOL
                                           : -1;
        if (type >= 0 && live->tag_count < MOST_TAGS)
        {
            live_add_tag(live.get(), name.c_str(), type);
        }
    }
    if (live->tag_count == 0 || stopping)
    {
        report_row(Result::SKIPPED, "live tags",
                   stopping ? "stopped" : "no BOOL, INT, DINT or REAL");
        return;
    }

    auto run = [&](int polls, int ms)
    {
        int64_t end_ms = plc_monotonic_ms() + ms;
        int target = live->polls + polls;
        while (live->polls < target && plc_monotonic_ms() < end_ms && !stopping)
        {
            live_tick(live.get());
            check_pass(check, 2);
        }
        return live->polls >= target;
    };
    if (!run(1, 10000))
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, "live tags", "%s",
                   stopping ? "stopped" : plc_last_error());
        live_close(live.get());
        return;
    }
    int same = 0;
    int changing = 0;
    std::string first;
    for (int i = 0; i < live->tag_count; i++)
    {
        const Tag& tag = live->tags[i];
        bool right = false;
        bool steady = false;
        BulkValue before;
        BulkValue after;
        BulkValue value;
        std::string error;
        for (int attempt = 0; attempt < MOST_TRIES && !right && !stopping; attempt++)
        {
            bool read = reader_value(check.reader, tag.name, false, before, error) &&
                        run(2, 5000) && reader_value(check.reader, tag.name, false, after, error);
            value.type = tag.type == TAG_REAL   ? BulkType::REAL
                         : tag.type == TAG_BOOL ? BulkType::BOOL
                                                : BulkType::INTEGER;
            value.good = tag.last.good != 0;
            value.integer = tag.type == TAG_REAL ? 0 : tag.last.i;
            value.real = tag.type == TAG_REAL ? tag.last.f : 0.0;
            right = read && (reader_same(value, before) || reader_same(value, after));
            steady = read && reader_same(before, after);
        }
        same += right ? 1 : 0;
        changing += !right && !steady ? 1 : 0;
        if (!right && first.empty())
        {
            first = std::string(tag.name) + ": " + reader_value_text(value) + " live, " +
                    reader_value_text(after) + " by name " + error;
        }
    }
    bool ok = same + changing == live->tag_count && check.reader.connected;
    report_row(stopping ? Result::SKIPPED
               : ok     ? Result::PASS
                        : Result::FAIL,
               "live tags", "%d of %d the same as read one by one%s%s", same, live->tag_count,
               first.empty() ? "" : ": ", first.c_str());
    live_close(live.get());
    check_reconnect(check, 20000);
}

static void check_known(Check& check)
{
    int compared = 0;
    int wrong = 0;
    std::string first;
    for (const Known& known : KNOWN)
    {
        int index = find_leaf(check.poller, known.name);
        if (index < 0)
        {
            continue;
        }
        std::string text = reader_value_text(bulk_leaves(check.poller.bulk)[index].value);
        compared++;
        if (text != known.text)
        {
            wrong++;
            std::string line = std::string(known.name) + " is " + text + ", not " + known.text;
            report_note("%s", line.c_str());
            first = first.empty() ? line : first;
        }
    }
    for (const std::string& name : check.picked)
    {
        size_t at = name.find(".LT_Prog");
        int index = at != std::string::npos ? find_leaf(check.poller, name) : -1;
        if (index >= 0)
        {
            compared++;
            bool right = bulk_leaves(check.poller.bulk)[index].value.integer == 777;
            wrong += right ? 0 : 1;
            first = first.empty() && !right ? name + " is not 777" : first;
        }
    }
    if (compared == 0)
    {
        report_row(Result::SKIPPED, "known values", "no test tag with a known value was picked");
        return;
    }
    report_row(wrong == 0 ? Result::PASS : Result::FAIL, "known values",
               wrong == 0 ? "%d values are what the README says"
                          : "of %d values, %d are not what the README says: %s. Look in Studio",
               compared, wrong, first.c_str());
}

// Two things the manuals leave open: what an index of a BOOL array picks over the network, and
// what the list gives as its size.
static void check_bool_arrays(Check& check)
{
    const ReaderTag* chosen = nullptr;
    for (const std::string& name : check.picked)
    {
        const ReaderTag* tag = reader_find(check.reader, name);
        if (tag != nullptr && group_of(check.reader, *tag) == Group::BOOL_ARRAYS &&
            tag->sizes[0] >= 2 && (chosen == nullptr || tag->name == "LT_Bools"))
        {
            chosen = tag;
        }
    }
    if (chosen == nullptr || stopping)
    {
        report_row(Result::SKIPPED, "index of a BOOL array",
                   stopping ? "stopped" : "no BOOL array of 64 or more was picked");
        return;
    }
    uint16_t type = 0;
    unsigned ext = 0;
    std::vector<uint8_t> both;
    std::vector<uint8_t> second;
    int status = reader_raw(check.reader, chosen->name + "[0]", 2, type, both, ext);
    uint16_t second_type = 0;
    int second_status =
        reader_raw(check.reader, chosen->name + "[1]", 1, second_type, second, ext);
    report_note("%s[0], 2 elements: status 0x%02X type 0x%04X: %s", chosen->name.c_str(), status,
                type, reader_hex(std::string(both.begin(), both.end())).c_str());
    report_note("%s[1], 1 element: status 0x%02X type 0x%04X: %s", chosen->name.c_str(),
                second_status, second_type,
                reader_hex(std::string(second.begin(), second.end())).c_str());
    if (status != 0 || second_status != 0 || both.size() != 8)
    {
        report_row(Result::FAIL, "index of a BOOL array",
                   "the PLC answers otherwise than we think");
    }
    else if (memcmp(&both[0], &both[4], 4) == 0)
    {
        report_row(Result::SKIPPED, "index of a BOOL array",
                   "the first two words of %s are the same, so it can't be told",
                   chosen->name.c_str());
    }
    else
    {
        bool word = second.size() == 4 && memcmp(second.data(), &both[4], 4) == 0;
        report_row(word ? Result::PASS : Result::FAIL, "index of a BOOL array",
                   word ? "it picks a word of 32, as the library takes it"
                        : "it does not pick a word of 32, as the library takes it");
    }
    if (chosen->name == "LT_Bools")
    {
        report_row(chosen->sizes[0] == 2 ? Result::PASS : Result::FAIL, "size of a BOOL array",
                   "the list says %u for BOOL[64]; the library takes that for words of 32",
                   chosen->sizes[0]);
    }
}

static void check_hidden(Check& check)
{
    constexpr const char* HIDDEN = "LT_Hidden";
    if (!check.options.tags_file.empty() || stopping)
    {
        return;
    }
    const ReaderTag* tag = reader_find(check.reader, HIDDEN);
    BulkValue value;
    std::string error;
    bool read = reader_value(check.reader, HIDDEN, false, value, error);
    std::string asked = read ? "gives " + reader_value_text(value) : "answers " + error;
    report_row(tag == nullptr && !read ? Result::NOT_SUPPORTED : Result::PASS,
               "External Access None", "LT_Hidden is %s, and asked for by name the PLC %s%s",
               tag == nullptr ? "not in the list" : "in the list", asked.c_str(),
               tag == nullptr && !read ? ". The same as if it had not been made" : "");
    check_reconnect(check, 20000);
}

static void check_missing(Check& check)
{
    const BulkRequest& request = bulk_requests(check.poller.bulk).back();
    BulkValue value;
    std::string error;
    bool read = reader_value(check.reader, NO_SUCH_TAG, false, value, error);
    bool right = request.problem == BulkProblem::NOT_FOUND && !read;
    report_row(right ? Result::PASS : Result::FAIL, "a tag that is not there",
               "the library: %s. By name: %s",
               request.error.empty() ? "nothing wrong" : request.error.c_str(),
               read ? "a value" : error.c_str());
    check_reconnect(check, 20000);
}

static void check_steady(Check& check)
{
    Poller& poller = check.poller;
    const ReaderTag* counter = nullptr;
    for (const std::string& name : check.picked)
    {
        counter = name == "LT_Count" ? reader_find(check.reader, name) : counter;
    }
    std::vector<int> before = poller.updates;
    poller.longest_gap_ms = 0;
    int bad_looks = 0;
    int ups = 0;
    int others = 0;
    int64_t last = 0;
    bool have_last = false;
    int64_t from_ms = plc_monotonic_ms();
    int64_t end_ms = from_ms + check.options.seconds * 1000LL;
    while (plc_monotonic_ms() < end_ms && !stopping)
    {
        check_pass(check, 50);
        int good = 0;
        int known = 0;
        for (const BulkRequest& request : bulk_requests(poller.bulk))
        {
            if (request.leaf_count > 0 && request.problem == BulkProblem::NONE)
            {
                known++;
                good += bulk_leaves(poller.bulk)[request.first_leaf].value.good ? 1 : 0;
            }
        }
        bad_looks += good < known || known == 0 ? 1 : 0;
        int index = counter != nullptr ? find_leaf(poller, counter->name) : -1;
        if (index >= 0 && bulk_leaves(poller.bulk)[index].value.good)
        {
            int64_t value = bulk_leaves(poller.bulk)[index].value.integer;
            ups += have_last && value > last ? 1 : 0;
            others += have_last && value < last ? 1 : 0;
            last = value;
            have_last = true;
        }
    }
    double took_s = (double)(plc_monotonic_ms() - from_ms) / 1000.0;
    int fewest = INT32_MAX;
    for (size_t i = 0; i < check.picked.size(); i++)
    {
        if (bulk_requests(poller.bulk)[i].leaf_count > 0)
        {
            fewest = std::min(fewest, poller.updates[i] - before[i]);
        }
    }
    const BulkStatus& status = bulk_status(poller.bulk);
    int expected = (int)(took_s * 1000.0) / check.options.every_ms;
    bool any = fewest != INT32_MAX;
    bool ok = any && bad_looks == 0 && fewest >= expected * 8 / 10 - 1;
    report_row(stopping ? Result::SKIPPED
               : ok     ? Result::PASS
                        : Result::FAIL,
               "steady polling",
               "%.0f s, each tag read at least %d times of %d, never more than %.1f s apart, %d "
               "looks with a bad value, %d %% busy",
               took_s, any ? fewest : 0, expected, (double)poller.longest_gap_ms / 1000.0,
               bad_looks, status.busy_percent);
    if (counter != nullptr)
    {
        report_row(others > 0 ? Result::FAIL
                   : ups > 0  ? Result::PASS
                              : Result::SKIPPED,
                   "LT_Count counts",
                   ups + others > 0 ? "went up %d times and down %d times in %.0f s"
                                    : "it stood still: is its rung running?",
                   ups, others, took_s);
    }
}

static void check_round_trips(Check& check)
{
    constexpr int COUNT = 40;
    std::vector<double> took_ms;
    std::string error;
    for (int i = 0; i < COUNT && !stopping && check.reader.connected; i++)
    {
        check_pass(check, std::max(check.options.every_ms / NAMES_A_PERIOD, 1));
        ReaderIdentity identity;
        int64_t ticks = 0;
        int64_t end_ticks = 0;
        int64_t a_second = 0;
        QueryPerformanceFrequency((LARGE_INTEGER*)&a_second);
        QueryPerformanceCounter((LARGE_INTEGER*)&ticks);
        if (reader_identity(check.reader, identity, error))
        {
            QueryPerformanceCounter((LARGE_INTEGER*)&end_ticks);
            took_ms.push_back((double)(end_ticks - ticks) * 1000.0 / (double)a_second);
        }
    }
    if (took_ms.empty())
    {
        report_row(stopping ? Result::SKIPPED : Result::FAIL, "round trips", "%s",
                   stopping ? "stopped" : error.c_str());
        return;
    }
    std::sort(took_ms.begin(), took_ms.end());
    report_row(Result::PASS, "round trips",
               "a small message: %.1f ms at best, %.1f usually, %.1f at worst; the last one of "
               "the library %.1f ms",
               took_ms.front(), took_ms[took_ms.size() / 2], took_ms.back(),
               bulk_status(check.poller.bulk).round_trip_us / 1000.0);
}

static std::string leaf_type(const Check& check, int request, const BulkLeaf& leaf)
{
    const ReaderTag* tag = reader_find(check.reader, leaf.name);
    if (tag != nullptr)
    {
        return reader_type_text(check.reader, *tag);
    }
    const BulkRequest& info = bulk_requests(check.poller.bulk)[request];
    switch (leaf.value.type)
    {
        case BulkType::BOOL:
            return "BOOL";
        case BulkType::REAL:
            return "REAL";
        case BulkType::STRING:
            return "STRING";
        case BulkType::INTEGER:
            break;
    }
    size_t bracket = info.type.find('[');
    bool in_structure = leaf.name.find('.', info.name.size()) != std::string::npos;
    if (bracket != std::string::npos && !in_structure)
    {
        return info.type.substr(0, bracket);
    }
    return leaf.bits == 8 ? "SINT" : leaf.bits == 16 ? "INT" : leaf.bits == 64 ? "LINT" : "DINT";
}

// For a person to hold beside Studio.
static void show_values(Check& check)
{
    const std::vector<BulkRequest>& requests = bulk_requests(check.poller.bulk);
    const std::vector<BulkLeaf>& leaves = bulk_leaves(check.poller.bulk);
    int shown = 0;
    log_output("\nCompare some of these with Studio:");
    for (size_t i = 0; i < check.picked.size(); i++)
    {
        for (int k = 0; k < requests[i].leaf_count && k < LEAVES_IN_TABLE; k++)
        {
            const BulkLeaf& leaf = leaves[(size_t)requests[i].first_leaf + k];
            char line[MAX_NAME + 200];
            snprintf(line, sizeof(line), "%-40s %-8s %s", leaf.name.c_str(),
                     leaf_type(check, (int)i, leaf).c_str(),
                     reader_value_text(leaf.value).c_str());
            report_note("%s", line);
            if (shown < ROWS_ON_SCREEN)
            {
                log_output("  %s", line);
            }
            shown++;
        }
    }
    if (shown > ROWS_ON_SCREEN)
    {
        log_output("  ... %d more in the report", shown - ROWS_ON_SCREEN);
    }
    log_output("");
    report_row(Result::PASS, "values to compare", "%d of them, in the details below", shown);
}
