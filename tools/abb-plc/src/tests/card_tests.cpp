// Checks for the card reader and the network frames. Run from the repo root; prints each failure
// and exits non-zero if there is any.
//
//   --simulator   scan bin\ac500-sim.exe, which must be running, and check what is found
#include "card.hpp"
#include "card_tree.hpp"
#include "file.hpp"
#include "guide.hpp"
#include "log.hpp"
#include "profinet_frames.hpp"
#include "net/net_scan.hpp"
#include "version_search.hpp"

#include <cstring>
#include <string>
#include <vector>

constexpr ULONGLONG SIMULATOR_WAIT_MS = 40000;

static int failures = 0;

static void check(bool ok, const char* what);
static bool has_finding(const CardReport& report, Severity severity, const char* part);
static std::string fact(const CardReport& report, const char* label);
static void test_versions();
static void test_good_card();
static void test_program_only();
static void test_bad_card();
static void test_not_a_card();
static void test_dcp();
static void test_arp();
static void test_guess();
static void test_guide();
static void test_several_cards();
static void test_tree();
static void test_version_search();
static void test_simulator();

int main(int argc, char** argv)
{
    if (argc > 1 && strcmp(argv[1], "--simulator") == 0)
    {
        test_simulator();
        log_output(failures == 0 ? "simulator: all tests passed" : "%d failed", failures);
        return failures == 0 ? 0 : 1;
    }
    test_versions();
    test_good_card();
    test_program_only();
    test_bad_card();
    test_not_a_card();
    test_dcp();
    test_arp();
    test_guess();
    test_guide();
    test_several_cards();
    test_tree();
    test_version_search();
    log_output(failures == 0 ? "all tests passed" : "%d failed", failures);
    return failures == 0 ? 0 : 1;
}

static void check(bool ok, const char* what)
{
    if (!ok)
    {
        log_output("FAILED: %s", what);
        failures++;
    }
}

static bool has_finding(const CardReport& report, Severity severity, const char* part)
{
    for (const CardFinding& finding : report.findings)
    {
        if (finding.severity == severity && finding.text.find(part) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

static std::string fact(const CardReport& report, const char* label)
{
    for (const CardFact& item : report.facts)
    {
        if (item.label == label)
        {
            return item.value;
        }
    }
    return "";
}

static void test_versions()
{
    check(card_version_in_name("AC500_V3_SystemFirmware_V3.7.0.99_zzz.tar.bz2") == "3.7.0.99",
          "version in ABB's example name");
    check(card_version_in_name("AC500_V3_DisplayFirmware_V3.0.0.0.app") == "3.0.0.0",
          "version before an extension");
    check(card_version_in_name("Application.app").empty(), "no version in a plain name");
    check(card_compare_versions("3.10", "3.9") > 0, "3.10 is newer than 3.9");
    check(card_compare_versions("3.6.0.1", "3.6") > 0, "a longer version is newer");
    check(card_compare_versions("3.6.0", "3.6") == 0, "a trailing zero doesn't matter");
    check(card_compare_versions("3.4.1", "3.5") < 0, "3.4.1 is older than 3.5");
}

static void test_good_card()
{
    CardReport report;
    check(card_load("samples/good-card", "", report), "good card loads");
    check(report.function_of_card == 3, "good card: FunctionOfCard");
    check(report.items.size() == 4, "good card: four items on");
    check(fact(report, "CPU firmware") == "3.7.0.99 (loads if different)", "good card: firmware");
    check(fact(report, "Safety program").find("SM560") != std::string::npos,
          "good card: safety program");
    check(fact(report, "IP addresses") == "ETH1 192.168.0.10/24", "good card: IP address");
    for (const CardFinding& finding : report.findings)
    {
        check(finding.severity == Severity::INFO, finding.text.c_str());
    }
}

// The layout Automation Builder gives a card with a normal and a safety program.
static void test_program_only()
{
    CardReport report;
    check(card_load("samples/program-only", "", report), "program-only card loads");
    check(report.function_of_card == 1, "program-only: FunctionOfCard");
    check(report.items.size() == 2, "program-only: two items on");
    check(report.items.size() == 2 && report.items[1].name == "Safety program" &&
              report.items[1].active && report.items[1].file >= 0,
          "program-only: the safety program is found and loads");
    check(has_finding(report, Severity::WARNING, "loads no CPU firmware"),
          "program-only: says there is no firmware");
    for (const CardFinding& finding : report.findings)
    {
        check(finding.severity != Severity::PROBLEM, finding.text.c_str());
    }
}

static void test_bad_card()
{
    CardReport report;
    check(card_load("samples/bad-card\\", "", report), "bad card loads");
    check(has_finding(report, Severity::WARNING, "MEMORY CARD"), "bad card: extra folder");
    check(has_finding(report, Severity::PROBLEM, ".sig is missing"), "bad card: signature");
    check(has_finding(report, Severity::PROBLEM, "Version.txt"), "bad card: Version.txt");
    check(has_finding(report, Severity::PROBLEM, "CM589_Firmware"), "bad card: missing file");
    check(has_finding(report, Severity::PROBLEM, "Internal Error (1)"), "bad card: last load");
    check(has_finding(report, Severity::WARNING, "R0378"), "bad card: CPU revision");
    check(has_finding(report, Severity::WARNING, "CM589 PROFINET"), "bad card: too old for CM589");
    check(has_finding(report, Severity::WARNING, "Program is switched on"),
          "bad card: program left out by FunctionOfCard");
    check(report.findings.front().severity == Severity::PROBLEM, "bad card: worst first");
    check(report.results.size() == 2, "bad card: two results");
}

static void test_not_a_card()
{
    CardReport report;
    check(card_load("assets", "", report), "a folder that isn't a card still gives a report");
    check(has_finding(report, Severity::PROBLEM, "No SDCARD.INI"), "not a card: says so");
    check(!card_load("samples/nothing-here", "", report), "a missing folder fails");
}

static void test_dcp()
{
    MacAddress mac = { 0x00, 0x24, 0x59, 0x01, 0x02, 0x03 };
    uint8_t request[FRAME_MIN_LEN];
    frame_build_dcp_identify(request, mac, 1);
    const uint8_t expected[] = { 0x01, 0x0E, 0xCF, 0x00, 0x00, 0x00, 0x00, 0x24, 0x59, 0x01,
                                 0x02, 0x03, 0x88, 0x92, 0xFE, 0xFE, 0x05, 0x00, 0x00, 0x00,
                                 0x00, 0x01, 0x00, 0x80, 0x00, 0x04, 0xFF, 0xFF, 0x00, 0x00 };
    check(memcmp(request, expected, sizeof(expected)) == 0, "DCP request bytes");

    // Name "cm589-pnio-01" (odd length, so padded), device id, role, IP; behind a VLAN tag.
    const uint8_t response[] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x24, 0x59, 0x01, 0x02,
                                 0x03, 0x81, 0x00, 0xC0, 0x00, 0x88, 0x92, 0xFE, 0xFF, 0x05, 0x01,
                                 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x38, 0x02, 0x02, 0x00,
                                 0x0F, 0x00, 0x00, 'c',  'm',  '5',  '8',  '9',  '-',  'p',  'n',
                                 'i',  'o',  '-',  '0',  '1',  0x00, 0x02, 0x03, 0x00, 0x06, 0x00,
                                 0x00, 0x12, 0x34, 0x56, 0x78, 0x02, 0x04, 0x00, 0x04, 0x00, 0x00,
                                 0x01, 0x00, 0x01, 0x02, 0x00, 0x0E, 0x00, 0x01, 0xC0, 0xA8, 0x01,
                                 0x14, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00 };
    DcpDevice device;
    int whole = (int)sizeof(response);
    check(frame_parse_dcp_response(response, whole, device), "DCP answer parses");
    check(device.station_name == "cm589-pnio-01", "DCP station name");
    check(device.vendor_id == 0x1234 && device.device_id == 0x5678, "DCP device id");
    check(frame_ip_text(device.ip) == "192.168.1.20", "DCP address");
    check(frame_dcp_role_text(device.role) == "IO device", "DCP role");
    check(net_scan_switch_setting(device.station_name) == "01", "rotary switches from the name");
    std::vector<uint8_t> padded(response, response + whole);
    padded[48] = 0; // the name's last character
    check(frame_parse_dcp_response(padded.data(), whole, device) &&
              device.station_name == "cm589-pnio-0",
          "DCP name without the zeros after it");
    for (int len = 0; len < whole; len++)
    {
        std::vector<uint8_t> cut(response, response + len); // its own block: overreads show
        check(!frame_parse_dcp_response(cut.data(), len, device), "a cut DCP answer is refused");
    }
    check(!frame_parse_dcp_response(request, FRAME_MIN_LEN, device),
          "a DCP request isn't an answer");
}

static void test_arp()
{
    MacAddress mac = { 0x00, 0x0C, 0xDE, 0x0A, 0x0B, 0x0C };
    uint8_t frame[FRAME_MIN_LEN];
    MacAddress sender = {};
    uint32_t ip = 0;
    frame_build_arp_request(frame, mac, 0xC0A8000A, 0xC0A80014);
    check(frame_parse_arp_sender(frame, FRAME_MIN_LEN, sender, ip), "ARP parses");
    check(sender == mac && frame_ip_text(ip) == "192.168.0.10", "ARP sender");
    frame_build_arp_request(frame, mac, 0, 0xC0A80014);
    check(frame_parse_arp_sender(frame, FRAME_MIN_LEN, sender, ip) && ip == 0xC0A80014,
          "ARP probe gives the address being claimed");
    check(!frame_parse_arp_sender(frame, 41, sender, ip), "a cut ARP frame is refused");
}

static void test_guess()
{
    NetDevice device;
    check(net_scan_guess(device).empty(), "nothing known: no guess");
    device.open_ports = { 502, 11740 };
    check(net_scan_guess(device) == "A PLC, maybe the AC500 CPU", "programming port only");
    device.has_mac = true;
    device.mac = { 0x00, 0x24, 0x59, 0x01, 0x02, 0x03 };
    check(net_scan_guess(device) == "AC500 CPU", "ABB address and programming port");
    check(net_scan_ports_text(device) == "11740 programming, 502 Modbus", "ports as text");
}

static const NetDevice* device_at(const std::vector<NetDevice>& devices, const char* ip,
                                  const char* station_name)
{
    for (const NetDevice& device : devices)
    {
        if (frame_ip_text(device.ip) == ip && device.profinet.station_name == station_name)
        {
            return &device;
        }
    }
    return nullptr;
}

// The whole scan, from the questions on the wire to the list on the page.
static void test_simulator()
{
    WSADATA wsa;
    check(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "Winsock starts");
    NetScan scan;
    check(net_scan_start(scan, net_scan_simulator_adapter(), nullptr, 0), "the scan starts");

    std::vector<NetDevice> devices;
    std::string status;
    const NetDevice* late = nullptr;
    ULONGLONG start = GetTickCount64();
    while (late == nullptr && GetTickCount64() - start < SIMULATOR_WAIT_MS)
    {
        Sleep(200);
        net_scan_read(scan, devices, status);
        late = device_at(devices, "192.168.1.10", "");
    }
    check(late != nullptr && late->has_mac, "a PLC switched on during the scan is found");

    const NetDevice* module = device_at(devices, "0.0.0.0", "cm589-pnio-01");
    check(module != nullptr && net_scan_guess(*module) == "CM589 PROFINET module" &&
              module->profinet.type == "CM589-PNIO",
          "the CM589, with no address yet");
    const NetDevice* factory = device_at(devices, "192.168.0.10", "");
    check(factory != nullptr && net_scan_guess(*factory) == "ABB, maybe the AC500 CPU",
          "a CPU at its factory address, on another subnet");
    const NetDevice* cpu = device_at(devices, "127.0.0.10", "");
    check(cpu != nullptr && net_scan_guess(*cpu) == "AC500 CPU" &&
              net_scan_ports_text(*cpu) ==
                  "11740 programming, 1217 gateway, 502 Modbus, 4840 OPC UA",
          "a CPU on this subnet, with its ports");
    const NetDevice* drive = device_at(devices, "127.0.0.30", "conveyor-drive");
    check(drive != nullptr && drive->profinet.ip_conflict && net_scan_guess(*drive).empty(),
          "another maker's drive, with an address conflict");
    const NetDevice* computer = device_at(devices, "127.0.0.20", "");
    check(computer != nullptr && net_scan_guess(*computer).empty(), "another computer");
    check(devices.size() == 6, "and nothing else, damaged frames included");

    ULONGLONG stop = GetTickCount64();
    net_scan_shutdown(scan);
    check(GetTickCount64() - stop < 2000, "the scan stops quickly");
    check(!net_scan_read(scan, devices, status) && status == "Scan finished. 6 found.",
          "the last status");
    WSACleanup();
}

static void test_guide()
{
    std::string text;
    check(file_read_all("docs/guide.md", text), "the guide is there");
    Guide guide;
    guide_parse(text, guide);
    check(guide.sections.size() > 10, "guide: sections");
    for (const GuideSection& section : guide.sections)
    {
        check(!section.blocks.empty(), section.title.c_str());
        for (const GuideBlock& block : section.blocks)
        {
            for (const std::vector<std::string>& row : block.rows)
            {
                check(row.size() == block.rows.front().size(),
                      "guide: rows as wide as the header");
            }
        }
    }

    Guide found;
    guide_filter(guide, "deletes PASSWORD", found);
    check(found.sections.size() == 1 && found.sections[0].blocks.size() == 1,
          "guide search: one table");
    check(found.sections.size() == 1 && found.sections[0].blocks[0].rows.size() == 2 &&
              found.sections[0].blocks[0].rows[1][1] == "C",
          "guide search: header and the FC row");
    guide_filter(guide, "lights cd522", found);
    check(found.sections.size() == 1 && found.sections[0].blocks[0].rows.size() > 3,
          "guide search: a matching title keeps its whole section");
    guide_filter(guide, "", found);
    check(found.sections.size() == guide.sections.size(), "guide search: empty shows all");
    guide_filter(guide, "zzz", found);
    check(found.sections.empty(), "guide search: nothing found");
}

// The samples folder holds three cards, as a package with a firmware and a program card does.
static void test_several_cards()
{
    CardReport report;
    check(card_load("samples", "", report), "a folder of cards loads");
    check(report.cards.size() == 3, "several cards: all found");
    check(card_load("samples", "good-card/", report) && report.function_of_card == 3,
          "several cards: the wanted one is read");
    check(fact(report, "CPU firmware") == "3.7.0.99 (loads if different)",
          "several cards: its firmware");
    check(card_load("samples", "program-only/", report) && report.function_of_card == 1,
          "several cards: another one");
    check(fact(report, "CPU firmware").find("None on this card") == 0,
          "several cards: firmware of the others doesn't count");
}

static void test_tree()
{
    CardReport report;
    std::vector<CardNode> tree;
    check(card_load("samples/program-only", "", report), "tree: card loads");
    card_tree_build(report, tree);
    // USERDATA, COUPLER, config, USERPRG, app, crc, SDCARD.INI
    check(tree.size() == 7, "tree: every file and folder once");
    check(tree.size() == 7 && tree[0].name == "USERDATA" && tree[0].next == 6 &&
              tree[1].name == "COUPLER" && tree[1].next == 3 && tree[1].depth == 1 &&
              tree[6].name == "SDCARD.INI" && tree[6].next == 7,
          "tree: order and extent");
    for (const CardNode& node : tree)
    {
        check(node.certainty != Certainty::UNKNOWN, node.name.c_str());
    }
    Certainty certainty = Certainty::LIKELY;
    check(card_purpose("a/holiday.jpg", false, certainty).empty() &&
              certainty == Certainty::UNKNOWN,
          "purpose: says when it doesn't know");
    check(card_purpose("FIRMWARE/CPUFW/3_8_1", true, certainty) == "Version 3.8.1.",
          "purpose: version folder");
    check(card_purpose("X/AC500_V3_SystemFirmware_V3.8.1.58.tar.bz2.sig", false, certainty)
                  .rfind("Signature", 0) == 0,
          "purpose: a signature, not the firmware");
}

static void test_version_search()
{
    std::vector<VersionHit> hits;
    std::string bytes = std::string("\0\7target V3.8.1.58 ok\0", 22) +
                        "1.2 and 12345678.1.2 and " + "1.2.3.4.5 and 3.8.1.58";
    version_search_bytes(bytes, 0, hits);
    check(hits.size() == 1 && hits[0].version == "3.8.1.58" && hits[0].count == 2,
          "version search: finds and counts, ignores what isn't one");
    check(hits.size() == 1 && hits[0].around == "target V3.8.1.58 ok", "version search: context");
    hits.clear();
    std::string wide = "x"; // so the text starts at an odd place
    for (char c : std::string("v3.8.1!"))
    {
        wide += c;
        wide += '\0';
    }
    version_search_bytes(wide, 0, hits);
    check(hits.size() == 1 && hits[0].version == "3.8.1", "version search: two-byte text");
    hits.clear();
    version_search_bytes("", 0, hits);
    check(hits.empty(), "version search: an empty file");
}
