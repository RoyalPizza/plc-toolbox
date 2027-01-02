// plccheck-tests.exe: the real plccheck.exe against virtual PLCs, healthy and faulty, and the
// guard by itself. Run from test\plccheck. Exit code 1 if anything failed.
//
//     plccheck-tests write | read       a program that does what the guard must stop; the tests
//                                       start it themselves

#include "live.hpp"
#include "log.hpp"
#include "net.hpp"
#include "packet.hpp"
#include "plc.hpp"
#include "pretend_plc.hpp"
#include "report.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

constexpr const char* ADDRESSES[] = { "127.0.0.45", "127.0.0.46", "127.0.0.47", "127.0.0.48",
                                      "127.0.0.49" };
constexpr size_t SIDE_BY_SIDE = 5;
constexpr int LONGEST_MS = 120000;
constexpr const char* FAST = " --seconds 2 --every 100";

// One run of the program against a PLC of its own.
struct Case
{
    std::string name;
    std::string arguments; // after the address; "test" alone runs this program instead
    std::function<void(Case&)> prepare;
    std::function<void(Case&)> tick; // what the PLC and the person do meanwhile
    std::function<void(Case&)> judge;

    PretendPlc plc;
    std::string address;
    std::string folder;
    PROCESS_INFORMATION process = {};
    HANDLE output = nullptr;
    std::string said;
    std::string report;
    int exit_code = -1;
    int step = 0;
    int64_t at_ms = 0;
    bool changed = false;
};

static int checks = 0;
static int failures = 0;

static void check(bool ok, const char* name, const char* what);
static int offend(const char* what, const char* address);
static void test_guard();
static std::vector<Case> make_cases();
static void run_cases(std::vector<Case>& cases);
static bool start(Case& one);
static void read_output(Case& one);
static std::string read_files(const Case& one, const char* ending);
static bool has_row(const Case& one, const char* result, const char* name);
static int count_rows(const Case& one, const char* result);
static bool has(const std::string& text, const char* part);

int main(int argc, char** argv)
{
    if (argc == 3)
    {
        return offend(argv[1], argv[2]);
    }
    test_guard();
    std::vector<Case> cases = make_cases();
    run_cases(cases);
    log_output("%d checks, %d failed", checks, failures);
    return failures == 0 ? 0 : 1;
}

static void check(bool ok, const char* name, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s: %s", name, what);
    }
}

// What plccheck never does: a write without leave, or a value where only lists were allowed.
static int offend(const char* what, const char* address)
{
    packet_start("obj\\offend-bytes.txt");
    packet_allow(strcmp(what, "write") == 0 ? PacketLevel::VALUES : PacketLevel::LISTS);
    std::unique_ptr<Live> live = std::make_unique<Live>();
    live_init(live.get(), "PLC", PROTO_ABCIP, address, 100);
    live_add_tag(live.get(), "LT_W_Dint", TAG_DINT);
    int64_t end_ms = plc_monotonic_ms() + 5000;
    while (plc_monotonic_ms() < end_ms)
    {
        live_tick(live.get());
        if (live->polls == 1 && live_writes_pending(live.get()) == 0 && live->request == LIVE_IDLE)
        {
            Value value = {};
            value.type = TAG_DINT;
            value.i = 666;
            live_write(live.get(), 0, value);
        }
        net_sleep(1);
    }
    return 0;
}

// ---------------------------------------------------------------------------
//  The guard by itself.
// ---------------------------------------------------------------------------

static void test_guard()
{
    constexpr const char* NAME = "guard";
    auto connected = [](std::vector<unsigned char> cip)
    {
        cip.insert(cip.begin(), 22, 0);
        return packet_refuse(0x70, cip.data(), (int)cip.size()) == nullptr;
    };
    auto unconnected = [](std::vector<unsigned char> cip)
    {
        cip.insert(cip.begin(), 16, 0);
        return packet_refuse(0x6F, cip.data(), (int)cip.size()) == nullptr;
    };
    std::vector<unsigned char> identity = { 0x01, 0x02, 0x20, 0x01, 0x24, 0x01 };
    std::vector<unsigned char> list = { 0x55, 0x02, 0x20, 0x6B, 0x24, 0x00 };
    std::vector<unsigned char> definition = { 0x4C, 0x02, 0x20, 0x6C, 0x24, 0x01 };
    std::vector<unsigned char> read = { 0x4C, 0x02, 0x91, 0x02, 'A', 'B', 1, 0 };
    // "LT_W_A", and "LT_W_B" in its place.
    std::vector<unsigned char> write = { 0x4D, 0x04, 0x91, 0x06, 'L', 'T', '_', 'W', '_',
                                         'A',  0xC4, 0,    1,    0,   1,   0,   0,   0 };
    std::vector<unsigned char> other = write;
    other[9] = 'B';
    std::vector<unsigned char> both = { 0x0A, 0x02, 0x20, 0x02, 0x24, 0x01, 2, 0, 6, 0, 14, 0 };
    both.insert(both.end(), read.begin(), read.end());
    std::vector<unsigned char> mixed = both;
    both.insert(both.end(), read.begin(), read.end());
    mixed.insert(mixed.end(), write.begin(), write.end());

    check(connected(identity) && !connected(list) && !connected(definition) && !connected(read),
          NAME, "at first only the identity");
    packet_allow(PacketLevel::LISTS);
    check(connected(list) && connected(definition) && !connected(read) && !connected(both), NAME,
          "then lists, and no value");
    packet_allow(PacketLevel::VALUES);
    check(connected(read) && connected(both), NAME, "then values");
    check(!connected(write) && !connected(mixed), NAME, "and no write, alone or among reads");
    for (int service : { 0x4B, 0x4E, 0x4F, 0x50, 0x53, 0x02, 0x04, 0x05, 0x10 })
    {
        std::vector<unsigned char> bad = read;
        bad[0] = (unsigned char)service;
        check(!connected(bad), NAME, "a service that is not a read");
    }
    check(!packet_allow_write("LT_Dint") && !packet_allow_write("Speed") &&
              !packet_allow_write("LT_W_") && !packet_allow_write("LT_W_A.B") &&
              !packet_allow_write("LT_W_A[1]") && !connected(write),
          NAME, "names that are never written");
    check(packet_allow_write("LT_W_A") && connected(write) && !connected(other) &&
              !connected(mixed),
          NAME, "one tag, and only by itself");
    packet_forbid_writes();
    check(!connected(write), NAME, "and only for so long");

    check(unconnected({ 0x54, 0x02, 0x20, 0x06, 0x24, 0x01 }) &&
              unconnected({ 0x4E, 0x02, 0x20, 0x06, 0x24, 0x01 }),
          NAME, "opening and closing a connection");
    check(!unconnected({ 0x52, 0x02, 0x20, 0x06, 0x24, 0x01 }) &&
              !unconnected({ 0x4D, 0x02, 0x91, 0x02, 'A', 'B' }) &&
              !unconnected({ 0x4E, 0x02, 0x91, 0x02, 'A', 'B' }),
          NAME, "anything else without a connection");
    check(packet_refuse(0x63, nullptr, 0) != nullptr, NAME, "a command that is not known");
    packet_allow(PacketLevel::IDENTITY);
}

// ---------------------------------------------------------------------------
//  Runs of the program.
// ---------------------------------------------------------------------------

static std::vector<Case> make_cases()
{
    std::vector<Case> cases;
    auto add = [&](const char* name, std::string arguments) -> Case&
    {
        cases.push_back(Case());
        cases.back().name = name;
        cases.back().arguments = arguments;
        return cases.back();
    };
    auto expect = [](const Case& one, bool ok, const char* what)
    { check(ok, one.name.c_str(), what); };
    auto untouched = [](const Case& one)
    {
        const Vplc* vplc = one.plc.vplc;
        return vplc_get_integer(vplc, "LT_W_Bool") == 0 &&
               vplc_get_integer(vplc, "LT_W_Int") == 7 &&
               vplc_get_integer(vplc, "LT_W_Dint") == 70000 &&
               vplc_get_real(vplc, "LT_W_Real") == 7.5;
    };

    add("healthy", std::string(" --seconds 5 --every 100")).judge = [=](Case& one)
    {
        expect(one, one.exit_code == 0 && count_rows(one, "FAIL") == 0, "nothing fails");
        for (const char* row : { "connect",
                                 "identity",
                                 "change markers",
                                 "list of tags",
                                 "sizes of arrays",
                                 "definitions",
                                 "mode",
                                 "read by number",
                                 "plain tags",
                                 "arrays",
                                 "BOOL arrays",
                                 "strings",
                                 "nested UDTs",
                                 "timers and counters",
                                 "program tags",
                                 "live tags",
                                 "known values",
                                 "index of a BOOL array",
                                 "size of a BOOL array",
                                 "a tag that is not there",
                                 "steady polling",
                                 "LT_Count counts",
                                 "round trips" })
        {
            expect(one, has_row(one, "PASS", row), row);
        }
        expect(one, has(one.report, "17 values are what"), "every known value is checked");
        expect(one, has(one.report, "LT_Pumps[2].Motor.Speed") || has(one.report, "LT_Pumps[0]"),
               "the values are there to compare");
        expect(one, !has(one.report, "SpeedTest: ") && !has(one.report, "Belt1 "),
               "no other tag was read");
        expect(one, has(one.report, "PRIVATE") && has(read_files(one, "-bytes.txt"), "PRIVATE"),
               "both files say that they are private");
        expect(one, untouched(one), "nothing was written");
    };

    Case& crossed = add("numbers mixed up", FAST);
    crossed.prepare = [](Case& one) { vplc_set_crossed_tags(one.plc.vplc, 3, 16); };
    crossed.judge = [=](Case& one)
    {
        expect(one,
               one.exit_code == 1 && has_row(one, "FAIL", "plain tags") &&
                   has(one.report, "LT_Dint: 70000 by number, 123456 by name"),
               "the wrong tag's value is caught");
        expect(one, has_row(one, "FAIL", "known values") && has_row(one, "PASS", "nested UDTs"),
               "and only what is wrong fails");
    };

    Case& definition = add("wrong definition", "");
    definition.prepare = [](Case& one)
    {
        vplc_set_wrong_definition(one.plc.vplc, one.plc.conveyor, true);
        std::string path = one.folder + "\\pick.txt";
        FILE* file = fopen(path.c_str(), "wb");
        fprintf(file,
                "\xEF\xBB\xBF# a comment\r\nbelt1\r\n  LT_Dint  # and one here\r\nNotThere\n");
        fclose(file);
        one.arguments = " --tags " + path + FAST;
    };
    definition.judge = [=](Case& one)
    {
        expect(one,
               one.exit_code == 1 && has_row(one, "FAIL", "UDTs") &&
                   has(one.report, "Belt1.Length: 60 by number, 1200 by name"),
               "members in each other's place are caught");
        expect(one, has_row(one, "SKIPPED", "tags picked") && has(one.report, "NotThere"),
               "a name that is not there is told of");
        expect(one,
               has_row(one, "PASS", "plain tags") && has_row(one, "SKIPPED", "strings") &&
                   !has(one.report, "LT_Real  "),
               "only the picked ones are read");
    };

    Case& old = add("firmware 20", FAST);
    old.prepare = [](Case& one)
    {
        vplc_set_old_firmware(one.plc.vplc, true);
        vplc_set_no_change_markers(one.plc.vplc, true);
        int hidden = vplc_add_tag(one.plc.vplc, "LT_Hidden", TAG_DINT, 1);
        vplc_set_secret_tag(one.plc.vplc, hidden, true);
    };
    old.judge = [=](Case& one)
    {
        expect(one,
               has_row(one, "NOT SUPPORTED", "read by number") &&
                   has_row(one, "NOT SUPPORTED", "change markers") &&
                   has_row(one, "PASS", "nested UDTs"),
               "no numbers is not a failure");
        expect(one,
               count_rows(one, "FAIL") == 0 && one.exit_code == 0 &&
                   has(one.report, "LT_Hidden can't be read"),
               "nor is a tag that the PLC refuses");
    };

    Case& refusals = add("refuses much", FAST);
    refusals.prepare = [](Case& one)
    {
        vplc_set_no_change_markers(one.plc.vplc, true);
        vplc_set_refuse_large_open(one.plc.vplc, true);
    };
    refusals.judge = [=](Case& one)
    {
        expect(one,
               has(one.report, "the small Forward Open") && count_rows(one, "FAIL") == 0 &&
                   has_row(one, "NOT SUPPORTED", "read by number"),
               "a small connection and no markers do for the rest");
    };

    add("identify", " --identify").judge = [=](Case& one)
    {
        expect(one,
               one.exit_code == 0 && has_row(one, "PASS", "identity") &&
                   count_rows(one, "PASS") == 2 && has(one.report, "serial 00C0FFEE"),
               "says what it is, and ends");
        expect(one, vplc_request_count(one.plc.vplc) < 8, "and asks nothing else");
    };

    Case& list = add("list", " --list");
    list.prepare = [](Case& one) { vplc_set_no_definition(one.plc.vplc, one.plc.conveyor, true); };
    list.judge = [=](Case& one)
    {
        std::string tags = read_files(one, "-tags.txt");
        std::string pick = read_files(one, "-pick.txt");
        expect(one, one.exit_code == 0 && count_rows(one, "FAIL") == 0, "nothing fails");
        expect(one,
               has(tags, "Belt1") && has(tags, "without a definition") && has(tags, "Guard1") &&
                   has(tags, "LT_Pumps") && has(tags, "LT_Pump[3]") && has(tags, "REAL[3,4]") &&
                   has(tags, "Program:MainProgram.LT_Prog"),
               "a structure without a definition does not stop the list");
        expect(one, has(tags, "UDT with a predefined type") && has(tags, "Add-On Instruction"),
               "the kinds are told apart");
        expect(one,
               has(pick, "LT_Dint\n") && has(pick, "Valve1\n") && !has(pick, "Guard1") &&
                   !has(pick, "SpeedTest"),
               "the suggestion has small ones of each kind");
        expect(one, !has(one.report, "123456") && !has(one.said, "123456"),
               "and no value is read");
    };

    Case& without = add("no definition", "");
    without.prepare = [](Case& one)
    {
        vplc_set_no_definition(one.plc.vplc, one.plc.conveyor, true);
        std::string path = one.folder + "\\pick.txt";
        FILE* file = fopen(path.c_str(), "wb");
        fprintf(file, "Belt1\nBelt2\nValve1\nGuard1\nLT_Int\n");
        fclose(file);
        one.arguments = " --tags " + path + FAST;
    };
    without.judge = [=](Case& one)
    {
        expect(one, one.exit_code == 0 && has(one.report, "Belt1 can't be read"),
               "one that can't be read is told of");
        expect(one,
               has(one.report, "Guard1.Fault") && has(one.report, "Belt2.Delay.PRE") &&
                   has(one.report, "Valve1.Opened"),
               "and the module's, the timer's and the Add-On's members are read");
    };

    Case& bare = add("no test tags", "");
    bare.prepare = [](Case& one)
    {
        for (int tag = 0; tag < 19; tag++) // all of LT_
        {
            vplc_remove_tag(one.plc.vplc, tag);
        }
    };
    bare.judge = [=](Case& one)
    {
        expect(one,
               one.exit_code == 0 && has_row(one, "SKIPPED", "values") &&
                   has(one.report, "--list"),
               "nothing is read unasked");
    };

    // The person and the PLC, by what the program says.
    auto play = [](Case& one)
    {
        int64_t now_ms = plc_monotonic_ms();
        Vplc* vplc = one.plc.vplc;
        auto said = [&](const char* text, int step)
        {
            if (one.step == step && has(one.said, text))
            {
                one.step++;
                one.at_ms = now_ms;
                return true;
            }
            return false;
        };
        auto later = [&](int ms, int step)
        {
            bool due = one.step == step && now_ms - one.at_ms > ms;
            one.step += due ? 1 : 0;
            one.at_ms = due ? now_ms : one.at_ms;
            return due;
        };
        if (said("Turn the key to PROG", 0))
        {
            vplc_set_mode(vplc, VplcMode::PROGRAM);
        }
        if (said("Turn the key back to RUN", 1))
        {
            vplc_set_mode(vplc, VplcMode::RUN);
        }
        if (said("Download the changed program", 2))
        {
            pretend_download_begin(one.plc);
        }
        if (later(1500, 3))
        {
            pretend_download_end(one.plc);
        }
        if (said("Pull the network cable", 4))
        {
            vplc_drop_clients(vplc);
            vplc_set_silent(vplc, true);
        }
        if (said("Put the cable back in", 5))
        {
            vplc_drop_clients(vplc);
        }
        if (later(1000, 6))
        {
            vplc_drop_clients(vplc);
            vplc_set_silent(vplc, false);
        }
    };
    std::string guided = std::string(FAST) + " --wait 20 --not-running-anything --guided";
    Case& steps = add("guided", guided);
    steps.tick = play;
    steps.judge = [=](Case& one)
    {
        expect(one, has_row(one, "PASS", "key to PROG") && has_row(one, "PASS", "key to RUN"),
               "the key");
        expect(one,
               has_row(one, "PASS", "download") &&
                   has(one.report, "looked everything up again; 2 changes"),
               "the download: a tag and a UDT changed");
        expect(one, has_row(one, "PASS", "cable"), "the cable");
        expect(one, one.exit_code == 0, "and nothing fails");
    };

    Case& key = add("another status word", guided + " key");
    key.prepare = [](Case& one) { vplc_set_status_word(one.plc.vplc, 0x3060); };
    key.tick = [](Case& one)
    {
        if (has(one.said, "Turn the key to PROG"))
        {
            vplc_set_status_word(one.plc.vplc, 0x3040);
        }
    };
    key.judge = [=](Case& one)
    {
        expect(one,
               has_row(one, "FAIL", "key to PROG") &&
                   has(one.report, "from 0x3060 to 0x3040, but the library says unknown"),
               "a word that we read wrongly is caught, with both words");
    };

    Case& stuck = add("markers that do not change", guided + " download");
    stuck.prepare = [](Case& one)
    {
        vplc_set_stuck_markers(one.plc.vplc, true);
        one.step = 2;
    };
    stuck.tick = play;
    stuck.judge = [=](Case& one)
    { expect(one, has_row(one, "FAIL", "download"), "a download that does not show is caught"); };

    Case& nothing = add("nobody does anything",
                        std::string(FAST) + " --wait 2 --not-running-anything --guided");
    nothing.judge = [=](Case& one)
    {
        expect(one,
               count_rows(one, "FAIL") == 0 && has_row(one, "SKIPPED", "key to PROG") &&
                   has_row(one, "SKIPPED", "download") && has_row(one, "SKIPPED", "cable"),
               "is skipped, not failed");
    };

    std::string writes = std::string(FAST) + " --not-running-anything --write LT_W_Bool --write "
                                             "LT_W_Int --write LT_W_Dint --write LT_W_Real";
    auto see_change = [](Case& one)
    {
        bool is_other = vplc_get_integer(one.plc.vplc, "LT_W_Dint") != 70000;
        bool first = is_other && !one.changed;
        one.changed = one.changed || is_other;
        return first;
    };
    Case& write = add("write", writes);
    write.tick = [=](Case& one) { see_change(one); };
    write.judge = [=](Case& one)
    {
        expect(one,
               one.changed && one.exit_code == 0 && has_row(one, "PASS", "write LT_W_Bool") &&
                   has_row(one, "PASS", "write LT_W_Int") &&
                   has_row(one, "PASS", "write LT_W_Dint") &&
                   has_row(one, "PASS", "write LT_W_Real"),
               "all four kinds are written");
        expect(one, untouched(one), "and put back");
    };

    Case& lost = add("connection lost after a write",
                     std::string(FAST) + " --not-running-anything --write LT_W_Dint");
    lost.tick = [=](Case& one)
    {
        if (see_change(one))
        {
            vplc_drop_clients(one.plc.vplc);
        }
    };
    lost.judge = [=](Case& one)
    { expect(one, one.changed && untouched(one), "it is put back after connecting again"); };

    Case& stopped = add("Ctrl+C after a write",
                        std::string(FAST) + " --not-running-anything --write LT_W_Dint");
    stopped.tick = [=](Case& one)
    {
        if (see_change(one))
        {
            GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, one.process.dwProcessId);
        }
    };
    stopped.judge = [=](Case& one)
    {
        expect(one, one.changed && untouched(one) && has_row(one, "SKIPPED", "write LT_W_Dint"),
               "it is put back first");
    };

    Case& refused =
        add("write refused", std::string(FAST) + " --not-running-anything --write LT_W_Dint");
    refused.prepare = [](Case& one) { vplc_set_read_only(one.plc.vplc, 16, true); };
    refused.judge = [=](Case& one)
    {
        expect(one,
               has_row(one, "FAIL", "write LT_W_Dint") && has(one.report, "70000 again") &&
                   untouched(one),
               "is told of");
    };

    for (const char* bad :
         { " --write LT_Dint", " --write LT_W_Int", " --write Speed", " --write LT_W_Int.3",
           " --guided", " --list --write LT_W_Int", " --every 5", " --nonsense" })
    {
        add(bad, bad).judge = [=](Case& one)
        {
            expect(one, one.exit_code == 2 && vplc_request_count(one.plc.vplc) == 0,
                   "is refused before connecting");
        };
    }

    for (const char* what : { "write", "read" })
    {
        add(what, std::string("test ") + what).judge = [=](Case& one)
        {
            expect(one, one.exit_code == GUARD_EXIT_CODE && untouched(one),
                   "the guard stops the program, and nothing is written");
        };
    }
    return cases;
}

static void run_cases(std::vector<Case>& cases)
{
    CreateDirectoryA("obj\\runs", nullptr);
    size_t next = 0;
    Case* running[SIDE_BY_SIDE] = {};
    int64_t started_ms[SIDE_BY_SIDE] = {};
    bool any = true;
    while (any)
    {
        any = false;
        for (size_t k = 0; k < SIDE_BY_SIDE; k++)
        {
            if (running[k] == nullptr && next < cases.size())
            {
                Case& one = cases[next];
                one.address = ADDRESSES[k];
                one.folder = "obj\\runs\\" + std::to_string(next);
                next++;
                CreateDirectoryA(one.folder.c_str(), nullptr);
                WIN32_FIND_DATAA found;
                HANDLE files = FindFirstFileA((one.folder + "\\*.txt").c_str(), &found);
                for (BOOL more = files != INVALID_HANDLE_VALUE; more;
                     more = FindNextFileA(files, &found))
                {
                    DeleteFileA((one.folder + "\\" + found.cFileName).c_str()); // of the last time
                }
                FindClose(files);
                bool ready = pretend_make(one.plc, one.address.c_str());
                check(ready, one.name.c_str(), ready ? "" : plc_last_error());
                if (one.prepare)
                {
                    one.prepare(one);
                }
                if (ready && start(one))
                {
                    running[k] = &one;
                    started_ms[k] = plc_monotonic_ms();
                }
                else
                {
                    pretend_destroy(one.plc);
                }
            }
            if (running[k] == nullptr)
            {
                continue;
            }
            any = true;
            Case& one = *running[k];
            pretend_tick(one.plc);
            read_output(one);
            if (one.tick)
            {
                one.tick(one);
            }
            bool over = WaitForSingleObject(one.process.hProcess, 0) == WAIT_OBJECT_0;
            if (!over && plc_monotonic_ms() - started_ms[k] < LONGEST_MS)
            {
                continue;
            }
            check(over, one.name.c_str(), "it ends by itself");
            if (!over)
            {
                TerminateProcess(one.process.hProcess, 99);
                WaitForSingleObject(one.process.hProcess, 1000);
            }
            DWORD code = 0;
            GetExitCodeProcess(one.process.hProcess, &code);
            one.exit_code = (int)code;
            read_output(one);
            one.report = read_files(one, "-report.txt");
            int before = failures;
            one.judge(one);
            log_output("%-32s %s, %.1f s", one.name.c_str(), failures == before ? "ok" : "FAILED",
                       (double)(plc_monotonic_ms() - started_ms[k]) / 1000.0);
            if (failures != before)
            {
                log_output("%s", one.said.c_str());
            }
            CloseHandle(one.process.hProcess);
            CloseHandle(one.process.hThread);
            CloseHandle(one.output);
            pretend_destroy(one.plc);
            running[k] = nullptr;
        }
        any = any || next < cases.size();
        net_sleep(1);
    }
}

static bool start(Case& one)
{
    std::string command =
        one.arguments.rfind("test ", 0) == 0
            ? "bin\\plccheck-tests.exe " + one.arguments.substr(5) + " " + one.address
            : "bin\\plccheck.exe " + one.address + one.arguments + " --out " + one.folder;
    SECURITY_ATTRIBUTES inherit = { sizeof(inherit), nullptr, TRUE };
    HANDLE write = nullptr;
    if (!CreatePipe(&one.output, &write, &inherit, 1 << 20))
    {
        return false;
    }
    SetHandleInformation(one.output, HANDLE_FLAG_INHERIT, 0);
    // Only the pipe is passed on, or the listening sockets of the PLCs would be too.
    unsigned char room[256];
    SIZE_T size = sizeof(room);
    STARTUPINFOEXA startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = write;
    startup.StartupInfo.hStdError = write;
    startup.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room;
    InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size);
    UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                              &write, sizeof(write), nullptr, nullptr);
    BOOL ok = CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE,
                             CREATE_NEW_PROCESS_GROUP | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                             nullptr, &startup.StartupInfo, &one.process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    CloseHandle(write);
    check(ok, one.name.c_str(), "it starts");
    return ok != 0;
}

static void read_output(Case& one)
{
    DWORD there = 0;
    while (PeekNamedPipe(one.output, nullptr, 0, nullptr, &there, nullptr) && there > 0)
    {
        char text[4096];
        DWORD got = 0;
        if (!ReadFile(one.output, text, sizeof(text), &got, nullptr) || got == 0)
        {
            return;
        }
        one.said.append(text, got);
    }
}

static std::string read_files(const Case& one, const char* ending)
{
    std::string text;
    WIN32_FIND_DATAA found;
    HANDLE files = FindFirstFileA((one.folder + "\\plccheck-*" + ending).c_str(), &found);
    if (files == INVALID_HANDLE_VALUE)
    {
        return text;
    }
    FindClose(files);
    FILE* file = fopen((one.folder + "\\" + found.cFileName).c_str(), "rb");
    char part[4096];
    size_t got = 0;
    while (file != nullptr && (got = fread(part, 1, sizeof(part), file)) > 0)
    {
        text.append(part, got);
    }
    if (file != nullptr)
    {
        fclose(file);
    }
    return text;
}

static bool has_row(const Case& one, const char* result, const char* name)
{
    char start[96];
    snprintf(start, sizeof(start), "\n%-14s %-22s ", result, name);
    return has(one.report, start);
}

// In the summary, which comes before the details.
static int count_rows(const Case& one, const char* result)
{
    std::string summary = one.report.substr(0, one.report.find("DETAILS"));
    char start[32];
    snprintf(start, sizeof(start), "\n%-14s ", result);
    int count = 0;
    for (size_t at = summary.find(start); at != std::string::npos;
         at = summary.find(start, at + 1))
    {
        count++;
    }
    return count;
}

static bool has(const std::string& text, const char* part)
{
    return text.find(part) != std::string::npos;
}
