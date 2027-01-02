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

#include <algorithm>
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
static void test_expected();
static void test_records();
static void test_cables();
static void test_details(SimNetwork* sim, Profinet* pn);
static void test_addresses_on_network(SimNetwork* sim, Profinet* pn);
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
    test_expected();
    test_records();
    test_cables();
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

static PnDevice made_up(const char* name, const char* type, uint8_t number)
{
    PnDevice device;
    device.dcp.station_name = name;
    device.dcp.type = type;
    device.dcp.mac = { 2, 0, 0, 0, 0, number };
    device.answered = true;
    return device;
}

static void test_expected()
{
    std::vector<PnExpected> list;
    std::string error;
    check(pn_expected_parse(
              "\xEF\xBB\xBFName;Type\r\nplc-1;S7\r\n\r\n# old\r\nRack-1 , \"ET 200SP\" \r\n"
              "drive-7\tdrive # soon\nvalve",
              list, error) &&
              list.size() == 4 && list[0].name == "plc-1" && list[0].type == "S7" &&
              list[1].name == "Rack-1" && list[1].type == "ET 200SP" && list[2].type == "drive" &&
              list[3].name == "valve" && list[3].type.empty(),
          "a list, as Excel and as people write it");
    check(!pn_expected_parse("", list, error) && !pn_expected_parse("# nothing\n", list, error) &&
              !pn_expected_parse("name\n", list, error),
          "a list with nothing in it");
    check(!pn_expected_parse("a\nb c\n", list, error) && error.find("line 2") == 0,
          "a name that can't be, with its line");
    check(!pn_expected_parse(std::string("\xFF\xFE"
                                         "a\0b\0",
                                         6),
                             list, error),
          "UTF-16");

    pn_expected_parse("plc-1,S7\nrack-1,ET 200SP\ndrive-7,Sinamics\nvalve\npump\n", list, error);
    std::vector<PnDevice> devices = {
        made_up("plc-1", "S7-1500", 1),     made_up("RACK-1", "et 200sp", 2),
        made_up("drive-7", "Movidrive", 3), made_up("pump", "VLT", 4),
        made_up("pump", "VLT", 5),          made_up("", "CM589-PNIO", 6),
        made_up("valve", "gone", 7)
    };
    devices[6].answered = false;
    std::vector<PnExpectedRow> rows = pn_expected_compare(list, devices);
    check(rows.size() == 6 && rows[0].match == PnMatch::FOUND && rows[1].match == PnMatch::FOUND &&
              rows[2].match == PnMatch::OTHER_TYPE && rows[3].match == PnMatch::MISSING &&
              rows[4].match == PnMatch::TWICE && rows[5].match == PnMatch::NOT_LISTED &&
              rows[5].mac[5] == 6,
          "found, another type, missing, twice, not listed");
}

static void add(std::vector<uint8_t>& out, uint32_t value, int size, bool little = false)
{
    for (int i = 0; i < size; i++)
    {
        int shift = 8 * (little ? i : size - 1 - i);
        out.push_back((uint8_t)(value >> shift));
    }
}

static std::vector<uint8_t> block(uint16_t type, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> out;
    add(out, type, 2);
    add(out, (uint32_t)body.size() + 2, 2);
    out.insert(out.end(), { 1, 0 });
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

// As a device answers this question.
static std::vector<uint8_t> answer_to(const PnReadRequest& request,
                                      const std::vector<uint8_t>& record, bool little)
{
    uint8_t packet[PN_RPC_MAX];
    int len = pn_rpc_build_read(packet, request);
    std::vector<uint8_t> out(packet, packet + 80);
    out[1] = 2;
    out[4] = little ? 0x10 : 0;
    if (little)
    {
        for (auto [from, to] : { std::pair(40, 44), { 44, 46 }, { 46, 48 }, { 64, 68 } })
        {
            std::reverse(out.begin() + from, out.begin() + to);
        }
    }
    add(out, 0, 4, little);
    for (uint32_t value :
         { 64u + (uint32_t)record.size(), 1400u, 0u, 64u + (uint32_t)record.size() })
    {
        add(out, value, 4, little);
    }
    size_t at = out.size();
    out.insert(out.end(), packet + 100, packet + len);
    out[at] = 0x80;
    out[at + 36] = out[at + 37] = 0;
    out[at + 38] = (uint8_t)(record.size() >> 8);
    out[at + 39] = (uint8_t)record.size();
    out.insert(out.end(), record.begin(), record.end());
    return out;
}

static void parse_record(const uint8_t* record, int len)
{
    PnDetails details;
    PnPort port;
    pn_record_identity(record, len, details);
    pn_record_function(record, len, details);
    pn_record_description(record, len, details);
    pn_record_interface(record, len, details);
    pn_record_port(record, len, port);
    pn_record_counters(record, len, port);
    check(port.peers.size() <= 32, "no more peers than there is room for");
}

static void test_records()
{
    PnReadRequest request;
    request.activity = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    request.sequence = 0x01020304;
    request.subslot = 0x8001;
    request.index = PN_RECORD_PORT;
    uint8_t packet[PN_RPC_MAX];
    check(pn_rpc_build_read(packet, request) == 164 && packet[68] == 0 && packet[69] == 5,
          "a question, and it is a read");

    std::vector<uint8_t> body = {
        0, 0, 0, 0, 0x80, 1, 8, 'p', 'o', 'r', 't', '-', '0', '0', '1', 1
    };
    body.insert(body.end(), { 0, 0 }); // to 24 with the block's header
    body.insert(body.end(), { 8, 'p', 'o', 'r', 't', '-', '0', '0', '2', 4, 'r', 'a', 'c', 'k' });
    body.insert(body.end(), { 0, 0 }); // 40
    add(body, 0, 4);
    body.insert(body.end(), { 2, 0, 0, 0, 0, 9, 0, 0 }); // 52
    body.insert(body.end(), { 0, 0x10, 0, 0 });
    add(body, 0, 4);
    add(body, 0, 4);
    body.insert(body.end(), { 5, 1, 0, 0 });
    add(body, 1, 4);
    std::vector<uint8_t> record = block(0x020F, body);
    PnPort port;
    check(pn_record_port(record.data(), (int)record.size(), port) && port.name == "port-001" &&
              port.peers.size() == 1 && port.peers[0].port == "port-002" &&
              port.peers[0].station == "rack" && port.peers[0].mac[5] == 9 && port.link == 1 &&
              port.mau == 0x10 && port.media == 1,
          "a port and who is at its other end");

    for (bool little : { false, true })
    {
        std::vector<uint8_t> good = answer_to(request, record, little);
        PnReadAnswer answer;
        std::string error;
        check(pn_rpc_parse(good.data(), (int)good.size(), request, answer, error) == 1 &&
                  answer.status == 0 && answer.record_len == (int)record.size() &&
                  memcmp(answer.record, record.data(), record.size()) == 0,
              little ? "an answer, little-endian" : "an answer");
        PnReadRequest other = request;
        other.sequence++;
        check(pn_rpc_parse(good.data(), (int)good.size(), other, answer, error) == 0,
              "an old one");
        other = request;
        other.activity[3]++;
        check(pn_rpc_parse(good.data(), (int)good.size(), other, answer, error) == 0, "another's");
        other = request;
        other.index++;
        check(pn_rpc_parse(good.data(), (int)good.size(), other, answer, error) == -1,
              "another record than asked for");

        std::vector<uint8_t> changed = good;
        std::fill(changed.begin() + 136, changed.begin() + 140, (uint8_t)0xFF);
        check(pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == -1,
              "a record of four thousand million bytes");
        changed = good;
        changed[2] = 0x04;
        check(pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == -1,
              "one piece of several");
        changed = good;
        changed[1] = 3;
        check(pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == -1,
              "a fault");
        changed[1] = 4;
        check(pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == 0,
              "still working");
        changed = good;
        changed[little ? 83 : 80] = 0xDE;
        changed[little ? 82 : 81] = 0x80;
        changed[little ? 81 : 82] = 0xB0;
        check(pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == 1 &&
                  pn_status_text(answer.status).find("no such record") != std::string::npos,
              "no such record");

        for (size_t len = 0; len < good.size(); len++)
        {
            std::vector<uint8_t> cut(good.begin(), good.begin() + (ptrdiff_t)len);
            check(pn_rpc_parse(cut.data(), (int)len, request, answer, error) <= 0, "a cut answer");
        }
        uint32_t random = 7;
        for (int i = 0; i < 300000; i++)
        {
            changed = good;
            for (int j = 0; j < 4; j++)
            {
                random = random * 1103515245 + 12345;
                size_t at = (random >> 8) % changed.size();
                at = j < 3 && at < 80 ? at + 80
                                      : at; // mostly past the header, or it is just ignored
                changed[at] = (uint8_t)(random >> 24);
            }
            if (pn_rpc_parse(changed.data(), (int)changed.size(), request, answer, error) == 1 &&
                answer.status == 0)
            {
                // In its own memory, so that reading past its end is seen.
                std::vector<uint8_t> own(answer.record, answer.record + answer.record_len);
                parse_record(own.data(), (int)own.size());
            }
        }
    }

    // Every kind of record: cut everywhere, and with each byte as large as it gets.
    for (int type : { 0x0020, 0x0021, 0x0023, 0x020F, 0x0240, 0x0251 })
    {
        for (int size : { 0, 1, 30, 54, 74, 200 })
        {
            for (int fill : { 0, 1, 0x7F, 0xFF })
            {
                std::vector<uint8_t> full =
                    block((uint16_t)type, std::vector<uint8_t>((size_t)size, (uint8_t)fill));
                for (size_t len = 0; len <= full.size(); len++)
                {
                    std::vector<uint8_t> cut(full.begin(), full.begin() + (ptrdiff_t)len);
                    parse_record(cut.data(), (int)len);
                }
            }
        }
    }
}

static PnPort port_to(const char* name, const char* station, const char* port_there)
{
    PnPort port;
    port.name = name;
    port.link = 1;
    port.peers.push_back({ port_there, station, MacAddress{ 9, 9, 9, 9, 9, 9 } });
    return port;
}

static void test_cables()
{
    std::vector<PnDevice> devices = { made_up("a", "", 1), made_up("b", "", 2),
                                      made_up("c", "", 3), made_up("d", "", 4) };
    devices[0].details.ports = { port_to("port-001", "b", "port-001"),
                                 port_to("port-002", "c", "port-001"),
                                 port_to("port-003", "office-switch", "7") };
    devices[1].details.ports = { port_to("port-001", "", "port-001.a"),
                                 port_to("port-002", "d", "port-001") };
    devices[2].details.ports = { port_to("port-001", "b", "port-009") };
    std::vector<PnCable> cables = pn_cables(devices);
    check(cables.size() == 5, "five cables");
    check(cables[0].both && cables[0].to == "b" && cables[0].problem.empty(),
          "both ends say the same, each in its way");
    check(!cables[1].both && cables[1].problem.find("b port-009") != std::string::npos,
          "the other end says something else");
    check(cables[2].to == "office-switch" && cables[2].problem.empty(), "to what has no PROFINET");
    check(cables[3].to == "d" && !cables[3].both && cables[3].problem.empty(), "one not asked");
    check(cables[4].problem.find("doesn't see it") != std::string::npos, "one that sees nothing");
    check(pn_cables({}).empty(), "no devices");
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

    test_details(sim, pn);
    test_addresses_on_network(sim, pn);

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

static const PnDetails& read_details(SimNetwork* sim, Profinet* pn, const std::string& name)
{
    check(profinet_read_details(pn, by_name(pn, name)->dcp.mac), name.c_str());
    for (int i = 0; i < 500 && profinet_details_left(pn) > 0; i++)
    {
        run_for(sim, pn, 20);
    }
    return by_name(pn, name)->details;
}

static void test_details(SimNetwork* sim, Profinet* pn)
{
    int sets = sim_network_set_count(sim);
    frames_sent = 0;
    const PnDetails& drive = read_details(sim, pn, "drive-7");
    check(drive.state == PnDetailsState::DONE && drive.error.empty() &&
              drive.order_id == "ORDER-3" && drive.serial == "SN-1003" &&
              drive.software == "V1.2.3" && drive.hardware == 3 && drive.vendor_id == 266 &&
              drive.function == "=A1+MOVIDRIVE" && drive.location == "Cabinet 4" &&
              drive.description.empty(),
          "who made it, answered from another port");
    check(drive.ports.size() == 2 && drive.ports[0].name == "port-001" &&
              drive.ports[0].peers.size() == 1 && drive.ports[0].peers[0].station == "io-rack-1" &&
              drive.ports[1].link == 1 && drive.ports[1].has_counters &&
              drive.ports[1].in_octets == 1000000,
          "and its two ports");
    const PnDetails& island = read_details(sim, pn, "valve-island");
    check(island.state == PnDetailsState::DONE && island.ports.size() == 2 &&
              island.ports[0].in_errors == 4711,
          "one that answers little-endian, with errors");
    const PnDetails& plc = read_details(sim, pn, "plc-main");
    check(plc.ports.size() == 2 && plc.ports[1].link == 2 && plc.ports[1].peers.empty(),
          "a port with nothing in it");
    read_details(sim, pn, "io-rack-1");
    std::vector<PnCable> cables = pn_cables(profinet_devices(pn));
    int both = 0;
    int wrong = 0;
    for (const PnCable& cable : cables)
    {
        both += cable.both ? 1 : 0;
        wrong += cable.problem.empty() ? 0 : 1;
    }
    check(cables.size() == 5 && both == 2 && wrong == 1,
          "the cables, one of them a contradiction");

    const PnDetails& silent =
        read_details(sim, pn,
                     "packaging-hall-2.line-14.infeed-conveyor-section-3.left-hand-side."
                     "motor-starter-cabinet-with-a-very-long-name-indeed.slot-4");
    check(silent.state == PnDetailsState::FAILED && silent.error.find("no answer") == 0,
          "one that doesn't answer");
    check(read_details(sim, pn, "pump-a").error.find("02-00-00-00-01-09") != std::string::npos,
          "another one with the same address answers");
    check(read_details(sim, pn, "scale-2").state == PnDetailsState::DONE &&
              by_name(pn, "scale-2")->details.ports.empty(),
          "one that knows nothing of its ports");

    for (const PnDevice& device : profinet_devices(pn))
    {
        bool begun = profinet_read_details(pn, device.dcp.mac);
        check(begun == (device.dcp.ip >> 8 == 0x7F0000),
              "only those in this PC's subnet are read");
    }
    check(by_name(pn, "far-away")->details.error.find("subnet") != std::string::npos,
          "and the others say so");
    run_for(sim, pn, 50);
    profinet_stop_details(pn);
    check(profinet_details_left(pn) == 0 &&
              by_name(pn, "encoder-1")->details.state == PnDetailsState::NONE,
          "stopped in the middle");
    check(read_details(sim, pn, "drive-7").state == PnDetailsState::DONE, "and it reads again");
    check(frames_sent == 0 && sim_network_set_count(sim) == sets,
          "nothing was changed by reading");
}

static void test_addresses_on_network(SimNetwork* sim, Profinet* pn)
{

    constexpr uint32_t BASE = 0x7F000000;
    constexpr uint32_t MASK = 0xFFFFFF00;
    std::string error;
    MacAddress mac = by_name(pn, "abb-line12")->dcp.mac;
    sets_sent = 0;
    frames_sent = 0;
    check(!profinet_set_ip(pn, mac, BASE + 51, MASK, 0, false, error), "this PC's own address");
    check(!profinet_set_ip(pn, mac, BASE + 255, MASK, 0, false, error), "one that can't be");
    check(frames_sent == 0, "and nothing was sent");
    check(profinet_set_ip(pn, mac, BASE + 53, MASK, 0, false, error) &&
              finish_change(sim, pn).state == PnChangeState::FAILED &&
              profinet_change(pn).text.find("io-rack-1 has it") == 0,
          "one that another device has");
    check(profinet_set_ip(pn, mac, BASE + 70, MASK, 0, false, error) &&
              finish_change(sim, pn).state == PnChangeState::FAILED &&
              profinet_change(pn).text.find("02-00-00-00-00-46 has it") == 0,
          "one of something without PROFINET");
    check(sets_sent == 0, "neither was sent");

    check(profinet_set_ip(pn, mac, BASE + 75, MASK, BASE + 1, false, error) &&
              finish_change(sim, pn).state == PnChangeState::DONE && sets_sent == 1 &&
              !sim_network_last_was_permanent(sim),
          "an address until the power goes off");
    const DcpDevice& now = by_name(pn, "abb-line12")->dcp;
    check(now.ip == BASE + 75 && now.mask == MASK && now.ip_info == 1, "the list shows it");
    check(profinet_set_ip(pn, mac, BASE + 75, MASK, 0, true, error) &&
              finish_change(sim, pn).state == PnChangeState::DONE &&
              sim_network_last_was_permanent(sim),
          "the same for good");
    const PnDevice* robot = by_name(pn, "Old_Robot 1");
    check(profinet_set_ip(pn, robot->dcp.mac, BASE + 76, MASK, 0, false, error) &&
              finish_change(sim, pn).state == PnChangeState::FAILED &&
              profinet_change(pn).text.find("DCP error 6") != std::string::npos,
          "one in use refuses an address");
    const PnDevice* liar = by_name(pn, "liar");
    check(profinet_set_ip(pn, liar->dcp.mac, BASE + 77, MASK, 0, false, error) &&
              finish_change(sim, pn).state == PnChangeState::FAILED &&
              profinet_change(pn).text.find("still has 127.0.0.62") != std::string::npos,
          "one that says yes and keeps its own");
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
