// profinet-tests.exe: the library's PROFINET module, first its bytes and rules, then the whole
// flow against the pretend network, in this process. Exit code 1 if anything failed.
//
//     profinet-tests            everything, about a minute
//     profinet-tests quick      without the pretend network
//
// Sends nothing to a real network adapter.
#include "log.hpp"
#include "profinet.hpp"
#include "sim/sim_network.hpp"

#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

static int checks = 0;
static int failures = 0;
static int frames_sent = 0;
static int sets_sent = 0; // as seen on the wire

static void check(bool ok, const char* what);
static void test_names();
static void test_addresses();
static void test_damaged_frames();
static void test_simulator();
static void trace(bool sending, const uint8_t* frame, int len);
static void run_for(SimNetwork* sim, Profinet* pn, int ms);
static const PnChange& finish_change(SimNetwork* sim, Profinet* pn);
static const PnDevice* by_name(const Profinet* pn, const std::string& name);
static bool has_problem(const Profinet* pn, const PnDevice* device, const char* part);
static void name_it(SimNetwork* sim, Profinet* pn, const char* from, const char* to,
                    PnChangeState state, const char* text, const char* what);

int main(int argc, char** argv)
{
    test_names();
    test_addresses();
    test_damaged_frames();
    if (argc < 2 || strcmp(argv[1], "quick") != 0)
    {
        test_simulator();
    }
    log_output("%d checks, %d failed", checks, failures);
    return failures == 0 ? 0 : 1;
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

static void test_names()
{
    std::string advice;
    for (const char* good : { "a", "abb-line1", "cm589-pnio-07", "line-1.pump", "x1.y2.z3.4",
                              "port-1", "port-abc", "sport-001", "1.2.3", "a.1.2.3" })
    {
        check(pn_name_problem(good, advice).empty(), good);
    }
    for (const char* bad :
         { "", "Abb", "a b", "a_b", "-a", "a-", "a..b", ".a", "a.", "a.-b", "1.2.3.4",
           "192.168.0.10", "port-001", "port-001-00001", "port-123.x", "b\xC3\xA4r", "a/b" })
    {
        check(!pn_name_problem(bad, advice).empty(), bad);
    }
    std::string label(63, 'a');
    check(pn_name_problem(label, advice).empty(), "63 characters");
    check(!pn_name_problem(label + "a", advice).empty(), "64 in one part");
    std::string full = label + "." + label + "." + label + "." + std::string(48, 'b');
    check(full.size() == 240 && pn_name_problem(full, advice).empty(), "240 in all");
    check(!pn_name_problem(full + "b", advice).empty(), "241 in all");
    check(pn_name_problem("7up", advice).empty() && !advice.empty(), "a number first: advice");
}

static void test_addresses()
{
    uint32_t ip = 0;
    check(pn_ip_parse("192.168.0.10", ip) && ip == 0xC0A8000A, "an address");
    check(!pn_ip_parse("192.168.0", ip) && !pn_ip_parse("", ip) && !pn_ip_parse("1.2.3.256", ip) &&
              !pn_ip_parse("1.2.3.4 ", ip),
          "and what is none");
    check(pn_ip_problem(0xC0A8000A, 0xFFFFFF00, 0).empty(), "a good one");
    check(pn_ip_problem(0xC0A8000A, 0xFFFFFF00, 0xC0A80001).empty(), "with a gateway");
    check(!pn_ip_problem(0, 0xFFFFFF00, 0).empty(), "0.0.0.0");
    check(!pn_ip_problem(0xE0000001, 0xFFFFFF00, 0).empty(), "multicast");
    check(!pn_ip_problem(0xC0A80000, 0xFFFFFF00, 0).empty(), "the network's");
    check(!pn_ip_problem(0xC0A800FF, 0xFFFFFF00, 0).empty(), "the broadcast's");
    check(!pn_ip_problem(0xC0A8000A, 0xFFFF00FF, 0).empty(), "a mask with a hole");
    check(!pn_ip_problem(0xC0A8000A, 0xFFFFFF00, 0xC0A80101).empty(), "a gateway elsewhere");
}

// Every length, and every byte changed, of an answer: no crash, and nothing read past its end.
static void test_damaged_frames()
{
    std::vector<uint8_t> frame = { 2,    0,    0,    0, 0, 1, 2, 0, 0, 0, 0, 9, 0x88,
                                   0x92, 0xFE, 0xFF, 5, 1, 0, 0, 0, 1, 0, 0, 0, 36 };
    const uint8_t blocks[] = { 2, 2, 0, 7, 0, 0, 'v', 'a', 'l', 'v', 'e', 0, // 12
                               2, 3, 0, 6, 0, 0, 0,   42,  1,   2,           // 10
                               1, 2, 0, 14 };                                // 4, cut off
    frame.insert(frame.end(), blocks, blocks + sizeof(blocks));
    const uint8_t rest[] = { 0, 1, 10, 0, 0, 5, 255, 255, 255, 0 };
    frame.insert(frame.end(), rest, rest + sizeof(rest)); // 26 + 36
    DcpDevice device;
    check(!frame_parse_dcp_response(frame.data(), (int)frame.size(), device),
          "a block longer than its frame");
    frame.insert(frame.end(), { 0, 0, 0, 0 });
    frame[25] = 40;
    check(frame_parse_dcp_response(frame.data(), (int)frame.size(), device) &&
              device.station_name == "valve" && device.vendor_id == 42 &&
              device.ip == 0x0A000005 && device.has_name && device.has_ip && device.ip_info == 1,
          "the whole one");
    for (size_t len = 0; len < frame.size(); len++)
    {
        std::vector<uint8_t> cut(frame.begin(), frame.begin() + (ptrdiff_t)len); // its own memory
        check(!frame_parse_dcp_response(cut.data(), (int)len, device), "a cut one");
    }
    uint32_t random = 1;
    for (int i = 0; i < 200000; i++)
    {
        std::vector<uint8_t> damaged = frame;
        for (int j = 0; j < 3; j++)
        {
            random = random * 1103515245 + 12345;
            damaged[16 + (random >> 16) % (damaged.size() - 16)] = (uint8_t)(random >> 8);
        }
        frame_parse_dcp_response(damaged.data(), (int)damaged.size(), device);
    }
}

static void test_simulator()
{
    SimNetwork* sim = sim_network_create(0);
    std::string error;
    Profinet* pn = profinet_open(sim_network_adapter(), error);
    check(sim != nullptr && pn != nullptr, "the pretend network");
    if (sim == nullptr || pn == nullptr)
    {
        return;
    }
    profinet_set_trace(pn, trace);

    profinet_find(pn);
    while (profinet_finding(pn))
    {
        run_for(sim, pn, 50);
    }
    check(frames_sent == 3, "three questions");
    check(profinet_devices(pn).size() == 17, "17 devices, none of them from a damaged frame");
    const PnDevice* device = by_name(pn, "drive-7");
    check(device != nullptr && device->dcp.type == "MOVIDRIVE" && device->dcp.vendor_id == 266 &&
              device->dcp.device_id == 3 && device->dcp.role == 1 &&
              device->dcp.ip == 0x7F000036 && device->dcp.mask == 0xFFFFFF00 &&
              device->dcp.ip_info == 1,
          "everything that it says");
    check(by_name(pn, "late-gate") != nullptr, "one that answers late");
    check(by_name(pn, "packaging-hall-2.line-14.infeed-conveyor-section-3.left-hand-side."
                      "motor-starter-cabinet-with-a-very-long-name-indeed.slot-4") != nullptr,
          "a long name behind a VLAN tag");

    const PnDevice* fresh = by_name(pn, "");
    check(fresh != nullptr && fresh->dcp.ip == 0 && fresh->dcp.ip_info == 0 &&
              has_problem(pn, fresh, "No name") && has_problem(pn, fresh, "No IP yet"),
          "one without a name");
    check(has_problem(pn, by_name(pn, "mixer"), "has the same name"), "a name twice");
    check(has_problem(pn, by_name(pn, "pump-a"), "pump-b has the same IP"), "an address twice");
    check(has_problem(pn, by_name(pn, "Old_Robot 1"), "isn't allowed"),
          "a name that isn't allowed");
    check(has_problem(pn, by_name(pn, "far-away"), "subnet"), "another subnet");
    check(!has_problem(pn, by_name(pn, "io-rack-1"), ""), "and one where all is well");

    // Names that can't be: nothing may leave.
    frames_sent = 0;
    MacAddress mac = fresh->dcp.mac;
    check(!profinet_set_name(pn, mac, "Abb Line", error) && !error.empty(), "a wrong name");
    check(!profinet_set_name(pn, MacAddress{ 9, 9, 9, 9, 9, 9 }, "a", error), "nobody's MAC");
    check(!profinet_changing(pn) && frames_sent == 0, "and nothing was sent");

    name_it(sim, pn, "", "io-rack-1", PnChangeState::FAILED, "io-rack-1 has it already",
            "a name that is taken");
    check(sets_sent == 0 && sim_network_set_count(sim) == 0 && !profinet_change(pn).sent,
          "was never sent");

    check(profinet_blink(pn, mac, error), "blink");
    check(!profinet_blink(pn, mac, error), "one thing at a time");
    check(finish_change(sim, pn).state == PnChangeState::DONE && sim_network_blink_count(sim) == 1,
          "its light blinked, once");

    name_it(sim, pn, "", "abb-line1", PnChangeState::DONE, "'abb-line1'", "the new name");
    check(sets_sent == 1 && sim_network_set_count(sim) == 1, "sent once, to one device");
    const PnDevice* named = by_name(pn, "abb-line1");
    check(named != nullptr && named->dcp.mac == mac && !has_problem(pn, named, "No name"),
          "the list shows it");
    name_it(sim, pn, "abb-line1", "abb-line12", PnChangeState::DONE, "'abb-line12'",
            "an odd and an even length");

    name_it(sim, pn, "Old_Robot 1", "robot-1", PnChangeState::FAILED, "DCP error 6",
            "one that is in use refuses");
    name_it(sim, pn, "cm589-pnio-07", "abb-line2", PnChangeState::FAILED, "DCP error 5",
            "one with switches refuses");
    name_it(sim, pn, "scale-2", "scale-3", PnChangeState::FAILED, "doesn't know the command",
            "one that can't be set");
    name_it(sim, pn, "late-gate", "gate-1", PnChangeState::DONE, "'gate-1'",
            "one that takes three seconds");
    name_it(sim, pn, "silent", "encoder-1", PnChangeState::DONE, "'encoder-1'",
            "one that doesn't answer and does it");
    name_it(sim, pn, "liar", "gripper-1", PnChangeState::FAILED, "still 'liar'",
            "one that says yes and doesn't do it");

    sim_network_destroy(sim);
    sets_sent = 0;
    check(profinet_set_name(pn, mac, "abb-line3", error), "begin, and the cable is pulled");
    check(finish_change(nullptr, pn).state == PnChangeState::FAILED &&
              profinet_change(pn).text.find("didn't answer") != std::string::npos &&
              sets_sent == 1,
          "no answer, and it says so");
    profinet_find(pn);
    run_for(nullptr, pn, 4000);
    check(!by_name(pn, "io-rack-1")->answered && has_problem(pn, by_name(pn, "io-rack-1"), "last"),
          "devices that are gone are marked");
    profinet_close(pn);
}

static void trace(bool sending, const uint8_t* frame, int len)
{
    const uint8_t* dcp = frame + ETHERNET_HEADER;
    bool is_dcp = len >= FRAME_MIN_LEN && frame[12] == 0x88;
    frames_sent += sending ? 1 : 0;
    sets_sent += sending && is_dcp && dcp[2] == 4 && dcp[12] != 5 ? 1 : 0;
}

static void run_for(SimNetwork* sim, Profinet* pn, int ms)
{
    ULONGLONG end = GetTickCount64() + (ULONGLONG)ms;
    while (GetTickCount64() < end)
    {
        if (sim != nullptr)
        {
            sim_network_tick(sim);
        }
        profinet_tick(pn);
        Sleep(1);
    }
}

static const PnChange& finish_change(SimNetwork* sim, Profinet* pn)
{
    for (int i = 0; i < 1000 && profinet_changing(pn); i++)
    {
        run_for(sim, pn, 20);
    }
    return profinet_change(pn);
}

static const PnDevice* by_name(const Profinet* pn, const std::string& name)
{
    for (const PnDevice& device : profinet_devices(pn))
    {
        if (device.dcp.station_name == name)
        {
            return &device;
        }
    }
    return nullptr;
}

// Any at all, when part is "".
static bool has_problem(const Profinet* pn, const PnDevice* device, const char* part)
{
    const std::vector<PnDevice>& devices = profinet_devices(pn);
    for (size_t i = 0; i < devices.size(); i++)
    {
        if (&devices[i] != device)
        {
            continue;
        }
        for (const PnProblem& problem : pn_problems(devices, i, sim_network_adapter()))
        {
            if (problem.text.find(part) != std::string::npos)
            {
                return true;
            }
        }
    }
    return false;
}

static void name_it(SimNetwork* sim, Profinet* pn, const char* from, const char* to,
                    PnChangeState state, const char* text, const char* what)
{
    const PnDevice* device = by_name(pn, from);
    std::string error;
    check(device != nullptr && profinet_set_name(pn, device->dcp.mac, to, error), what);
    const PnChange& change = finish_change(sim, pn);
    bool right = change.state == state && change.text.find(text) != std::string::npos;
    check(right, what);
    if (!right)
    {
        log_error("it says: %s", change.text.c_str());
    }
}
