// Tests for bulk reading (library/src/bulk.hpp) against the virtual PLC. Plain functions that
// report each failure; exit code 1 if any failed.
//
//     bulk-tests.exe                   everything but the measurements, as parts side by side
//     bulk-tests.exe <part>            one part: kinds, rates, lost, many, download, late, long...
//     bulk-tests.exe speed             lookup and round times, CPU and memory
//     bulk-tests.exe hostile <n> [s] [a]  only the damaged replies: n of them, seed s, address
//     127.0.7.a

#include "bulk.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "vplc.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

constexpr int PORT = 44818;
#ifdef NDEBUG
constexpr int SMOOTH_TICK_US = 20000;  // a frame, roughly
constexpr int DAMAGED_TICK_US = 50000; // 9 to 16 ms by itself, 27 seen beside ten other suites
#else
constexpr int SMOOTH_TICK_US = 100000000; // a debug build's times say nothing
constexpr int DAMAGED_TICK_US = SMOOTH_TICK_US;
#endif

struct Part
{
    const char* name;
    int first_address; // 127.0.7.x, so that the parts do not meet
};
static const Part PARTS[] = { { "kinds", 61 },   { "rates", 62 },    { "lost", 63 },
                              { "many", 64 },    { "download", 65 }, { "hostile", 66 },
                              { "six", 68 },     { "late", 76 },     { "long", 78 },
                              { "list", 80 },    { "bits", 82 },     { "members", 84 },
                              { "changes", 86 }, { "lister", 88 } };

static char ADDRESS[32] = "127.0.7.74";
static char PROXY_ADDRESS[32] = "127.0.7.75";
static int first_address = 74;
static int checks = 0;
static int failures = 0;
static uint32_t random_state = 1;

// A Bulk, the PLC it reads, and what it has told so far.
struct Rig
{
    Vplc* plc = nullptr;
    Bulk* bulk = nullptr;
    int updated = 0;
    int layouts = 0;
    int states = 0;
    int64_t longest_us = 0;
    int64_t bulk_us = 0;
    int wrong = 0; // values that are not the ones their names stand for
    int compared = 0;
    bool verify = false;
};

static int run_parts(const char* exe);
static void check(bool ok, const char* what);
static uint32_t next_random();
static int64_t clock_us();
static double cycles_per_us();
static uint64_t thread_cycles();
static void start(Rig& rig);
static void stop(Rig& rig);
static void tick(Rig& rig);
static void run(Rig& rig, int ms);
static bool run_until_read(Rig& rig, int ms);
static int find_leaf(const Rig& rig, const char* name);
static bool is_number(const Rig& rig, const char* name, int64_t expected);
static bool is_real(const Rig& rig, const char* name, double expected);
static bool is_text(const Rig& rig, const char* name, const char* expected);
static std::string error_of(const Rig& rig, int request);

static void test_atomic();
static void test_structures();
static void test_names_that_fail();
static void test_not_whole();
static void test_rates();
static void test_change();
static void test_lost();
static void test_old();
static void test_odd_marker_count();
static void test_mode_by_name();
static void test_small_connection();
static void test_many();
static int identity(const std::string& name);
static void set_identities(Vplc* plc, int count);
static void test_download();
static void test_six();
static void test_late();
static void test_edit_storm();
static void test_empty_rate();
static void test_many_pieces();
static void test_long_download();
static std::string lower_name(const std::string& name);
static void shuffle(std::vector<std::string>& names);
static int count_messages(int asked, bool array, bool old, bool secret, bool& right);
static void test_member_messages();
static void set_shapes(Vplc* plc);
static void shape_type(Vplc* plc, int type, int inner);
static void test_member_changes();
static void test_member_kinds();
static void test_problems();
static void test_types();
static void test_shared_words();
static void test_shared_places();
static void serve(const char* address);
static void test_list(const char* exe);
static void test_lister();
static void test_lister_failing();
static void test_lister_many();
static void test_hostile(int rounds, uint32_t seed);
static size_t memory_bytes();
static void measure(int tags);

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        return run_parts(argv[0]);
    }
    std::string part = argv[1];
    for (const Part& known : PARTS)
    {
        if (part == known.name)
        {
            first_address = known.first_address;
        }
    }
    first_address = argc > 4 ? atoi(argv[4]) : first_address;
    snprintf(ADDRESS, sizeof(ADDRESS), "127.0.7.%d", first_address);
    snprintf(PROXY_ADDRESS, sizeof(PROXY_ADDRESS), "127.0.7.%d", first_address + 1);

    if (part == "speed")
    {
        measure(1000);
        measure(10000);
        measure(30000);
        return 0;
    }
    if (part == "kinds")
    {
        test_atomic();
        test_structures();
        test_names_that_fail();
        test_not_whole();
        test_old();
        test_odd_marker_count();
        test_mode_by_name();
        test_small_connection();
    }
    else if (part == "rates")
    {
        test_rates();
        test_change();
    }
    else if (part == "lost")
    {
        test_lost();
    }
    else if (part == "many")
    {
        test_many();
    }
    else if (part == "download")
    {
        test_download();
    }
    else if (part == "six")
    {
        test_six();
    }
    else if (part == "late")
    {
        test_late();
        test_edit_storm();
        test_empty_rate();
        test_many_pieces();
    }
    else if (part == "long")
    {
        test_long_download();
    }
    else if (part == "bits")
    {
        test_shared_places();
        test_shared_words();
    }
    else if (part == "members")
    {
        test_member_kinds();
        test_problems();
        test_types();
        test_member_messages();
    }
    else if (part == "changes")
    {
        test_member_changes();
    }
    else if (part == "list")
    {
        test_list(argv[0]);
    }
    else if (part == "lister")
    {
        test_lister();
        test_lister_failing();
        test_lister_many();
    }
    else if (part == "serve") // for the list part: that one waits, so its PLC is another process
    {
        serve(argc > 2 ? argv[2] : ADDRESS);
        return 0;
    }
    else if (part == "hostile")
    {
        test_hostile(argc > 2 ? atoi(argv[2]) : 5000, argc > 3 ? (uint32_t)atoi(argv[3]) : 1);
    }
    log_output("%s: %d checks, %d failed", part.c_str(), checks, failures);
    return failures > 0 || checks == 0 ? 1 : 0;
}

// Each part in a process of its own, all at once. A crash fails its part.
static int run_parts(const char* exe)
{
    HANDLE running[sizeof(PARTS) / sizeof(PARTS[0])];
    int count = 0;
    for (const Part& part : PARTS)
    {
        char command[1024];
        snprintf(command, sizeof(command), "\"%s\" %s", exe, part.name);
        STARTUPINFOA startup = {};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process = {};
        if (!CreateProcessA(nullptr, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                            &startup, &process))
        {
            log_error("can't start part %s", part.name);
            return 1;
        }
        CloseHandle(process.hThread);
        running[count++] = process.hProcess;
    }

    int failed = 0;
    for (int i = 0; i < count; i++)
    {
        DWORD code = 1;
        WaitForSingleObject(running[i], INFINITE);
        GetExitCodeProcess(running[i], &code);
        CloseHandle(running[i]);
        if (code != 0)
        {
            log_error("part %s failed (0x%08lX)", PARTS[i].name, code);
            failed = 1;
        }
    }
    return failed;
}

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s", what);
    }
}

static uint32_t next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static int64_t clock_us()
{
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (int64_t)((double)now.QuadPart * 1000000.0 / (double)frequency.QuadPart);
}

// This thread's own work, which another program on the same computer can't lengthen.
static uint64_t thread_cycles()
{
    ULONG64 cycles = 0;
    QueryThreadCycleTime(GetCurrentThread(), &cycles);
    return cycles;
}

// The best of a few short spins: one that was interrupted counts too few cycles for its time.
static double cycles_per_us()
{
    double best = 1.0;
    for (int i = 0; i < 20; i++)
    {
        int64_t from_us = clock_us();
        uint64_t from = thread_cycles();
        while (clock_us() - from_us < 1000)
        {
        }
        best = std::max(best, (double)(thread_cycles() - from) / (double)(clock_us() - from_us));
    }
    return best;
}

static void start(Rig& rig)
{
    rig.plc = vplc_create();
    rig.bulk = bulk_create("P", ADDRESS);
}

static void stop(Rig& rig)
{
    vplc_drop_clients(rig.plc); // nobody is left to answer the goodbye
    bulk_destroy(rig.bulk);
    vplc_destroy(rig.plc);
    rig = Rig();
}

static void tick(Rig& rig)
{
    vplc_tick(rig.plc);
    int64_t before = clock_us();
    bulk_tick(rig.bulk);
    int64_t took = clock_us() - before;
    rig.longest_us = std::max(rig.longest_us, took);
    rig.bulk_us += took;
    for (const BulkEvent& event : bulk_events(rig.bulk))
    {
        rig.updated += event.kind == BulkEventKind::UPDATED ? 1 : 0;
        rig.layouts += event.kind == BulkEventKind::LAYOUT ? 1 : 0;
        rig.states += event.kind == BulkEventKind::STATE ? 1 : 0;
        if (!rig.verify || event.kind != BulkEventKind::UPDATED)
        {
            continue;
        }
        const BulkRequest& request = bulk_requests(rig.bulk)[event.request];
        for (int i = 0; i < request.leaf_count; i++)
        {
            const BulkLeaf& leaf = bulk_leaves(rig.bulk)[request.first_leaf + i];
            if (leaf.value.good)
            {
                rig.compared++;
                int64_t value = leaf.value.type == BulkType::REAL ? (int64_t)leaf.value.real
                                                                  : leaf.value.integer;
                rig.wrong += value != identity(leaf.name) ? 1 : 0;
            }
        }
    }
}

static void run(Rig& rig, int ms)
{
    int64_t end = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        bulk_wait(&rig.bulk, 1, 1);
    }
}

// Until every request that can be read has been, after the newest layout.
static bool run_until_read(Rig& rig, int ms)
{
    int64_t end = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        if (bulk_status(rig.bulk).state != BulkState::READING)
        {
            continue;
        }
        bool all = true;
        for (const BulkLeaf& leaf : bulk_leaves(rig.bulk))
        {
            all = all && leaf.value.good;
        }
        if (all && !bulk_leaves(rig.bulk).empty())
        {
            return true;
        }
    }
    log_error("state %d: %s", (int)bulk_status(rig.bulk).state,
              bulk_status(rig.bulk).error.c_str());
    for (const BulkRequest& request : bulk_requests(rig.bulk))
    {
        if (!request.error.empty())
        {
            log_error("'%s': %s", request.name.c_str(), request.error.c_str());
        }
    }
    return false;
}

static int find_leaf(const Rig& rig, const char* name)
{
    const std::vector<BulkLeaf>& leaves = bulk_leaves(rig.bulk);
    for (size_t i = 0; i < leaves.size(); i++)
    {
        if (leaves[i].name == name)
        {
            return (int)i;
        }
    }
    return -1;
}

static bool is_number(const Rig& rig, const char* name, int64_t expected)
{
    int leaf = find_leaf(rig, name);
    if (leaf < 0)
    {
        log_error("no leaf '%s'", name);
        return false;
    }
    const BulkValue& value = bulk_leaves(rig.bulk)[leaf].value;
    if (!value.good || value.integer != expected)
    {
        log_error("'%s' is %lld, good %d", name, (long long)value.integer, value.good ? 1 : 0);
        return false;
    }
    return true;
}

static bool is_real(const Rig& rig, const char* name, double expected)
{
    int leaf = find_leaf(rig, name);
    return leaf >= 0 && bulk_leaves(rig.bulk)[leaf].value.good &&
           bulk_leaves(rig.bulk)[leaf].value.type == BulkType::REAL &&
           bulk_leaves(rig.bulk)[leaf].value.real == expected;
}

static bool is_text(const Rig& rig, const char* name, const char* expected)
{
    int leaf = find_leaf(rig, name);
    return leaf >= 0 && bulk_leaves(rig.bulk)[leaf].value.good &&
           bulk_leaves(rig.bulk)[leaf].value.type == BulkType::STRING &&
           bulk_leaves(rig.bulk)[leaf].value.text == expected;
}

static std::string error_of(const Rig& rig, int request)
{
    return bulk_requests(rig.bulk)[request].error;
}

// ---------------------------------------------------------------------------

static void test_atomic()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "Bool", TAG_BOOL, 1);
    vplc_add_tag(rig.plc, "Sint", VPLC_SINT, 1);
    vplc_add_tag(rig.plc, "Int", TAG_INT, 1);
    vplc_add_tag(rig.plc, "Dint", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "Lint", VPLC_LINT, 1);
    vplc_add_tag(rig.plc, "Usint", VPLC_USINT, 1);
    vplc_add_tag(rig.plc, "Uint", VPLC_UINT, 1);
    vplc_add_tag(rig.plc, "Udint", VPLC_UDINT, 1);
    vplc_add_tag(rig.plc, "Real", TAG_REAL, 1);
    vplc_add_tag(rig.plc, "Lreal", VPLC_LREAL, 1);
    vplc_add_tag(rig.plc, "Text", VPLC_STRING, 1);
    vplc_add_tag(rig.plc, "List", TAG_DINT, 3000);
    vplc_add_tag(rig.plc, "Flags", VPLC_DWORD, 4);
    vplc_add_tag(rig.plc, "Texts", VPLC_STRING, 60);
    vplc_add_tag(rig.plc, "Program:Main.Local", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "Program:Main.Locals", TAG_INT, 5);
    vplc_set_integer(rig.plc, "Bool", 1);
    vplc_set_integer(rig.plc, "Sint", -100);
    vplc_set_integer(rig.plc, "Int", -30000);
    vplc_set_integer(rig.plc, "Dint", -2000000000);
    vplc_set_integer(rig.plc, "Lint", -9000000000000000000);
    vplc_set_integer(rig.plc, "Usint", 200);
    vplc_set_integer(rig.plc, "Uint", 60000);
    vplc_set_integer(rig.plc, "Udint", 4000000000);
    vplc_set_real(rig.plc, "Real", 1.5);
    vplc_set_real(rig.plc, "Lreal", 1e200);
    vplc_set_text(rig.plc, "Text", "Gate 12 \xE9");
    vplc_set_integer(rig.plc, "Flags[37]", 1);
    vplc_set_integer(rig.plc, "Flags[127]", 1);
    vplc_set_text(rig.plc, "Texts[59]", "last");
    vplc_set_integer(rig.plc, "Program:Main.Local", 77);
    vplc_set_integer(rig.plc, "Program:Main.Locals[4]", 44);
    for (int i = 0; i < 3000; i++)
    {
        vplc_set_integer(rig.plc, ("List[" + std::to_string(i) + "]").c_str(), i * 3);
    }
    check(vplc_listen(rig.plc, ADDRESS) == 0, "listen");

    const char* plain[] = { "Bool",  "Sint", "Int",   "Dint", "Lint",  "Usint", "Uint",
                            "Udint", "Real", "Lreal", "Text", "Texts", "Flags", "List" };
    for (const char* name : plain)
    {
        bulk_add(rig.bulk, name, 50);
    }
    bulk_add(rig.bulk, "program:main.local", 50);
    bulk_add(rig.bulk, "\\Main.Locals", 50);
    bulk_add(rig.bulk, "dint.31", 50);
    bulk_add(rig.bulk, "Usint.3", 50);
    bulk_add(rig.bulk, "Flags[36]", 50);
    for (int i = 100; i < 110; i++) // these become one read
    {
        bulk_add(rig.bulk, ("List[" + std::to_string(i) + "]").c_str(), 50);
    }

    check(run_until_read(rig, 5000), "everything is read");
    check(is_number(rig, "Bool", 1) && is_number(rig, "Sint", -100), "BOOL and SINT");
    check(is_number(rig, "Int", -30000) && is_number(rig, "Dint", -2000000000), "INT and DINT");
    check(is_number(rig, "Lint", -9000000000000000000), "LINT");
    check(is_number(rig, "Usint", 200) && is_number(rig, "Uint", 60000), "USINT and UINT");
    check(is_number(rig, "Udint", 4000000000), "UDINT");
    check(is_real(rig, "Real", 1.5) && is_real(rig, "Lreal", 1e200), "REAL and LREAL");
    check(is_text(rig, "Text", "Gate 12 \xC3\xA9"), "STRING, as UTF-8");
    check(is_text(rig, "Texts[59]", "last") && is_text(rig, "Texts[0]", ""), "an array of STRING");
    check(is_number(rig, "Flags[37]", 1) && is_number(rig, "Flags[127]", 1) &&
              is_number(rig, "Flags[0]", 0) && find_leaf(rig, "Flags[128]") < 0,
          "an array of BOOL");
    for (const BulkRequest& request : bulk_requests(rig.bulk))
    {
        if (!request.error.empty())
        {
            log_error("'%s': %s", request.name.c_str(), request.error.c_str());
        }
    }
    check(is_number(rig, "Program:Main.Local", 77) && is_number(rig, "Program:Main.Locals[4]", 44),
          "a program's tags, whichever way they are written");
    check(is_number(rig, "Dint.31", 1) && is_number(rig, "Usint.3", 1), "a bit of a number");
    bool same = true;
    for (int i = 0; i < 3000; i++)
    {
        same = same && is_number(rig, ("List[" + std::to_string(i) + "]").c_str(), i * 3);
    }
    check(same, "an array longer than a message");
    const BulkStatus& status = bulk_status(rig.bulk);
    check(!status.by_name && status.lookups == 1 && status.mode == BulkMode::RUN &&
              status.error.empty(),
          "by instance, one lookup, running");

    vplc_set_mode(rig.plc, VplcMode::PROGRAM);
    run(rig, 1300);
    check(status.mode == BulkMode::PROGRAM && is_number(rig, "Int", -30000),
          "program mode is told, and values stay good");
    vplc_set_mode(rig.plc, VplcMode::FAULTED);
    run(rig, 1300);
    check(status.mode == BulkMode::FAULTED, "a fault is told");
    stop(rig);
}

static void test_structures()
{
    Rig rig;
    start(rig);
    int motor = vplc_add_type(rig.plc, "Motor");
    vplc_add_member(rig.plc, motor, "Running", TAG_BOOL, 1);
    vplc_add_member(rig.plc, motor, "Faulted", TAG_BOOL, 1);
    vplc_add_member(rig.plc, motor, "Speed", TAG_REAL, 1);
    vplc_add_member(rig.plc, motor, "Name", VPLC_STRING, 1);
    int pump = vplc_add_type(rig.plc, "Pump");
    vplc_add_member(rig.plc, pump, "Mode", VPLC_SINT, 1);
    for (int i = 0; i < 11; i++) // more than one hidden SINT
    {
        vplc_add_member(rig.plc, pump, ("Bit" + std::to_string(i)).c_str(), TAG_BOOL, 1);
    }
    vplc_add_member(rig.plc, pump, "Motors", motor, 3);
    vplc_add_member(rig.plc, pump, "Counts", TAG_INT, 5);
    vplc_add_member(rig.plc, pump, "Total", VPLC_LINT, 1);
    vplc_add_member(rig.plc, pump, "Alarms", VPLC_DWORD, 2);
    int plant = vplc_add_type(rig.plc, "Plant"); // larger than a message
    vplc_add_member(rig.plc, plant, "Pumps", pump, 20);
    vplc_add_member(rig.plc, plant, "Last", TAG_DINT, 1);

    vplc_add_tag(rig.plc, "P1", pump, 1);
    vplc_add_tag(rig.plc, "Lines", pump, 25);
    vplc_add_tag(rig.plc, "Plant", plant, 1);
    const char* ones[] = { "P1.Bit0",       "P1.Bit10",     "P1.Motors[2].Running",
                           "P1.Alarms[33]", "P1.Counts[4]", "Lines[24].Motors[1].Faulted",
                           "Plant.Last" };
    for (const char* path : ones)
    {
        check(vplc_set_integer(rig.plc, path, 1) == 0, "set a member");
    }
    vplc_set_integer(rig.plc, "P1.Mode", -3);
    vplc_set_integer(rig.plc, "P1.Total", 123456789012);
    vplc_set_real(rig.plc, "P1.Motors[1].Speed", 47.5);
    vplc_set_text(rig.plc, "P1.Motors[1].Name", "North");
    vplc_set_text(rig.plc, "Plant.Pumps[19].Motors[2].Name", "far end");
    vplc_listen(rig.plc, ADDRESS);

    bulk_add(rig.bulk, "P1", 50);
    bulk_add(rig.bulk, "Lines", 50);
    bulk_add(rig.bulk, "Plant", 50);
    bulk_add(rig.bulk, "lines[24].motors[1]", 50);
    bulk_add(rig.bulk, "P1.Motors[1].Speed", 50);
    bulk_add(rig.bulk, "P1.Motors", 50);
    check(run_until_read(rig, 5000), "everything is read");

    // 1 + 11 + 3 x 4 + 5 + 1 + 64
    check(bulk_requests(rig.bulk)[0].leaf_count == 94, "every visible member is a leaf");
    check(bulk_requests(rig.bulk)[1].leaf_count == 25 * 94, "an array of structures");
    check(bulk_requests(rig.bulk)[2].leaf_count == 20 * 94 + 1, "nested three deep");
    bool hidden = false;
    for (const BulkLeaf& leaf : bulk_leaves(rig.bulk))
    {
        hidden = hidden || leaf.name.find("ZZZZ") != std::string::npos;
    }
    check(!hidden, "hidden members stay hidden");
    check(is_number(rig, "P1.Bit0", 1) && is_number(rig, "P1.Bit1", 0) &&
              is_number(rig, "P1.Bit10", 1) && is_number(rig, "P1.Bit9", 0),
          "packed BOOLs");
    check(is_number(rig, "P1.Mode", -3) && is_number(rig, "P1.Total", 123456789012) &&
              is_number(rig, "P1.Counts[4]", 1) && is_number(rig, "P1.Alarms[33]", 1) &&
              is_number(rig, "P1.Alarms[32]", 0),
          "numbers and arrays in a structure");
    check(is_real(rig, "P1.Motors[1].Speed", 47.5) && is_text(rig, "P1.Motors[1].Name", "North") &&
              is_number(rig, "P1.Motors[2].Running", 1),
          "a structure in a structure");
    check(is_number(rig, "Lines[24].Motors[1].Faulted", 1) &&
              bulk_leaves(rig.bulk)[bulk_requests(rig.bulk)[3].first_leaf].name ==
                  "Lines[24].Motors[1].Running" &&
              is_number(rig, "Lines[23].Motors[1].Faulted", 0),
          "one element's member, spelled as the PLC does");
    check(is_text(rig, "Plant.Pumps[19].Motors[2].Name", "far end") &&
              is_number(rig, "Plant.Last", 1),
          "a structure read in pieces");
    check(bulk_status(rig.bulk).lookups == 1, "with one lookup");
    stop(rig);
}

static void test_names_that_fail()
{
    Rig rig;
    start(rig);
    int type = vplc_add_type(rig.plc, "T");
    vplc_add_member(rig.plc, type, "A", TAG_DINT, 4);
    vplc_add_tag(rig.plc, "S", type, 2);
    vplc_add_tag(rig.plc, "Good", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "List", TAG_DINT, 10);
    vplc_add_tag(rig.plc, "Huge", TAG_DINT, 60000);
    vplc_listen(rig.plc, ADDRESS);

    const char* wrong[] = { "",
                            "Nope",
                            "Nope.A",
                            "Good.A",
                            "Good[0]",
                            "Good.32",
                            "List[10]",
                            "List[1,2]",
                            "List[",
                            "List[1",
                            "List[x]",
                            "S[0].B",
                            "S.A",
                            "S[2].A[0]",
                            "S[0].A[4]",
                            "S[0].",
                            ".",
                            "Program:No.X",
                            "\\No.X",
                            "\\No",
                            "List[1]x",
                            "Good.1.2",
                            "List[99999999999]",
                            "S[0].A.0" };
    for (const char* name : wrong)
    {
        bulk_add(rig.bulk, name, 50);
    }
    int good = bulk_add(rig.bulk, "Good", 50);
    int huge = bulk_add(rig.bulk, "Huge", 1000);
    check(run_until_read(rig, 5000), "the good ones are read in spite of the others");
    for (int i = 0; i < (int)(sizeof(wrong) / sizeof(wrong[0])); i++)
    {
        const BulkRequest& request = bulk_requests(rig.bulk)[i];
        if (request.error.empty() || request.leaf_count != 0)
        {
            log_error("'%s' has %d leaves and error '%s'", wrong[i], request.leaf_count,
                      request.error.c_str());
        }
        check(!request.error.empty() && request.leaf_count == 0, "a wrong name says why");
        // Names that could be a tag's are not found; the others make no sense.
        const char* senseless[] = { "",      "List[", "List[1",   "List[x]",  "S.A",
                                    "S[0].", ".",     "List[1]x", "Good.1.2", "S[0].A.0" };
        bool nonsense = false;
        for (const char* name : senseless)
        {
            nonsense = nonsense || strcmp(name, wrong[i]) == 0;
        }
        BulkProblem expected = nonsense ? BulkProblem::UNUSABLE : BulkProblem::NOT_FOUND;
        if (strcmp(wrong[i], "List[99999999999]") != 0)
        {
            check(request.problem == expected, wrong[i]);
        }
    }
    check(error_of(rig, good).empty(), "the good one has no error");
    check(bulk_requests(rig.bulk)[huge].leaf_count == 50000 &&
              !bulk_requests(rig.bulk)[huge].note.empty() && error_of(rig, huge).empty(),
          "too many values: the first ones are read, and it says so");

    // Asked for while it runs.
    int later = bulk_add(rig.bulk, "List[3]", 50);
    int64_t end = plc_monotonic_ms() + 5000;
    while (plc_monotonic_ms() < end && find_leaf(rig, "List[3]") < 0)
    {
        tick(rig);
    }
    run_until_read(rig, 5000);
    check(bulk_requests(rig.bulk)[later].leaf_count == 1 && is_number(rig, "List[3]", 0) &&
              rig.layouts == 2,
          "a tag added later");
    stop(rig);
}

// Structures of Rockwell's own, and ones with a member that allows no access, are read member by
// member.
static void test_not_whole()
{
    Rig rig;
    start(rig);
    int module = vplc_add_type(rig.plc, "AB:Embedded:I");
    vplc_add_member(rig.plc, module, "Data", TAG_DINT, 1);
    vplc_add_member(rig.plc, module, "Status", TAG_INT, 3);
    vplc_add_member(rig.plc, module, "Ready", TAG_BOOL, 1);
    int holder = vplc_add_type(rig.plc, "Holder");
    vplc_add_member(rig.plc, holder, "Module", module, 2);
    vplc_add_member(rig.plc, holder, "Label", VPLC_STRING, 1);
    int secret = vplc_add_type(rig.plc, "Secret");
    vplc_add_member(rig.plc, secret, "Open", TAG_DINT, 1);
    vplc_add_member(rig.plc, secret, "Flags", VPLC_DWORD, 2);
    vplc_set_secret_member(rig.plc, secret);
    vplc_add_tag(rig.plc, "H", holder, 1);
    vplc_add_tag(rig.plc, "S", secret, 4);
    vplc_set_integer(rig.plc, "H.Module[1].Status[2]", 9);
    vplc_set_integer(rig.plc, "H.Module[1].Ready", 1);
    vplc_set_text(rig.plc, "H.Label", "x");
    vplc_set_integer(rig.plc, "S[3].Open", 12);
    vplc_set_integer(rig.plc, "S[3].Flags[31]", 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "H", 50);
    bulk_add(rig.bulk, "S", 50);
    check(run_until_read(rig, 5000), "they are read");
    check(bulk_requests(rig.bulk)[0].leaf_count == 11, "all the members of a module's type");
    check(is_number(rig, "H.Module[1].Status[2]", 9) && is_number(rig, "H.Module[1].Ready", 1) &&
              is_text(rig, "H.Label", "x"),
          "with their values");
    check(bulk_requests(rig.bulk)[1].leaf_count == 260 && is_number(rig, "S[3].Open", 12) &&
              is_number(rig, "S[3].Flags[31]", 1) && is_number(rig, "S[3].Flags[30]", 0),
          "and those of a UDT the PLC refused to give whole");
    run(rig, 300);
    check(bulk_status(rig.bulk).lookups == 2, "which it tried once");
    stop(rig);
}

static void test_rates()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "Fast", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "Slow", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "Long", TAG_DINT, 40000);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "Fast", 20);
    bulk_add(rig.bulk, "Slow", 500);
    bulk_add(rig.bulk, "Long", 500);
    run_until_read(rig, 3000);

    int count[3] = {};
    int64_t end = plc_monotonic_ms() + 2000;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        for (const BulkEvent& event : bulk_events(rig.bulk))
        {
            if (event.kind == BulkEventKind::UPDATED)
            {
                count[event.request]++;
            }
        }
        bulk_wait(&rig.bulk, 1, 1);
    }
    log_output("  in 2 s: %d at 20 ms, %d and %d at 500 ms, busy %d%%", count[0], count[1],
               count[2], bulk_status(rig.bulk).busy_percent);
    check(count[0] >= 85 && count[0] <= 102, "the fast one keeps its rate beside a long one");
    check(count[1] >= 3 && count[1] <= 5 && count[2] >= 3 && count[2] <= 5,
          "and so do the others");
    int busy = bulk_status(rig.bulk).busy_percent;
    check(busy > 0 && busy < 100, "it knows how busy it is");
    stop(rig);

    // Forty messages every 10 ms, and a loop that comes round once a millisecond.
    start(rig);
    vplc_add_tag(rig.plc, "Long", TAG_DINT, 40000);
    vplc_add_tag(rig.plc, "Small", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "Long", 10);
    bulk_add(rig.bulk, "Small", 1000);
    int64_t until = plc_monotonic_ms() + 1500;
    while (plc_monotonic_ms() < until)
    {
        tick(rig);
        net_sleep(1);
    }
    log_output("  too much asked for: busy %d%%", bulk_status(rig.bulk).busy_percent);
    check(bulk_status(rig.bulk).busy_percent > 200, "over 100 when it can't keep up");
    stop(rig);
}

static void test_change()
{
    Rig rig;
    start(rig);
    int a = vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "B", TAG_DINT, 1);
    vplc_set_integer(rig.plc, "A", 1);
    vplc_set_integer(rig.plc, "B", 2);
    vplc_listen(rig.plc, ADDRESS);
    int request_a = bulk_add(rig.bulk, "A", 20);
    bulk_add(rig.bulk, "B", 20);
    int request_new = bulk_add(rig.bulk, "New", 20);
    run_until_read(rig, 3000);
    check(!error_of(rig, request_new).empty(), "not there yet");

    // Deleted online, and its number given to another tag.
    vplc_remove_tag(rig.plc, a);
    vplc_add_tag(rig.plc, "New", TAG_DINT, 1);
    vplc_set_integer(rig.plc, "New", 3);
    int lookups = bulk_status(rig.bulk).lookups;
    run(rig, 300);
    check(bulk_status(rig.bulk).lookups > lookups, "an online edit is noticed");
    check(!error_of(rig, request_a).empty() && is_number(rig, "New", 3) && is_number(rig, "B", 2),
          "the old tag is gone and the new one is read");

    vplc_set_locked(rig.plc, true);
    run(rig, 300);
    check(is_number(rig, "B", 2) && !bulk_status(rig.bulk).by_name, "a locked controller is read");
    int locked_lookups = bulk_status(rig.bulk).lookups;
    run(rig, 300);
    check(bulk_status(rig.bulk).lookups == locked_lookups,
          "and looked up once, not again and again");
    vplc_set_locked(rig.plc, false);
    run(rig, 300);
    check(bulk_status(rig.bulk).lookups == locked_lookups + 1, "and once more when unlocked");

    // A download that takes a while.
    vplc_download_begin(rig.plc);
    run(rig, 1000);
    check(bulk_status(rig.bulk).state == BulkState::LOOKING_UP &&
              bulk_status(rig.bulk).error.find("download") != std::string::npos,
          "a download is waited for, and said");
    vplc_download_end(rig.plc);
    run(rig, 1500);
    check(bulk_status(rig.bulk).state == BulkState::READING && is_number(rig, "New", 3),
          "and it reads on afterwards");
    stop(rig);
}

static void test_lost()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "B", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 50);
    bulk_add(rig.bulk, "B", 50);
    run_until_read(rig, 3000);

    rig.updated = 0;
    vplc_drop_clients(rig.plc);
    vplc_set_silent(rig.plc, true);
    run(rig, 200);
    check(bulk_status(rig.bulk).state == BulkState::DOWN && !bulk_status(rig.bulk).error.empty(),
          "a lost PLC is down, and says why");
    check(!bulk_leaves(rig.bulk)[0].value.good && !bulk_leaves(rig.bulk)[1].value.good &&
              rig.updated == 2,
          "its values are bad, and each request is told once");

    rig.longest_us = 0;
    run(rig, 8000); // one try at a PLC that accepts and then says nothing
    check(rig.updated == 2, "and not again at the next try");
    check(rig.longest_us < SMOOTH_TICK_US, "a silent PLC does not hold up the loop");
    vplc_set_silent(rig.plc, false);
    check(run_until_read(rig, 8000), "it comes back by itself");
    check(bulk_status(rig.bulk).error.empty(), "with no error left");

    rig.longest_us = 0;
    vplc_set_silent(rig.plc, true); // silent in the middle of reading
    run(rig, 2500);
    check(bulk_status(rig.bulk).state == BulkState::DOWN && !bulk_leaves(rig.bulk)[0].value.good,
          "silence is noticed");
    check(rig.longest_us < SMOOTH_TICK_US, "without waiting for it");
    stop(rig);
}

static void test_old()
{
    for (int kind = 0; kind < 2; kind++)
    {
        Rig rig;
        start(rig);
        int type = vplc_add_type(rig.plc, "Pair");
        vplc_add_member(rig.plc, type, "Left", TAG_DINT, 1);
        vplc_add_member(rig.plc, type, "Right", TAG_REAL, 1);
        int big = vplc_add_type(rig.plc, "Big");
        vplc_add_member(rig.plc, big, "Pairs", type, 800);
        vplc_add_tag(rig.plc, "Plain", TAG_DINT, 1);
        vplc_add_tag(rig.plc, "Both", type, 1);
        vplc_add_tag(rig.plc, "Big", big, 1);
        vplc_set_integer(rig.plc, "Plain", 5);
        vplc_set_real(rig.plc, "Both.Right", 2.5);
        vplc_set_integer(rig.plc, "Big.Pairs[799].Left", 6);
        if (kind == 0)
        {
            vplc_set_old_firmware(rig.plc, true);
        }
        else
        {
            vplc_set_no_change_markers(rig.plc, true);
        }
        vplc_listen(rig.plc, ADDRESS);
        bulk_add(rig.bulk, "Plain", 50);
        bulk_add(rig.bulk, "Both", 50);
        bulk_add(rig.bulk, "Big", 50);
        check(run_until_read(rig, 5000), "a PLC without numbers or markers is read");
        check(bulk_status(rig.bulk).by_name, "by name");
        check(is_number(rig, "Plain", 5) && is_real(rig, "Both.Right", 2.5) &&
                  is_number(rig, "Big.Pairs[799].Left", 6),
              "structures included");
        stop(rig);
    }
}

static void test_odd_marker_count()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "B", TAG_DINT, 1);
    vplc_set_integer(rig.plc, "A", 1);
    vplc_set_integer(rig.plc, "B", 2);
    vplc_set_odd_marker_count(rig.plc, true);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 20);
    bulk_add(rig.bulk, "B", 20);
    check(run_until_read(rig, 5000) && !bulk_status(rig.bulk).by_name,
          "markers with the count of the manual's example are markers");
    int lookups = bulk_status(rig.bulk).lookups;
    vplc_download_begin(rig.plc);
    vplc_download_end(rig.plc);
    vplc_set_integer(rig.plc, "A", 1);
    vplc_set_integer(rig.plc, "B", 2);
    run(rig, 3000);
    check(bulk_status(rig.bulk).lookups > lookups && is_number(rig, "A", 1) &&
              is_number(rig, "B", 2),
          "and tell of a download");
    stop(rig);
}

// One tag in pieces, asked for again as soon as it is there, must not keep the mode from being
// read.
static void test_mode_by_name()
{
    Rig rig;
    start(rig);
    int large = vplc_add_type(rig.plc, "Large");
    vplc_add_member(rig.plc, large, "Items", TAG_DINT, 3000);
    vplc_add_tag(rig.plc, "Large", large, 1);
    vplc_set_old_firmware(rig.plc, true);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "Large", 1);
    check(run_until_read(rig, 5000) && bulk_status(rig.bulk).by_name, "a large one, by name");
    run(rig, 1500);
    check(bulk_status(rig.bulk).mode == BulkMode::RUN, "in run mode");
    vplc_set_mode(rig.plc, VplcMode::PROGRAM);
    run(rig, 2500);
    check(bulk_status(rig.bulk).mode == BulkMode::PROGRAM, "and then in program mode");
    stop(rig);
}

static void test_small_connection()
{
    Rig rig;
    start(rig);
    int type = vplc_add_type(rig.plc, "Wide");
    vplc_add_member(rig.plc, type, "Values", TAG_DINT, 200);
    vplc_add_tag(rig.plc, "W", type, 3);
    vplc_add_tag(rig.plc, "List", TAG_DINT, 500);
    vplc_set_integer(rig.plc, "W[2].Values[199]", 8);
    vplc_set_integer(rig.plc, "List[499]", 9);
    vplc_set_refuse_large_open(rig.plc, true);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "W", 50);
    bulk_add(rig.bulk, "List", 50);
    check(run_until_read(rig, 5000), "a PLC that allows 500 bytes a message is read");
    check(is_number(rig, "W[2].Values[199]", 8) && is_number(rig, "List[499]", 9), "to the end");
    stop(rig);
}

static void test_many()
{
    Rig rig;
    start(rig);
    for (int i = 0; i < 20000; i++)
    {
        char name[64];
        snprintf(name, sizeof(name), "Conveyor_Speed_Id_%05d", i);
        vplc_add_tag(rig.plc, name, TAG_DINT, 1);
        vplc_set_integer(rig.plc, name, identity(name));
        bulk_add(rig.bulk, name, 1000);
    }
    vplc_listen(rig.plc, ADDRESS);
    rig.verify = true;
    check(run_until_read(rig, 20000), "20,000 tags are read");
    check(rig.wrong == 0 && rig.compared >= 20000, "each with its own value");
    check(rig.updated >= 20000, "each told");
    check(rig.longest_us < SMOOTH_TICK_US, "without a long tick");
    log_output("  20,000 tags: longest tick %d us", (int)rig.longest_us);
    stop(rig);
}

// A tag's value tells which tag it is, so that a value read for another can't pass.
static int identity(const std::string& name)
{
    uint32_t hash = 2166136261u;
    for (char letter : name)
    {
        hash = (hash ^ (uint8_t)letter) * 16777619u;
    }
    return (int)(hash % 1000000) + 1; // small enough for a REAL to hold exactly, and never zero
}

static void set_identities(Vplc* plc, int count)
{
    for (int i = 0; i < count; i++)
    {
        std::string name = "Tag" + std::to_string(i);
        vplc_set_integer(plc, name.c_str(), identity(name));
        name = "Real" + std::to_string(i);
        vplc_set_real(plc, name.c_str(), identity(name));
    }
    const char* members[] = { "First", "Second", "Extra" };
    for (int i = 0; i < count / 10; i++)
    {
        for (const char* member : members)
        {
            std::string name = "Unit" + std::to_string(i) + "." + member;
            vplc_set_integer(plc, name.c_str(), identity(name));
        }
    }
    for (int i = 0; i < 1500; i++)
    {
        std::string name = "Large.Items[" + std::to_string(i) + "]";
        vplc_set_integer(plc, name.c_str(), identity(name));
    }
}

// Downloads and online edits at every moment of the reading. No value may ever be another tag's.
static void test_download()
{
    constexpr int COUNT = 300;
    Rig rig;
    start(rig);
    int unit = vplc_add_type(rig.plc, "Unit");
    vplc_add_member(rig.plc, unit, "First", TAG_DINT, 1);
    vplc_add_member(rig.plc, unit, "Second", TAG_DINT, 1);
    int large = vplc_add_type(rig.plc, "Large"); // read in pieces
    vplc_add_member(rig.plc, large, "Items", TAG_DINT, 1500);
    std::vector<int> spare;
    for (int i = 0; i < COUNT; i++)
    {
        std::string number = std::to_string(i);
        vplc_add_tag(rig.plc, ("Tag" + number).c_str(), TAG_DINT, 1);
        vplc_add_tag(rig.plc, ("Real" + number).c_str(), TAG_REAL, 1);
        bulk_add(rig.bulk, ("Tag" + number).c_str(), 10);
        bulk_add(rig.bulk, ("Real" + number).c_str(), 10);
        if (i < COUNT / 10)
        {
            vplc_add_tag(rig.plc, ("Unit" + number).c_str(), unit, 1);
            bulk_add(rig.bulk, ("Unit" + number).c_str(), 10);
        }
    }
    vplc_add_tag(rig.plc, "Large", large, 1);
    bulk_add(rig.bulk, "Large", 10);
    set_identities(rig.plc, COUNT);
    vplc_listen(rig.plc, ADDRESS);
    check(run_until_read(rig, 5000), "everything is read");
    rig.verify = true;

    int changes = 0;
    int64_t end = plc_monotonic_ms() + 12000;
    while (plc_monotonic_ms() < end)
    {
        int ticks = (int)(next_random() % 60); // so that a change falls anywhere, mid-lookup too
        for (int i = 0; i < ticks; i++)
        {
            tick(rig);
        }
        switch (next_random() % 4)
        {
            case 0: // a download with the same tags: new numbers
                vplc_download_begin(rig.plc);
                vplc_download_end(rig.plc);
                break;
            case 1: // a UDT gets or loses a member, and the others move
                vplc_download_begin(rig.plc);
                vplc_clear_type(rig.plc, unit);
                vplc_add_member(rig.plc, unit, "Second", TAG_DINT, 1);
                if (next_random() % 2 == 0)
                {
                    vplc_add_member(rig.plc, unit, "Extra", TAG_DINT, 1);
                }
                vplc_add_member(rig.plc, unit, "First", TAG_DINT, 1);
                vplc_download_end(rig.plc);
                break;
            case 2: // a download that takes some ticks
                vplc_download_begin(rig.plc);
                for (int i = 0; i < 10; i++)
                {
                    tick(rig);
                }
                vplc_download_end(rig.plc);
                break;
            case 3: // online: a tag deleted, and its number given to another
            {
                std::string name = "Spare" + std::to_string(changes);
                int tag = vplc_add_tag(rig.plc, name.c_str(), TAG_DINT, 1);
                if (!spare.empty())
                {
                    vplc_remove_tag(rig.plc, spare.back());
                    spare.pop_back();
                }
                spare.push_back(tag);
                break;
            }
        }
        set_identities(rig.plc, COUNT);
        changes++;
        if (next_random() % 4 == 0) // time enough to get through
        {
            run(rig, 600);
        }
    }
    log_output("  %d program changes, %d values compared, %d wrong, %d lookups", changes,
               rig.compared, rig.wrong, bulk_status(rig.bulk).lookups);
    check(changes > 20 && rig.compared > 10000, "there was something to see");
    check(rig.wrong == 0, "no value was ever another tag's");
    run(rig, 1500);
    check(bulk_status(rig.bulk).state == BulkState::READING, "it is reading at the end");
    stop(rig);
}

static void test_six()
{
    Vplc* plcs[6];
    Bulk* bulks[6];
    for (int i = 0; i < 6; i++)
    {
        plcs[i] = vplc_create();
        vplc_add_tag(plcs[i], "Number", TAG_DINT, 1);
        vplc_set_integer(plcs[i], "Number", 100 + i);
        std::string address = "127.0.7." + std::to_string(first_address + i);
        vplc_listen(plcs[i], address.c_str());
        bulks[i] = bulk_create(("P" + std::to_string(i)).c_str(), address.c_str());
        bulk_add(bulks[i], "Number", 100);
    }

    int updated[6] = {};
    int passes = 0;
    int64_t end = plc_monotonic_ms() + 2000;
    while (plc_monotonic_ms() < end)
    {
        for (int i = 0; i < 6; i++)
        {
            vplc_tick(plcs[i]);
            bulk_tick(bulks[i]);
            for (const BulkEvent& event : bulk_events(bulks[i]))
            {
                updated[i] += event.kind == BulkEventKind::UPDATED ? 1 : 0;
            }
        }
        bulk_wait(bulks, 6, 5);
        passes++;
    }
    bool all = true;
    for (int i = 0; i < 6; i++)
    {
        all = all && updated[i] >= 15 && updated[i] <= 21 &&
              bulk_leaves(bulks[i])[0].value.integer == 100 + i;
        vplc_drop_clients(plcs[i]);
        bulk_destroy(bulks[i]);
        vplc_destroy(plcs[i]);
    }
    check(all, "six PLCs in one loop, each with its own value and rate");
    check(passes < 2000, "and it sleeps between");
}

// The loop is held up with an answer waiting. What it says is old news.
static void test_late()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_set_integer(rig.plc, "A", 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 10);
    run_until_read(rig, 3000);

    for (int held_ms : { 2500, 6000 })
    {
        int64_t requests = vplc_request_count(rig.plc);
        while (vplc_request_count(rig.plc) == requests)
        {
            bulk_tick(rig.bulk);
            vplc_tick(rig.plc);
        }
        int64_t old = vplc_get_integer(rig.plc, "A");
        vplc_set_integer(rig.plc, "A", old + 1);
        net_sleep(held_ms);
        bool stale = false;
        bool went_bad = false;
        int64_t end = plc_monotonic_ms() + 1000;
        while (plc_monotonic_ms() < end)
        {
            bulk_tick(rig.bulk);
            for (const BulkEvent& event : bulk_events(rig.bulk))
            {
                if (event.kind == BulkEventKind::UPDATED)
                {
                    const BulkValue& value = bulk_leaves(rig.bulk)[0].value;
                    stale = stale || (value.good && value.integer == old);
                    went_bad = went_bad || !value.good;
                }
            }
            vplc_tick(rig.plc);
        }
        check(!stale, "a late answer is not given out as new");
        check(went_bad == (held_ms > 5000), "nothing read for 5 s is bad, and less is not");
        check(is_number(rig, "A", old + 1), "and the new value follows");
    }
    stop(rig);
}

// Somebody edits the program faster than the tags can be listed.
static void test_edit_storm()
{
    Rig rig;
    start(rig);
    for (int i = 0; i < 3000; i++)
    {
        vplc_add_tag(rig.plc, ("Some_Filler_Tag_" + std::to_string(i)).c_str(), TAG_DINT, 1);
    }
    vplc_add_tag(rig.plc, "Z", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "Z", 100);
    run_until_read(rig, 5000);

    int64_t end = plc_monotonic_ms() + 7000;
    int64_t next = 0;
    int edits = 0;
    while (plc_monotonic_ms() < end)
    {
        if (plc_monotonic_ms() > next)
        {
            vplc_add_tag(rig.plc, ("New" + std::to_string(edits++)).c_str(), TAG_DINT, 1);
            next = plc_monotonic_ms() + 60;
        }
        tick(rig);
        net_sleep(8);
    }
    check(!bulk_leaves(rig.bulk)[0].value.good, "a value nobody could look at for 5 s is bad");
    check(run_until_read(rig, 3000), "and good again once the editing stops");
    stop(rig);
}

static void test_empty_rate()
{
    Rig rig;
    start(rig);
    int type = vplc_add_type(rig.plc, "Hidden");
    vplc_add_member(rig.plc, type, "__Inside", TAG_DINT, 1);
    vplc_add_tag(rig.plc, "H", type, 1);
    vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 1000);
    int hidden = bulk_add(rig.bulk, "H", 200);
    run_until_read(rig, 3000);
    check(!error_of(rig, hidden).empty(), "nothing in it to read, and it says so");

    int passes = 0;
    int64_t end = plc_monotonic_ms() + 2000;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        bulk_wait(&rig.bulk, 1, 100);
        passes++;
    }
    log_output("  a rate with nothing to read: %d passes in 2 s", passes);
    check(passes < 100, "it does not keep the loop awake");
    stop(rig);
}

// Member by member is a read for each: there is a limit to what one request may take.
static void test_many_pieces()
{
    Rig rig;
    start(rig);
    int type = vplc_add_type(rig.plc, "AB:Many:I");
    for (int i = 0; i < 5; i++)
    {
        vplc_add_member(rig.plc, type, ("M" + std::to_string(i)).c_str(), TAG_DINT, 1);
    }
    vplc_add_tag(rig.plc, "Modules", type, 4000);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "Modules", 1000);
    check(run_until_read(rig, 20000), "it is read");
    check(bulk_requests(rig.bulk)[0].leaf_count == 10000 &&
              !bulk_requests(rig.bulk)[0].note.empty(),
          "up to the limit, and it says so");
    log_output("  10,000 pieces: longest tick %d us", (int)rig.longest_us);
    check(rig.longest_us < SMOOTH_TICK_US, "without a long tick");
    stop(rig);
}

// A download longer than the reader's patience, beside an old PLC that gets a tag online.
static void test_long_download()
{
    Rig rig;
    start(rig);
    vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    int b = vplc_add_tag(rig.plc, "B", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 100);
    int request_b = bulk_add(rig.bulk, "B", 100);
    run_until_read(rig, 3000);

    Rig old;
    old.plc = vplc_create();
    vplc_set_old_firmware(old.plc, true);
    vplc_add_tag(old.plc, "A", TAG_DINT, 1);
    vplc_listen(old.plc, PROXY_ADDRESS);
    old.bulk = bulk_create("Old", PROXY_ADDRESS);
    bulk_add(old.bulk, "A", 100);
    bulk_add(old.bulk, "Later", 100);
    run_until_read(old, 3000);
    vplc_add_tag(old.plc, "Later", TAG_DINT, 1);

    vplc_download_begin(rig.plc);
    vplc_remove_tag(rig.plc, b);
    bool good = false;
    int64_t end = plc_monotonic_ms() + 36000;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        tick(old);
        good = good || (plc_monotonic_ms() > end - 29000 && bulk_leaves(rig.bulk)[0].value.good);
        net_sleep(2);
    }
    check(!good, "nothing is good during a download");
    check(bulk_status(rig.bulk).error.find("download") != std::string::npos,
          "after 36 s it still says what it waits for");
    check(is_number(old, "Later", 0), "an old PLC's new tag is found without a reconnect");
    vplc_download_end(rig.plc);
    run(rig, 3000);
    check(is_number(rig, "A", 0) && !error_of(rig, request_b).empty(), "it is read again");
    check(!bulk_status(rig.bulk).by_name, "and by number, as before");
    vplc_add_tag(rig.plc, "B", TAG_DINT, 1);
    run(rig, 500);
    check(is_number(rig, "B", 0), "so that the next edit is noticed at once");
    stop(old);
    stop(rig);
}

static std::string word_name(int i)
{
    return "Alarm_Word_" + std::to_string(i);
}

// True when every good value is the bit, or the integer, that its name says.
static bool words_are_right(const Rig& rig, int& good)
{
    bool right = true;
    good = 0;
    for (const BulkLeaf& leaf : bulk_leaves(rig.bulk))
    {
        size_t dot = leaf.name.find('.');
        uint32_t word = (uint32_t)identity(leaf.name.substr(0, dot)) * 2654435761u;
        int64_t expected = (int32_t)word;
        if (dot != std::string::npos)
        {
            expected = (word >> atoi(leaf.name.c_str() + dot + 1)) & 1;
        }
        right = right && (!leaf.value.good || leaf.value.integer == expected);
        good += leaf.value.good ? 1 : 0;
    }
    return right;
}

static void set_words(Vplc* plc, int count)
{
    for (int i = 0; i < count; i++)
    {
        uint32_t word = (uint32_t)identity(word_name(i)) * 2654435761u;
        vplc_set_integer(plc, word_name(i).c_str(), (int32_t)word);
    }
}

// Every bit of a thousand DINTs, in the worst order, and the DINTs themselves.
static void test_shared_words()
{
    constexpr int WORDS = 1000;
    for (bool old : { false, true })
    {
        Rig rig;
        start(rig);
        vplc_set_old_firmware(rig.plc, old);
        for (int i = 0; i < WORDS; i++)
        {
            vplc_add_tag(rig.plc, word_name(i).c_str(), TAG_DINT, 1);
        }
        set_words(rig.plc, WORDS);
        vplc_listen(rig.plc, ADDRESS);
        for (int bit = 0; bit < 32; bit++)
        {
            for (int i = 0; i < WORDS; i++)
            {
                bulk_add(rig.bulk, (word_name(i) + "." + std::to_string(bit)).c_str(), 500);
            }
        }
        for (int i = 0; i < WORDS; i++)
        {
            bulk_add(rig.bulk, lower_name(word_name(i)).c_str(), 500);
        }
        check(run_until_read(rig, 20000), "33,000 bits and integers are read");
        int good = 0;
        check(words_are_right(rig, good) && good == 33 * WORDS, "each with its own value");

        rig.updated = 0;
        int64_t messages = vplc_request_count(rig.plc);
        run(rig, 3000);
        int rounds = rig.updated / (33 * WORDS);
        int each = rounds > 0 ? (int)((vplc_request_count(rig.plc) - messages) / rounds) : 0;
        log_output("  33,000 values of 1,000 DINTs %s: %d messages a round, longest tick %d us",
                   old ? "by name" : "by number", each, (int)rig.longest_us);
        // A thousand reads take 4 messages by number and 7 by name. Alone, the bits would be 130.
        check(rounds >= 4 && each >= 3 && each <= 10, "a DINT is read once for all of them");
        check(rig.longest_us < SMOOTH_TICK_US, "without a long tick");

        if (!old)
        {
            bool right = true;
            for (int i = 0; i < 5; i++)
            {
                vplc_download_begin(rig.plc);
                vplc_download_end(rig.plc);
                set_words(rig.plc, WORDS);
                int64_t end = plc_monotonic_ms() + 400;
                while (plc_monotonic_ms() < end)
                {
                    tick(rig);
                    right = right && (bulk_events(rig.bulk).empty() || words_are_right(rig, good));
                }
            }
            check(right, "no bit is another DINT's through program changes");
            check(run_until_read(rig, 5000) && bulk_status(rig.bulk).lookups >= 4,
                  "and all are read after them");
        }
        stop(rig);
    }
}

// The same for elements, members and other sizes.
static void test_shared_places()
{
    Rig rig;
    start(rig);
    int unit = vplc_add_type(rig.plc, "Unit");
    vplc_add_member(rig.plc, unit, "Speed", TAG_REAL, 1);
    vplc_add_member(rig.plc, unit, "Flags", TAG_INT, 3);
    vplc_add_tag(rig.plc, "Units", unit, 2);
    vplc_add_tag(rig.plc, "Faults", TAG_DINT, 4);
    vplc_add_tag(rig.plc, "Small", VPLC_SINT, 1);
    vplc_add_tag(rig.plc, "Large", VPLC_LINT, 1);
    vplc_add_tag(rig.plc, "On", TAG_BOOL, 1);
    vplc_set_integer(rig.plc, "Units[1].Flags[2]", 0x4001);
    vplc_set_integer(rig.plc, "Faults[0]", 1);
    vplc_set_integer(rig.plc, "Faults[1]", 2);
    vplc_set_integer(rig.plc, "Faults[3]", INT32_MIN);
    vplc_set_integer(rig.plc, "Small", -128);
    vplc_set_integer(rig.plc, "Large", 1LL << 40);
    vplc_set_integer(rig.plc, "On", 1);
    vplc_listen(rig.plc, ADDRESS);
    const char* asked[] = { "Units[1].Flags[2].0",
                            "Faults[3].31",
                            "Faults[0].0",
                            "Faults[1].0",
                            "Faults[1].1",
                            "units[1].flags[2]",
                            "Small.7",
                            "Units[1].Flags[2].14",
                            "Large.40",
                            "Faults[3]",
                            "Faults[2]",
                            "Large",
                            "Small",
                            "Units[1].Flags[2].1",
                            "On" };
    for (const char* name : asked)
    {
        bulk_add(rig.bulk, name, 50);
    }
    int slow = bulk_add(rig.bulk, "Faults[3].31", 1000); // another rate: a read of its own
    check(run_until_read(rig, 5000), "they are read");
    check(is_number(rig, "Units[1].Flags[2].0", 1) && is_number(rig, "Units[1].Flags[2].1", 0) &&
              is_number(rig, "Units[1].Flags[2].14", 1) &&
              is_number(rig, "Units[1].Flags[2]", 0x4001),
          "an element of a member");
    check(is_number(rig, "Faults[3].31", 1) && is_number(rig, "Faults[3]", INT32_MIN) &&
              is_number(rig, "Faults[0].0", 1) && is_number(rig, "Faults[1].0", 0) &&
              is_number(rig, "Faults[1].1", 1) && is_number(rig, "Faults[2]", 0),
          "elements of an array");
    check(is_number(rig, "Small.7", 1) && is_number(rig, "Small", -128) &&
              is_number(rig, "Large.40", 1) && is_number(rig, "Large", 1LL << 40),
          "SINT and LINT");
    check(bulk_requests(rig.bulk)[slow].leaf_count == 1 &&
              bulk_leaves(rig.bulk)[bulk_requests(rig.bulk)[slow].first_leaf].value.integer == 1,
          "the same bit at another rate");

    const std::vector<BulkLeaf>& leaves = bulk_leaves(rig.bulk);
    check(leaves[find_leaf(rig, "Small")].bits == 8 &&
              leaves[find_leaf(rig, "Units[1].Flags[2]")].bits == 16 &&
              leaves[find_leaf(rig, "Faults[3]")].bits == 32 &&
              leaves[find_leaf(rig, "Large")].bits == 64,
          "an integer says how wide it is");
    check(leaves[find_leaf(rig, "On")].bits == 0 && leaves[find_leaf(rig, "Small.7")].bits == 0,
          "and nothing else does");

    vplc_set_integer(rig.plc, "Faults[3]", 0);
    run(rig, 300);
    check(is_number(rig, "Faults[3].31", 0) && is_number(rig, "Faults[3]", 0), "both follow");
    stop(rig);
}

static std::string lower_name(const std::string& name)
{
    std::string lower = name;
    for (char& letter : lower)
    {
        letter = (char)tolower((unsigned char)letter);
    }
    return lower;
}

static void shuffle(std::vector<std::string>& names)
{
    for (size_t i = names.size(); i > 1; i--)
    {
        std::swap(names[i - 1], names[next_random() % i]);
    }
}

// 1,000 UDTs of 20 members, with so many of each asked for, in random order. Returns the messages
// of one round.
static int count_messages(int asked, bool array, bool old, bool secret, bool& right)
{
    constexpr int UNITS = 1000;
    constexpr int MEMBERS = 20;
    Rig rig;
    start(rig);
    vplc_set_old_firmware(rig.plc, old);
    int type = vplc_add_type(rig.plc, "Conveyor");
    for (int m = 0; m < MEMBERS; m++)
    {
        int kind = m % 5 == 0 ? TAG_BOOL : m % 5 == 1 ? TAG_REAL : m % 5 == 2 ? TAG_INT : TAG_DINT;
        vplc_add_member(rig.plc, type, ("Member_" + std::to_string(m)).c_str(), kind, 1);
    }
    if (secret)
    {
        vplc_set_secret_member(rig.plc, type);
    }
    if (array)
    {
        vplc_add_tag(rig.plc, "Conveyors", type, UNITS);
    }
    std::vector<std::string> names;
    for (int i = 0; i < UNITS; i++)
    {
        std::string unit =
            array ? "Conveyors[" + std::to_string(i) + "]" : "Conveyor_" + std::to_string(i);
        if (!array)
        {
            vplc_add_tag(rig.plc, unit.c_str(), type, 1);
        }
        for (int m = 0; m < MEMBERS; m++)
        {
            std::string name = unit + ".Member_" + std::to_string(m);
            vplc_set_integer(rig.plc, name.c_str(),
                             m % 5 == 0   ? identity(name) & 1
                             : m % 5 == 2 ? identity(name) % 30000
                                          : identity(name));
            vplc_set_real(rig.plc, name.c_str(), identity(name));
        }
        for (int a = 0; a < asked; a++)
        {
            names.push_back(unit + ".Member_" + std::to_string((i + a * 3) % MEMBERS));
        }
    }
    shuffle(names);
    for (const std::string& name : names)
    {
        bulk_add(rig.bulk, name.c_str(), 1000);
    }
    vplc_listen(rig.plc, ADDRESS);
    right = run_until_read(rig, 30000);
    for (const BulkLeaf& leaf : bulk_leaves(rig.bulk))
    {
        int m = atoi(leaf.name.c_str() + leaf.name.rfind('_') + 1);
        int64_t value = m % 5 == 1 ? (int64_t)leaf.value.real : leaf.value.integer;
        int64_t expected = m % 5 == 0   ? identity(leaf.name) & 1
                           : m % 5 == 2 ? identity(leaf.name) % 30000
                                        : identity(leaf.name);
        right = right && leaf.value.good && value == expected;
    }
    right = right && bulk_leaves(rig.bulk).size() == names.size();

    // Three whole rounds, however long they take on a busy computer.
    constexpr int ROUNDS = 3;
    int64_t end = plc_monotonic_ms() + 30000;
    rig.updated = 0;
    while (rig.updated < (int)names.size() && plc_monotonic_ms() < end)
    {
        tick(rig);
    }
    rig.updated -= (int)names.size();
    int64_t messages = vplc_request_count(rig.plc);
    while (rig.updated < ROUNDS * (int)names.size() && plc_monotonic_ms() < end)
    {
        tick(rig);
    }
    int each = (int)((vplc_request_count(rig.plc) - messages) / ROUNDS);
    log_output("  %2d of 20 members, %s%s%s: %3d messages a round, longest tick %d us", asked,
               array ? "one array" : "1,000 tags", old ? ", by name" : "",
               secret ? ", refused whole" : "", each, (int)rig.longest_us);
    check(rig.longest_us < SMOOTH_TICK_US, "without a long tick");
    stop(rig);
    return each;
}

static void test_member_messages()
{
    bool right = false;
    check(count_messages(20, false, false, false, right) <= 27 && right, "20 of 20: read whole");
    check(count_messages(5, false, false, false, right) <= 28 && right, "5 of 20");
    check(count_messages(1, false, false, false, right) <= 9 && right, "1 of 20: by itself");
    check(count_messages(20, true, false, false, right) <= 27 && right, "20 of 20 in an array");
    check(count_messages(20, false, true, false, right) <= 27 && right, "20 of 20 by name");
    check(count_messages(20, false, false, true, right) >= 100 && right,
          "a UDT that is refused whole is read member by member");
}

constexpr int SHAPE_UNITS = 60;
constexpr int SHAPE_MEMBERS = 8;

// What a member holds follows from its name alone, whatever its type is just now.
static void set_shapes(Vplc* plc)
{
    for (int i = 0; i < SHAPE_UNITS; i++)
    {
        for (int m = 0; m < SHAPE_MEMBERS; m++)
        {
            for (const char* part : { "", ".Inner" })
            {
                std::string name =
                    "Lines[" + std::to_string(i) + "]" + part + ".M" + std::to_string(m);
                vplc_set_integer(plc, name.c_str(), identity(name));
                vplc_set_real(plc, name.c_str(), identity(name));
                vplc_set_text(plc, name.c_str(), std::to_string(identity(name)).c_str());
            }
        }
    }
}

// Members M0 to M7 in random order and of random types, some of them missing.
static void shape_type(Vplc* plc, int type, int inner)
{
    std::vector<std::string> names;
    for (int m = 0; m < SHAPE_MEMBERS; m++)
    {
        names.push_back("M" + std::to_string(m));
    }
    shuffle(names);
    vplc_clear_type(plc, type);
    if (inner >= 0 && next_random() % 2 == 0)
    {
        vplc_add_member(plc, type, "Inner", inner, 1);
        inner = -1;
    }
    vplc_add_member(plc, type, "Always", TAG_BOOL, 1);
    for (const std::string& name : names)
    {
        const int kinds[] = { TAG_DINT, TAG_DINT, TAG_REAL, VPLC_LINT, VPLC_STRING, TAG_BOOL };
        if (next_random() % 6 != 0)
        {
            vplc_add_member(plc, type, name.c_str(), kinds[next_random() % 6], 1);
        }
    }
    if (inner >= 0)
    {
        vplc_add_member(plc, type, "Inner", inner, 1);
    }
}

static void test_member_changes()
{
    Rig rig;
    start(rig);
    int inner = vplc_add_type(rig.plc, "Inner");
    vplc_add_member(rig.plc, inner, "M0", TAG_DINT, 1);
    int line = vplc_add_type(rig.plc, "Line");
    vplc_add_member(rig.plc, line, "Inner", inner, 1);
    vplc_add_tag(rig.plc, "Lines", line, SHAPE_UNITS);
    std::vector<std::string> names;
    for (int i = 0; i < SHAPE_UNITS; i++)
    {
        for (int m = 0; m < SHAPE_MEMBERS; m++)
        {
            std::string number = std::to_string(i);
            names.push_back("lines[" + number + "].m" + std::to_string(m)); // whatever the case
            names.push_back("Lines[" + number + "].Inner.M" + std::to_string(m));
        }
    }
    shuffle(names);
    for (const std::string& name : names)
    {
        bulk_add(rig.bulk, name.c_str(), 20);
    }
    vplc_listen(rig.plc, ADDRESS);
    run(rig, 300);

    int compared = 0;
    int wrong = 0;
    int missing = 0;
    int changes = 0;
    int64_t end = plc_monotonic_ms() + 9000;
    while (plc_monotonic_ms() < end)
    {
        vplc_download_begin(rig.plc);
        shape_type(rig.plc, inner, -1);
        shape_type(rig.plc, line, inner);
        vplc_download_end(rig.plc);
        set_shapes(rig.plc);
        changes++;
        int ticks = next_random() % 4 == 0 ? 20 : 400; // now and then no time to get through
        for (int t = 0; t < ticks; t++)
        {
            tick(rig);
            for (const BulkEvent& event : bulk_events(rig.bulk))
            {
                if (event.kind != BulkEventKind::UPDATED)
                {
                    continue;
                }
                const BulkRequest& request = bulk_requests(rig.bulk)[event.request];
                for (int i = 0; i < request.leaf_count; i++)
                {
                    const BulkLeaf& leaf = bulk_leaves(rig.bulk)[request.first_leaf + i];
                    if (!leaf.value.good)
                    {
                        continue;
                    }
                    int64_t number = identity(leaf.name);
                    const BulkValue& value = leaf.value;
                    bool same = value.type == BulkType::REAL ? value.real == (double)number
                                : value.type == BulkType::STRING
                                    ? value.text == std::to_string(number)
                                : value.type == BulkType::BOOL ? value.integer == 1
                                                               : value.integer == number;
                    compared++;
                    wrong += same ? 0 : 1;
                }
            }
            net_sleep(t % 8 == 0 ? 1 : 0);
        }
        for (const BulkRequest& request : bulk_requests(rig.bulk))
        {
            missing += request.leaf_count == 0 && !request.error.empty() ? 1 : 0;
        }
    }
    log_output("  %d changes of the UDTs, %d values compared, %d wrong, %d times one was missing",
               changes, compared, wrong, missing);
    check(changes > 15 && compared > 20000 && missing > 100, "there was something to see");
    check(wrong == 0, "every value is its own member's");
    stop(rig);
}

// Only as much as is worth it, and everything that can be asked for inside a UDT.
static void test_member_kinds()
{
    Rig rig;
    start(rig);
    int motor = vplc_add_type(rig.plc, "Motor");
    vplc_add_member(rig.plc, motor, "Speed", TAG_REAL, 1);
    vplc_add_member(rig.plc, motor, "Running", TAG_BOOL, 1);
    vplc_add_member(rig.plc, motor, "Faulted", TAG_BOOL, 1);
    vplc_add_member(rig.plc, motor, "Faults", TAG_DINT, 2);
    vplc_add_member(rig.plc, motor, "Bits", VPLC_DWORD, 2);
    vplc_add_member(rig.plc, motor, "Name", VPLC_STRING, 1);
    int line = vplc_add_type(rig.plc, "Line");
    vplc_add_member(rig.plc, line, "Filler", TAG_DINT, 600);
    vplc_add_member(rig.plc, line, "Motor", motor, 2);
    int plant = vplc_add_type(rig.plc, "Plant");
    vplc_add_member(rig.plc, plant, "Line", line, 3); // larger than a message
    vplc_add_tag(rig.plc, "Plant", plant, 1);
    vplc_add_tag(rig.plc, "Program:Main.Spare", motor, 1);
    vplc_set_real(rig.plc, "Plant.Line[2].Motor[1].Speed", 12.5);
    vplc_set_integer(rig.plc, "Plant.Line[2].Motor[1].Faulted", 1);
    vplc_set_integer(rig.plc, "Plant.Line[2].Motor[1].Faults[1]", INT32_MIN);
    vplc_set_integer(rig.plc, "Plant.Line[2].Motor[1].Bits[40]", 1);
    vplc_set_text(rig.plc, "Plant.Line[2].Motor[1].Name", "East");
    vplc_set_text(rig.plc, "Program:Main.Spare.Name", "Spare");
    vplc_set_integer(rig.plc, "Plant.Line[0].Filler[599]", 3);
    vplc_listen(rig.plc, ADDRESS);
    const char* asked[] = {
        "Plant.Line[2].Motor[1].Name",      "Plant.Line[2].Motor[1].Faults[1].31",
        "Plant.Line[2].Motor[1].Bits[40]",  "plant.line[2].motor[1].speed",
        "Plant.Line[2].Motor[1].Running",   "Plant.Line[2].Motor[1].Faulted",
        "Plant.Line[2].Motor[1].Faults[1]", "Plant.Line[2].Motor[1].Faults[0].31",
        "Program:Main.Spare.Name",          "Program:Main.Spare.Running",
        "Plant.Line[0].Filler[599]",        "Plant.Line[2].Motor[1].Bits[8]",
        "Plant.Line[2].Motor[1].Bits[41]"
    };
    for (const char* name : asked)
    {
        bulk_add(rig.bulk, name, 50);
    }
    int gone = bulk_add(rig.bulk, "Plant.Line[2].Motor[1].Torque", 50);
    check(run_until_read(rig, 5000), "they are read");
    check(!error_of(rig, gone).empty() && bulk_requests(rig.bulk)[gone].leaf_count == 0 &&
              error_of(rig, 0).empty(),
          "a member that is not there is an error of its own request");
    check(is_text(rig, "Plant.Line[2].Motor[1].Name", "East") &&
              is_text(rig, "Program:Main.Spare.Name", "Spare"),
          "strings");
    check(is_real(rig, "Plant.Line[2].Motor[1].Speed", 12.5) &&
              is_number(rig, "Plant.Line[2].Motor[1].Running", 0) &&
              is_number(rig, "Plant.Line[2].Motor[1].Faulted", 1),
          "numbers and BOOLs");
    check(is_number(rig, "Plant.Line[2].Motor[1].Faults[1].31", 1) &&
              is_number(rig, "Plant.Line[2].Motor[1].Faults[1]", INT32_MIN) &&
              is_number(rig, "Plant.Line[2].Motor[1].Faults[0].31", 0) &&
              is_number(rig, "Plant.Line[2].Motor[1].Bits[40]", 1) &&
              is_number(rig, "Plant.Line[2].Motor[1].Bits[41]", 0) &&
              is_number(rig, "Plant.Line[2].Motor[1].Bits[8]", 0),
          "elements, and bits of them");
    check(is_number(rig, "Plant.Line[0].Filler[599]", 3), "and one far from the others");
    vplc_set_integer(rig.plc, "Plant.Line[2].Motor[1].Running", 1);
    vplc_set_integer(rig.plc, "Plant.Line[2].Motor[1].Faulted", 0);
    run(rig, 300);
    check(is_number(rig, "Plant.Line[2].Motor[1].Running", 1) &&
              is_number(rig, "Plant.Line[2].Motor[1].Faulted", 0),
          "they follow");
    stop(rig);
}

static void serve(const char* address)
{
    Vplc* plc = vplc_create();
    int motor = vplc_add_type(plc, "Motor");
    vplc_add_member(plc, motor, "Speed", TAG_REAL, 1);
    for (int i = 0; i < 4000; i++)
    {
        vplc_add_tag(plc, ("Filler_" + std::to_string(i)).c_str(), TAG_DINT, 1);
    }
    vplc_add_tag(plc, "Counts", TAG_INT, 12);
    vplc_add_tag(plc, "Flags", VPLC_DWORD, 2);
    vplc_add_tag(plc, "Label", VPLC_STRING, 1);
    vplc_add_tag(plc, "Motors", motor, 3);
    vplc_add_tag(plc, "__Hidden", TAG_DINT, 1);
    vplc_add_tag(plc, "Program:MainProgram.LocalCount", TAG_DINT, 1);
    vplc_listen(plc, address);
    int64_t end = plc_monotonic_ms() + 8000;
    while (plc_monotonic_ms() < end)
    {
        vplc_tick(plc);
        net_sleep(1);
    }
    vplc_destroy(plc);
}

static const BulkListed* find_listed(const std::vector<BulkListed>& listed, const char* name)
{
    for (const BulkListed& tag : listed)
    {
        if (tag.name == name)
        {
            return &tag;
        }
    }
    return nullptr;
}

// The same tag, there and gone, refused and given, and of a kind that can't be read.
static void test_problems()
{
    Rig rig;
    start(rig);
    vplc_set_old_firmware(rig.plc, true); // by name, so that the PLC itself is asked
    int tag = vplc_add_tag(rig.plc, "A", TAG_DINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    bulk_add(rig.bulk, "A", 50);
    run_until_read(rig, 3000);
    const BulkRequest* request = &bulk_requests(rig.bulk)[0];
    check(request->problem == BulkProblem::NONE && request->error.empty(), "no problem");

    vplc_set_secret_tag(rig.plc, tag, true);
    run(rig, 300);
    request = &bulk_requests(rig.bulk)[0];
    check(request->problem == BulkProblem::REFUSED && !request->error.empty(), "refused");
    vplc_set_secret_tag(rig.plc, tag, false);
    run(rig, 300);
    request = &bulk_requests(rig.bulk)[0];
    check(request->problem == BulkProblem::NONE && request->error.empty(), "and given again");

    vplc_remove_tag(rig.plc, tag);
    bool found = true;
    int64_t end = plc_monotonic_ms() + 1000;
    while (plc_monotonic_ms() < end)
    {
        tick(rig);
        for (const BulkRequest& now : bulk_requests(rig.bulk))
        {
            found = found && now.problem != BulkProblem::NOT_FOUND;
            check((now.problem == BulkProblem::NONE) == now.error.empty(), "code and text agree");
        }
        net_sleep(20);
    }
    check(!found, "not found, once it is deleted");
    stop(rig);
}

static void test_types()
{
    Rig rig;
    start(rig);
    int motor = vplc_add_type(rig.plc, "Motor");
    vplc_add_member(rig.plc, motor, "Speed", TAG_REAL, 1);
    vplc_add_member(rig.plc, motor, "On", TAG_BOOL, 1);
    vplc_add_member(rig.plc, motor, "Counts", TAG_INT, 5);
    vplc_add_member(rig.plc, motor, "Name", VPLC_STRING, 1);
    vplc_add_tag(rig.plc, "M", motor, 1);
    vplc_add_tag(rig.plc, "Ms", motor, 3);
    vplc_add_tag(rig.plc, "List", TAG_DINT, 200);
    vplc_add_tag(rig.plc, "Flags", VPLC_DWORD, 2);
    vplc_add_tag(rig.plc, "Large", VPLC_LINT, 1);
    vplc_listen(rig.plc, ADDRESS);
    const char* expected[][2] = {
        { "List", "DINT[200]" },  { "list[3]", "DINT" },   { "List[3].7", "BOOL" },
        { "Flags", "BOOL[64]" },  { "Flags[40]", "BOOL" }, { "Large", "LINT" },
        { "M", "Motor" },         { "Ms", "Motor[3]" },    { "Ms[2]", "Motor" },
        { "M.Speed", "REAL" },    { "M.On", "BOOL" },      { "M.Counts", "INT[5]" },
        { "M.Counts[1]", "INT" }, { "M.Name", "STRING" },  { "M.Nope", "" },
        { "Nope", "" },
    };
    constexpr int COUNT = (int)(sizeof(expected) / sizeof(expected[0]));
    for (int i = 0; i < COUNT; i++)
    {
        bulk_add(rig.bulk, expected[i][0], 50);
    }
    check(bulk_requests(rig.bulk)[0].type.empty(), "nothing before it is looked up");
    bool seen = false;
    int64_t end = plc_monotonic_ms() + 5000;
    while (!seen && plc_monotonic_ms() < end)
    {
        tick(rig);
        for (const BulkEvent& event : bulk_events(rig.bulk))
        {
            seen = seen || event.kind == BulkEventKind::LAYOUT;
        }
    }
    check(seen, "looked up");
    for (int i = 0; i < COUNT; i++)
    {
        const std::string& type = bulk_requests(rig.bulk)[i].type;
        if (type != expected[i][1])
        {
            log_error("'%s' is '%s'", expected[i][0], type.c_str());
        }
        check(type == expected[i][1], "the type is there with the layout");
    }

    // Another type after a download.
    vplc_download_begin(rig.plc);
    vplc_clear_type(rig.plc, motor);
    vplc_add_member(rig.plc, motor, "Speed", TAG_DINT, 1);
    vplc_download_end(rig.plc);
    run(rig, 500);
    check(bulk_requests(rig.bulk)[9].type == "DINT" && bulk_requests(rig.bulk)[13].type.empty(),
          "it follows the PLC");
    stop(rig);
}

static void test_list(const char* exe)
{
    std::vector<BulkListed> listed;
    std::string error;
    check(!bulk_list("127.0.7.99", listed, error) && !error.empty(), "no PLC there, and why");

    char command[1024];
    snprintf(command, sizeof(command), "\"%s\" serve %s", exe, ADDRESS);
    STARTUPINFOA startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    check(CreateProcessA(nullptr, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                         &process) != 0,
          "start the PLC");
    net_sleep(1000);
    int64_t start_ms = plc_monotonic_ms();
    bool ok = bulk_list(ADDRESS, listed, error);
    log_output("  %d tags listed in %d ms %s", (int)listed.size(),
               (int)(plc_monotonic_ms() - start_ms), error.c_str());
    check(ok && listed.size() == 4005, "every tag but the hidden one");
    const BulkListed* counts = find_listed(listed, "Counts");
    const BulkListed* flags = find_listed(listed, "Flags");
    const BulkListed* label = find_listed(listed, "Label");
    const BulkListed* motors = find_listed(listed, "Motors");
    const BulkListed* local = find_listed(listed, "Program:MainProgram.LocalCount");
    check(counts && counts->type == "INT" && counts->dimensions[0] == 12 && !counts->is_udt,
          "an array");
    check(flags && flags->type == "BOOL" && flags->dimensions[0] == 64, "an array of BOOL");
    check(label && label->type == "STRING" && !label->is_udt, "a STRING is no UDT");
    check(motors && motors->type == "Motor" && motors->is_udt && motors->dimensions[0] == 3,
          "a UDT, by name");
    check(local && local->type == "DINT" && local->dimensions[0] == 0, "a program's tag");
    WaitForSingleObject(process.hProcess, INFINITE);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
}

// Lists until it is over or ms have passed, with the PLC in the same loop: one tick that waited
// would wait for ever. False if it is not over.
static bool list_all(Vplc* plc, BulkLister* lister, int ms, int64_t& longest_us)
{
    int64_t end = plc_monotonic_ms() + ms;
    while (plc_monotonic_ms() < end)
    {
        int64_t before = clock_us();
        bool going = bulk_lister_tick(lister);
        longest_us = std::max(longest_us, clock_us() - before);
        if (!going)
        {
            return true;
        }
        vplc_tick(plc);
    }
    return false;
}

static const BulkListed* find_member(BulkLister* lister, const BulkListed* of, const char* name)
{
    return of != nullptr && of->structure >= 0
               ? find_listed(bulk_lister_structures(lister)[of->structure].members, name)
               : nullptr;
}

static void test_lister()
{
    Vplc* plc = vplc_create();
    int motor = vplc_add_type(plc, "Motor");
    vplc_add_member(plc, motor, "Running", TAG_BOOL, 1);
    vplc_add_member(plc, motor, "Speed", TAG_REAL, 1);
    vplc_add_member(plc, motor, "Name", VPLC_STRING, 1);
    int pump = vplc_add_type(plc, "Pump");
    vplc_add_member(plc, pump, "Motors", motor, 3);
    vplc_add_member(plc, pump, "Total", VPLC_LINT, 1);
    vplc_add_member(plc, pump, "Alarms", VPLC_DWORD, 2);
    vplc_add_tag(plc, "Pump1", pump, 1);
    vplc_add_tag(plc, "Table", TAG_INT, 12);
    vplc_add_tag(plc, "Flags", VPLC_DWORD, 2);
    vplc_add_tag(plc, "Label", VPLC_STRING, 1);
    vplc_add_tag(plc, "__Hidden", TAG_DINT, 1);
    vplc_add_tag(plc, "Program:Main.Count", TAG_DINT, 1);
    vplc_add_tag(plc, "Program:Safety.Stop", TAG_BOOL, 1);
    vplc_listen(plc, ADDRESS);

    int64_t longest_us = 0;
    BulkLister* lister = bulk_lister_create(ADDRESS);
    check(list_all(plc, lister, 5000, longest_us) && bulk_lister_error(lister).empty(),
          "it lists without waiting");
    const std::vector<BulkListed>& tags = bulk_lister_tags(lister);
    const BulkListed* pump1 = find_listed(tags, "Pump1");
    const BulkListed* table = find_listed(tags, "Table");
    const BulkListed* flags = find_listed(tags, "Flags");
    const BulkListed* label = find_listed(tags, "Label");
    const BulkListed* count = find_listed(tags, "Program:Main.Count");
    const BulkListed* stop = find_listed(tags, "Program:Safety.Stop");
    check(tags.size() == 6, "every tag but the hidden one, and of every program");
    check(table && table->tag_type == TAG_INT && table->dimensions[0] == 12, "an array");
    check(flags && flags->type == "BOOL" && flags->tag_type == -1 && flags->dimensions[0] == 64,
          "BOOLs packed in words go into no tag type");
    check(label && label->type == "STRING" && !label->is_udt && label->tag_type == -1, "a string");
    check(count && count->tag_type == TAG_DINT && stop && stop->tag_type == TAG_BOOL,
          "tags of programs");
    check(pump1 && pump1->is_udt && pump1->type == "Pump", "a UDT");

    const BulkListed* motors = find_member(lister, pump1, "Motors");
    const BulkListed* total = find_member(lister, pump1, "Total");
    const BulkListed* alarms = find_member(lister, pump1, "Alarms");
    const BulkListed* speed = find_member(lister, motors, "Speed");
    const BulkListed* running = find_member(lister, motors, "Running");
    const BulkListed* name = find_member(lister, motors, "Name");
    check(motors && motors->type == "Motor" && motors->is_udt && motors->dimensions[0] == 3,
          "an array of UDTs in a UDT");
    check(total && total->type == "LINT" && total->tag_type == -1, "a LINT goes into no tag type");
    check(alarms && alarms->type == "BOOL" && alarms->dimensions[0] == 64, "BOOLs in a UDT");
    check(speed && speed->tag_type == TAG_REAL && running && running->tag_type == TAG_BOOL,
          "members of the one inside");
    check(name && name->type == "STRING" &&
              bulk_lister_structures(lister)[name->structure].is_text,
          "and its string");
    check(bulk_lister_structures(lister)[motors->structure].members.size() == 3,
          "the hidden ones are left out");
    bulk_lister_destroy(lister);

    // Cancelled at any moment, and the PLC keeps nothing of it.
    int stopped = 0;
    for (int ticks = 0; ticks < 80; ticks++)
    {
        lister = bulk_lister_create(ADDRESS);
        for (int i = 0; i < ticks && bulk_lister_tick(lister); i++)
        {
            vplc_tick(plc);
        }
        bulk_lister_cancel(lister);
        list_all(plc, lister, 1000, longest_us);
        stopped += bulk_lister_error(lister) == "stopped" ? 1 : 0;
        bulk_lister_destroy(lister);
    }
    int64_t end = plc_monotonic_ms() + 1000;
    while ((vplc_client_count(plc) > 0 || vplc_connection_count(plc) > 0) &&
           plc_monotonic_ms() < end)
    {
        vplc_tick(plc);
    }
    log_output("  stopped halfway %d times of 80", stopped);
    check(stopped > 8, "it can be stopped halfway");
    check(vplc_client_count(plc) == 0 && vplc_connection_count(plc) == 0,
          "and leaves no connection behind");
    vplc_destroy(plc);
}

static void test_lister_failing()
{
    Vplc* plc = vplc_create();
    for (int i = 0; i < 2000; i++)
    {
        vplc_add_tag(plc, ("Filler_" + std::to_string(i)).c_str(), TAG_DINT, 1);
    }
    vplc_listen(plc, ADDRESS);
    int64_t longest_us = 0;
    BulkLister* lister = bulk_lister_create("127.0.7.99");
    check(list_all(plc, lister, 8000, longest_us) && !bulk_lister_error(lister).empty(),
          "no PLC there, and why");
    bulk_lister_destroy(lister);
    lister = bulk_lister_create("not an address");
    check(list_all(plc, lister, 1000, longest_us) && !bulk_lister_error(lister).empty(),
          "an address that is none");
    bulk_lister_destroy(lister);

    vplc_set_silent(plc, true);
    lister = bulk_lister_create(ADDRESS);
    check(list_all(plc, lister, 8000, longest_us) && !bulk_lister_error(lister).empty(),
          "a PLC that never answers");
    bulk_lister_destroy(lister);
    vplc_set_silent(plc, false);

    vplc_set_quiet_after(plc, 5);
    lister = bulk_lister_create(ADDRESS);
    check(list_all(plc, lister, 8000, longest_us) && !bulk_lister_error(lister).empty(),
          "one that stops answering halfway");
    bulk_lister_destroy(lister);
    vplc_set_quiet_after(plc, 0);

    vplc_download_begin(plc);
    lister = bulk_lister_create(ADDRESS);
    check(list_all(plc, lister, 3000, longest_us) && !bulk_lister_error(lister).empty(),
          "during a download");
    log_output("  during a download: %s", bulk_lister_error(lister).c_str());
    bulk_lister_destroy(lister);
    vplc_download_end(plc);

    lister = bulk_lister_create(ADDRESS);
    check(list_all(plc, lister, 3000, longest_us) && bulk_lister_error(lister).empty() &&
              bulk_lister_tags(lister).size() == 2000,
          "and after all that");
    bulk_lister_destroy(lister);
    vplc_destroy(plc);
}

static void test_lister_many()
{
    constexpr int TAGS = 50000;
    Vplc* plc = vplc_create();
    for (int i = 0; i < TAGS; i++)
    {
        char name[160];
        snprintf(name, sizeof(name), "Line%02d_Conveyor%04d_Drive_Motor_Speed", i % 50, i);
        vplc_add_tag(plc, name, TAG_DINT, 1);
    }
    vplc_listen(plc, ADDRESS);
    int64_t longest_us = 0;
    int64_t begin = clock_us();
    BulkLister* lister = bulk_lister_create(ADDRESS);
    bool over = list_all(plc, lister, 60000, longest_us);
    check(over && bulk_lister_tags(lister).size() == TAGS, "fifty thousand tags");
    log_output("  %d tags listed in %d ms, %d requests, longest tick %d us", TAGS,
               (int)((clock_us() - begin) / 1000), (int)vplc_request_count(plc), (int)longest_us);
    bulk_lister_destroy(lister);
    vplc_destroy(plc);
}

// Readers behind a go-between that damages what the PLC answers. Values may be anything; nothing
// may crash, hang or reach outside its buffers.
static void test_hostile(int rounds, uint32_t seed)
{
    constexpr int READERS = 12;
    random_state = seed * 2654435761u | 1u;
    Vplc* plc = vplc_create();
    int inner = vplc_add_type(plc, "Inner");
    vplc_add_member(plc, inner, "On", TAG_BOOL, 1);
    vplc_add_member(plc, inner, "Text", VPLC_STRING, 1);
    vplc_add_member(plc, inner, "List", TAG_INT, 7);
    int outer = vplc_add_type(plc, "Outer");
    vplc_add_member(plc, outer, "In", inner, 4);
    vplc_add_member(plc, outer, "Value", VPLC_LREAL, 1);
    int wide = vplc_add_type(plc, "Wide");
    vplc_add_member(plc, wide, "Outers", outer, 12);
    vplc_set_connection_limit(plc, 1000000); // the readers leave without closing theirs
    vplc_add_tag(plc, "O", outer, 3);
    vplc_add_tag(plc, "W", wide, 1);
    vplc_add_tag(plc, "L", TAG_DINT, 50);
    vplc_add_tag(plc, "Program:Main.X", TAG_REAL, 1);
    vplc_listen(plc, ADDRESS);
    int listener = net_listen(PROXY_ADDRESS, PORT);
    check(listener >= 0, "the go-between listens");

    struct Pair
    {
        int client;
        int server;
        int frames;
    };
    std::vector<Pair> pairs;
    Bulk* bulks[READERS] = {};
    BulkLister* listers[3] = {};
    int lists = 0;
    int damaged = 0;
    int reborn = 0;
    int64_t longest = 0;
    uint64_t most_work = 0;
    double per_us = cycles_per_us();
    int64_t started = plc_monotonic_ms();
    while (damaged < rounds && plc_monotonic_ms() - started < 120000)
    {
        for (Bulk*& bulk : bulks)
        {
            if (bulk != nullptr && bulk_status(bulk).state == BulkState::DOWN)
            {
                bulk_destroy(bulk);
                bulk = nullptr;
                reborn++;
            }
            if (bulk == nullptr)
            {
                bulk = bulk_create("F", PROXY_ADDRESS);
                bulk_add(bulk, "O", 10);
                bulk_add(bulk, "W", 10);
                bulk_add(bulk, "L", 10);
                bulk_add(bulk, "O[1].In[2].List[3]", 10);
                bulk_add(bulk, "Program:Main.X", 10);
            }
            int64_t before = clock_us();
            uint64_t work_before = thread_cycles();
            bulk_tick(bulk);
            most_work = std::max(most_work, thread_cycles() - work_before);
            longest = std::max(longest, clock_us() - before);
        }
        for (BulkLister*& lister : listers)
        {
            lister = lister != nullptr ? lister : bulk_lister_create(PROXY_ADDRESS);
            uint64_t work_before = thread_cycles();
            if (!bulk_lister_tick(lister))
            {
                bulk_lister_destroy(lister);
                lister = nullptr;
                lists++;
            }
            most_work = std::max(most_work, thread_cycles() - work_before);
        }
        vplc_tick(plc);

        int client = net_accept(listener);
        if (client >= 0)
        {
            pairs.push_back({ client, net_connect_begin(ADDRESS, PORT), 0 });
        }
        for (size_t i = 0; i < pairs.size(); i++)
        {
            Pair& pair = pairs[i];
            unsigned char buffer[8192];
            bool dead = false;
            if (net_connect_poll(pair.server) == 1)
            {
                int got = net_recv(pair.client, buffer, (int)sizeof(buffer));
                dead = got < 0 || (got > 0 && net_send(pair.server, buffer, got) < 0);
                got = dead ? 0 : net_recv(pair.server, buffer, (int)sizeof(buffer));
                if (got > 0)
                {
                    pair.frames++;
                    // The handshake mostly passes, so that the damage gets further in.
                    if (next_random() % (pair.frames <= 3 ? 40 : 4) == 0)
                    {
                        damaged++;
                        int hits = 1 + (int)(next_random() % 4);
                        for (int h = 0; h < hits; h++)
                        {
                            int from = next_random() % 20 == 0 ? 0 : std::min(44, got - 1);
                            int at = from + (int)(next_random() % (uint32_t)(got - from));
                            switch (next_random() % 4)
                            {
                                case 0:
                                    buffer[at] = (unsigned char)next_random();
                                    break;
                                case 1:
                                    buffer[at] = 0xFF;
                                    break;
                                case 2:
                                    buffer[at] ^= (unsigned char)(1u << (next_random() % 8));
                                    break;
                                case 3:
                                    buffer[at] = 0;
                                    break;
                            }
                        }
                    }
                    dead = net_send(pair.client, buffer, got) < 0;
                }
                dead = dead || got < 0;
            }
            if (dead)
            {
                net_close(pair.client);
                net_close(pair.server);
                pairs.erase(pairs.begin() + (ptrdiff_t)i);
                i--;
            }
        }
    }
    int work_us = (int)((double)most_work / per_us);
    log_output(
        "  %d damaged replies, %d readers, %d lists, longest tick %d us (own work %d us), %d ms",
        damaged, reborn + READERS, lists, (int)longest, work_us,
        (int)(plc_monotonic_ms() - started));
    check(damaged >= rounds, "every damaged reply was taken");
    check(work_us < DAMAGED_TICK_US, "none of them held up the loop");
    for (Pair& pair : pairs)
    {
        net_close(pair.client);
        net_close(pair.server);
    }
    for (Bulk* bulk : bulks)
    {
        bulk_destroy(bulk);
    }
    for (BulkLister* lister : listers)
    {
        bulk_lister_destroy(lister);
    }
    net_close(listener);
    vplc_destroy(plc);
}

static size_t memory_bytes()
{
    PROCESS_MEMORY_COUNTERS_EX counters = {};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&counters,
                         sizeof(counters));
    return counters.PrivateUsage;
}

static void measure(int tags)
{
    Rig rig;
    start(rig);
    std::vector<std::string> names;
    for (int i = 0; i < tags; i++)
    {
        char name[64];
        snprintf(name, sizeof(name), "Conveyor_Speed_Id_%05d", i);
        names.push_back(name);
        vplc_add_tag(rig.plc, name, TAG_DINT, 1);
    }
    vplc_listen(rig.plc, ADDRESS);
    size_t before = memory_bytes();
    for (const std::string& name : names)
    {
        bulk_add(rig.bulk, name.c_str(), 1000);
    }

    int64_t begin = clock_us();
    while (bulk_status(rig.bulk).state != BulkState::READING)
    {
        tick(rig);
    }
    int64_t lookup_us = clock_us() - begin;
    int64_t lookup_cpu_us = rig.bulk_us;
    int64_t lookup_longest_us = rig.longest_us;
    rig.updated = 0;
    begin = clock_us();
    while (rig.updated < tags)
    {
        tick(rig);
    }
    int64_t round_us = clock_us() - begin;
    size_t memory = memory_bytes() - before;

    rig.updated = 0;
    rig.bulk_us = 0;
    rig.longest_us = 0;
    int64_t requests = vplc_request_count(rig.plc);
    run(rig, 5000);
    int rounds = rig.updated / tags;
    requests = vplc_request_count(rig.plc) - requests;
    log_output(
        "%6d tags: lookup %4d ms (own time %3d ms, longest tick %5d us); a round %3d ms, "
        "%3d messages; own CPU %4d us a round; longest tick %4d us; memory %d KB; busy %d%%",
        tags, (int)(lookup_us / 1000), (int)(lookup_cpu_us / 1000), (int)lookup_longest_us,
        (int)(round_us / 1000), rounds > 0 ? (int)(requests / rounds) : 0,
        rounds > 0 ? (int)(rig.bulk_us / rounds) : 0, (int)rig.longest_us, (int)(memory / 1024),
        bulk_status(rig.bulk).busy_percent);
    stop(rig);
}
