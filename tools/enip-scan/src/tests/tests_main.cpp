// enip-scan-tests.exe: byte-level checks of the CIP and EtherNet/IP code, plus two ways to
// talk to real (or fake) devices from a console:
//
//   enip-scan-tests.exe                         run the checks; exit code 1 on any failure
//   enip-scan-tests.exe --read <ip> [--slots N] [--trace]
//                                               read one device and print everything
//   enip-scan-tests.exe --reset-connections <ip>
//                                               zero one device's connection counters
//   enip-scan-tests.exe --live <devices.ini> <out folder>
//                                               a whole refresh without the window, CSV saved
//   enip-scan-tests.exe --find <range>          ListIdentity over a range, print who answers
//   enip-scan-tests.exe --web <ip> <out folder> read an adapter's diagnostics web pages, save
//                                               them and print the connections in use; asks
//                                               for the login if the adapter wants one
//   enip-scan-tests.exe --fuzz <count> [seed]   feed random and corrupted bytes and text to
//                                               every parser (stress testing); a crash or a
//                                               hang is a failure
#include "cip.hpp"
#include "details.hpp"
#include "enip.hpp"
#include "ini.hpp"
#include "log.hpp"
#include "probe.hpp"
#include "report.hpp"
#include "scan.hpp"
#include "table_columns.hpp"
#include "utf8.hpp"
#include "web_page.hpp"
#include "web_scan.hpp"

#include <winsock2.h>
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

constexpr int LIVE_POLL_MS = 50;
constexpr int FIND_WAIT_MS = 2500;
constexpr DWORD CONSOLE_LINE_SIZE = 256;

static int failures = 0;

static void check(bool condition, const char* what);
static void check_bytes(const std::vector<uint8_t>& actual, const std::vector<uint8_t>& expected,
                        const char* what);
static void test_register_session();
static void test_paths();
static void test_unconnected_send();
static void test_replies();
static void test_rr_payload();
static void test_list_identity();
static void test_ranges();
static void test_status_text();
static void test_csv();
static void test_device_sort();
static void test_port_sort();
static void test_module_sort();
static void test_column_text();
static void test_details_text();
static void test_web_links();
static void test_web_connections();
static void check_order(const char* table, int column, bool descending, const std::string& order,
                        const char* expected);
static void fill_sort_device(DeviceReport& report, int rank);
static int run_read(int count, char** arguments);
static int run_live(const char* devices_path, const char* out_folder);
static int run_find(const char* range);
static int run_web(const char* host, const char* out_folder);
static bool ask_line(const char* question, bool hidden, std::string& answer);
static std::string value_text(const ReadValue& value);
static int run_fuzz(int iterations, uint32_t seed);
static void print_report(const DeviceReport& report);

int main(int count, char** arguments)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        log_error("can't start Winsock");
        return 1;
    }

    int result = 0;
    if (count >= 3 && strcmp(arguments[1], "--read") == 0)
    {
        result = run_read(count, arguments);
    }
    else if (count == 4 && strcmp(arguments[1], "--live") == 0)
    {
        result = run_live(arguments[2], arguments[3]);
    }
    else if (count == 3 && strcmp(arguments[1], "--find") == 0)
    {
        result = run_find(arguments[2]);
    }
    else if (count == 3 && strcmp(arguments[1], "--reset-connections") == 0)
    {
        std::string text;
        result = probe_clear_connection_counters(arguments[2], ProbeSettings(), text) ? 0 : 1;
        log_output("%s: %s", arguments[2], text.c_str());
    }
    else if (count == 4 && strcmp(arguments[1], "--web") == 0)
    {
        result = run_web(arguments[2], arguments[3]);
    }
    else if ((count == 3 || count == 4) && strcmp(arguments[1], "--fuzz") == 0)
    {
        result = run_fuzz(atoi(arguments[2]), count == 4 ? (uint32_t)atoi(arguments[3]) : 1u);
    }
    else if (count == 1)
    {
        test_register_session();
        test_paths();
        test_unconnected_send();
        test_replies();
        test_rr_payload();
        test_list_identity();
        test_ranges();
        test_status_text();
        test_csv();
        test_device_sort();
        test_port_sort();
        test_module_sort();
        test_column_text();
        test_details_text();
        test_web_links();
        test_web_connections();
        log_output(failures == 0 ? "all checks passed" : "%d checks failed", failures);
        result = failures == 0 ? 0 : 1;
    }
    else
    {
        log_error("usage: enip-scan-tests [--read <ip> [--slots N] [--trace]] "
                  "[--live <devices.ini> <out folder>] [--find <range>] [--web <ip> <out folder>] "
                  "[--fuzz <count> [seed]]");
        result = 2;
    }

    WSACleanup();
    return result;
}

static void check(bool condition, const char* what)
{
    if (!condition)
    {
        failures++;
        log_error("FAILED: %s", what);
    }
}

static void check_bytes(const std::vector<uint8_t>& actual, const std::vector<uint8_t>& expected,
                        const char* what)
{
    if (actual == expected)
    {
        return;
    }
    failures++;
    std::string got;
    for (uint8_t byte : actual)
    {
        char hex[4];
        snprintf(hex, sizeof(hex), "%02X ", byte);
        got += hex;
    }
    log_error("FAILED: %s, got %s", what, got.c_str());
}

// The 28-byte example in docs/cip/protocol-ethernet-ip.md 2.4.
static void test_register_session()
{
    std::vector<uint8_t> payload = { 0x01, 0x00, 0x00, 0x00 };
    std::vector<uint8_t> message;
    enip_build_message(ENIP_REGISTER_SESSION, 0, 0, payload, message);
    std::vector<uint8_t> expected = { 0x65, 0x00, 0x04, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                      0,    0,    0,    0,    0, 0, 0, 0, 0, 0, 1, 0, 0, 0 };
    check_bytes(message, expected, "RegisterSession bytes");

    EnipHeader header = enip_parse_header(message.data());
    check(header.command == ENIP_REGISTER_SESSION && header.len == 4, "header round trip");

    std::vector<uint8_t> with_context;
    enip_build_message(ENIP_SEND_RR_DATA, 0x11223344, 0x0807060504030201ull, payload,
                       with_context);
    EnipHeader parsed = enip_parse_header(with_context.data());
    check(parsed.session_handle == 0x11223344, "session handle round trip");
    check(parsed.sender_context == 0x0807060504030201ull, "sender context round trip");
    check(with_context[12] == 0x01 && with_context[19] == 0x08, "sender context byte order");
}

// docs/cip/protocol-ethernet-ip.md 3.3 examples.
static void test_paths()
{
    std::vector<uint8_t> message;
    cip_build_get_attribute(CIP_CLASS_ETHERNET_LINK, 1, 4, message);
    check_bytes(message, { 0x0E, 0x03, 0x20, 0xF6, 0x24, 0x01, 0x30, 0x04 },
                "Get_Attribute_Single Ethernet Link 1 attribute 4");

    cip_build_get_attribute(CIP_CLASS_IDENTITY, 1, 7, message);
    check_bytes(message, { 0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x07 },
                "identity product name (doc example)");

    cip_build_get_all(CIP_CLASS_IDENTITY, 1, message);
    check_bytes(message, { 0x01, 0x02, 0x20, 0x01, 0x24, 0x01 }, "Get_Attributes_All identity");

    cip_build_get_attribute(0x6B, 0x1234, 1, message);
    check_bytes(message, { 0x0E, 0x04, 0x20, 0x6B, 0x25, 0x00, 0x34, 0x12, 0x30, 0x01 },
                "16-bit instance with pad byte");

    cip_build_get_and_clear(CIP_CLASS_ETHERNET_LINK, 2, 5, message);
    check_bytes(message, { 0x4C, 0x03, 0x20, 0xF6, 0x24, 0x02, 0x30, 0x05 },
                "Get_And_Clear Ethernet Link 2 media counters");

    cip_build_zero_counter(CIP_CLASS_CONNECTION_MANAGER, 1, 8, message);
    check_bytes(message, { 0x10, 0x03, 0x20, 0x06, 0x24, 0x01, 0x30, 0x08, 0x00, 0x00 },
                "Set_Attribute_Single zero to the connection timeouts");

    cip_build_get_attribute(CIP_CLASS_ETHERNET_LINK, 0, 2, message);
    check_bytes(message, { 0x0E, 0x03, 0x20, 0xF6, 0x24, 0x00, 0x30, 0x02 },
                "class attribute (instance 0)");
}

// docs/cip/protocol-ethernet-ip.md 4.1: path 20 06 24 01, tick, ticks, size, request, route.
static void test_unconnected_send()
{
    std::vector<uint8_t> embedded;
    cip_build_get_all(CIP_CLASS_IDENTITY, 1, embedded);
    std::vector<uint8_t> message;
    cip_build_unconnected_send(embedded, CIP_PORT_BACKPLANE, 5, 1000, message);
    check_bytes(message,
                { 0x52, 0x02, 0x20, 0x06, 0x24, 0x01, 0x02, 0xFA, 0x06, 0x00, 0x01, 0x02, 0x20,
                  0x01, 0x24, 0x01, 0x01, 0x00, 0x01, 0x05 },
                "Unconnected_Send to slot 5, 1000 ms (4 ms x 250)");

    // An odd-length embedded request gets a pad byte before the route path.
    std::vector<uint8_t> odd = { 0x0E, 0x01, 0x20 };
    cip_build_unconnected_send(odd, CIP_PORT_BACKPLANE, 3, 64, message);
    check_bytes(message,
                { 0x52, 0x02, 0x20, 0x06, 0x24, 0x01, 0x00, 0x40, 0x03, 0x00, 0x0E, 0x01, 0x20,
                  0x00, 0x01, 0x00, 0x01, 0x03 },
                "odd request padded, 64 ms (1 ms x 64)");
}

static void test_replies()
{
    const uint8_t routed_error[] = { 0xD2, 0x00, 0x01, 0x01, 0x04, 0x02 };
    CipReply reply;
    check(cip_parse_reply(routed_error, sizeof(routed_error), reply), "parse error reply");
    check(reply.service == CIP_UNCONNECTED_SEND, "reply service without the reply bit");
    check(reply.general_status == 0x01, "general status");
    check(reply.extended_status.size() == 1 && reply.extended_status[0] == 0x0204,
          "extended status word");
    check(reply.data.empty(), "no data after extended status");
    check(cip_status_text(reply).find("0x0204 Unconnected request timed out") != std::string::npos,
          "status text names the extended status");

    const uint8_t counters[] = { 0x8E, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00 };
    check(cip_parse_reply(counters, sizeof(counters), reply), "parse data reply");
    CipReader reader = cip_reader(reply.data);
    check(cip_read_u32(reader) == 42 && reader.ok, "little-endian UDINT");
    cip_read_u8(reader);
    check(!reader.ok, "reading past the end is caught");

    const uint8_t request[] = { 0x0E, 0x00, 0x00, 0x00 };
    check(!cip_parse_reply(request, sizeof(request), reply), "a request is not a reply");
    const uint8_t short_reply[] = { 0x8E, 0x00, 0x00, 0x02, 0x00 };
    check(!cip_parse_reply(short_reply, sizeof(short_reply), reply),
          "extended status longer than the reply");
}

static void test_rr_payload()
{
    std::vector<uint8_t> request = { 0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x01 };
    std::vector<uint8_t> payload;
    enip_build_rr_payload(request, 2, payload);
    check_bytes(payload,
                { 0, 0, 0, 0, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0xB2, 0x00, 0x08,
                  0x00, 0x0E, 0x03, 0x20, 0x01, 0x24, 0x01, 0x30, 0x01 },
                "SendRRData payload (null address + unconnected data)");

    std::vector<uint8_t> found;
    check(enip_parse_rr_payload(payload.data(), payload.size(), found) && found == request,
          "unconnected data item found");
    check(!enip_parse_rr_payload(payload.data(), payload.size() - 1, found),
          "truncated item rejected");
}

static void test_list_identity()
{
    std::vector<uint8_t> item;
    cip_put_u16(item, 1); // encapsulation version
    for (int i = 0; i < 16; i++)
    {
        item.push_back(0);
    }
    cip_put_u16(item, 1);      // vendor: Rockwell
    cip_put_u16(item, 12);     // device type: communications adapter
    cip_put_u16(item, 196);    // product code (1734-AENTR/C)
    item.push_back(6);
    item.push_back(1);
    cip_put_u16(item, 0x0030);
    cip_put_u32(item, 0xC0FFEE01);
    const char* name = "1734-AENTR/C";
    item.push_back((uint8_t)strlen(name));
    item.insert(item.end(), name, name + strlen(name));
    item.push_back(3); // state

    std::vector<uint8_t> payload;
    cip_put_u16(payload, 1);
    cip_put_u16(payload, 0x000C);
    cip_put_u16(payload, (uint16_t)item.size());
    payload.insert(payload.end(), item.begin(), item.end());

    EnipIdentity identity;
    check(enip_parse_list_identity(payload.data(), payload.size(), identity),
          "parse ListIdentity");
    check(identity.vendor == 1 && identity.product_code == 196, "ListIdentity numbers");
    check(identity.revision_major == 6 && identity.revision_minor == 1, "ListIdentity revision");
    check(identity.serial == 0xC0FFEE01, "ListIdentity serial");
    check(identity.product_name == name, "ListIdentity product name");
}

static void test_ranges()
{
    std::vector<std::string> addresses;
    std::string error;
    check(scan_expand_range("10.1.1.1-10.1.1.4", addresses, error) && addresses.size() == 4 &&
              addresses[3] == "10.1.1.4",
          "range a-b");
    check(scan_expand_range("10.1.1.250-254", addresses, error) && addresses.size() == 5 &&
              addresses[0] == "10.1.1.250",
          "range a-last octet");
    check(scan_expand_range("192.168.0.77/24", addresses, error) && addresses.size() == 256 &&
              addresses[0] == "192.168.0.0" && addresses[255] == "192.168.0.255",
          "range /24");
    check(scan_expand_range("10.1.1.9", addresses, error) && addresses.size() == 1,
          "single address");
    check(!scan_expand_range("10.1.1.9-3", addresses, error), "backwards range refused");
    check(!scan_expand_range("10.0.0.0/8", addresses, error), "huge range refused");
    check(!scan_expand_range("plc", addresses, error), "not a range");

    uint32_t address = 0;
    check(enip_parse_ip("10.1.2.3", address) && address == 0x0A010203, "IP to CIP form");
    check(enip_ip_text(0x0A010203) == "10.1.2.3", "CIP form to IP");
}

static void test_status_text()
{
    // Owned, configured, extended status 2: a faulted I/O connection.
    check(probe_identity_faulted(0x0025), "extended status 2 counts as faulted");
    check(probe_identity_status_text(0x0025).find("faulted I/O connection") != std::string::npos,
          "extended status text");
    check(!probe_identity_faulted(0x0065), "I/O connection in run is fine");
    check(probe_identity_faulted(0x0400), "major recoverable fault");

    // Codes as a real site reported them.
    Identity adapter;
    adapter.valid = true;
    adapter.vendor = 1;
    adapter.product_code = 196;
    adapter.product_name = "1734-AENTR/C Ethernet Adapter";
    check(probe_can_reset_counters(adapter), "AENTR/C by vendor and product code");
    adapter.product_name = "renamed";
    check(probe_can_reset_counters(adapter), "AENTR/C by code even with another name");
    Identity encoder = adapter;
    encoder.product_code = 20;
    encoder.product_name = "Safety Encoder 843ES";
    check(probe_can_reset_counters(encoder), "843ES encoder by vendor and product code");
    Identity controller = adapter;
    controller.product_code = 213;
    controller.product_name = "GuardLogix 5580 Controller";
    check(!probe_can_reset_counters(controller), "a controller's counters are left alone");
    Identity drive = adapter;
    drive.vendor = 46;
    drive.product_code = 701;
    drive.product_name = "1734-AENT lookalike";
    check(!probe_can_reset_counters(drive), "another vendor's name doesn't count");
}

static void test_csv()
{
    std::vector<DeviceReport> reports(1);
    reports[0].name = "Rack, \"A\"";
    reports[0].ip = "10.1.1.20";
    reports[0].result = ProbeResult::OK;
    EthernetPort port;
    port.instance = 1;
    port.has_media_counters = true;
    port.media_counters[(int)MediaCounter::FCS_ERRORS] = 7;
    reports[0].ports.push_back(port);

    std::string devices = report_devices_csv(reports);
    check(devices.find("\"Rack, \"\"A\"\"\"") != std::string::npos, "CSV quoting");
    check(probe_port_error_total(port) == 7, "FCS errors count as port errors");
    check(probe_has_problem(reports[0]), "a port with errors is a problem");
    std::string ports = report_ports_csv(reports);
    check(ports.find(",7,") != std::string::npos, "FCS count in ports.csv");
}

// Every Devices column, both ways. A < B < C in every column, chosen so a text sort of the
// numbers would get them wrong (10.0.0.9 before 10.0.0.10, 5 before 10 before 200). D has no
// value anywhere except Result (Not read, the smallest) and IP (10.0.0.1, the smallest).
static void test_device_sort()
{
    std::vector<DeviceReport> devices(4);
    for (int rank = 0; rank < 3; rank++)
    {
        fill_sort_device(devices[rank], rank);
    }
    devices[3].ip = "10.0.0.1";
    devices[3].result = ProbeResult::NOT_READ;

    const char letters[] = { 'A', 'B', 'C', 'D' };
    for (int column = 0; column < DEVICE_COLUMN_COUNT; column++)
    {
        bool d_has_value = column == COLUMN_IP || column == COLUMN_RESULT;
        for (int pass = 0; pass < 2; pass++)
        {
            std::vector<const DeviceReport*> rows = { &devices[2], &devices[0], &devices[3],
                                                      &devices[1] };
            table_sort_devices(rows, column, pass == 1);
            std::string order;
            for (const DeviceReport* row : rows)
            {
                order += letters[row - devices.data()];
            }
            // Descending puts D last either way: smallest when it has a value, missing when not.
            check_order("devices", column, pass == 1, order,
                        pass == 1 ? "CBAD" : (d_has_value ? "DABC" : "ABCD"));
        }
    }

    std::vector<const DeviceReport*> rows = { &devices[2], &devices[0] };
    table_sort_devices(rows, -1, false);
    check(rows[0] == &devices[2], "no sort column keeps the list order");
}

// Every Ports column, both ways: port A < B < C in every column; port D (on device D) has only
// an IP and a port number, both the smallest.
static void test_port_sort()
{
    std::vector<DeviceReport> devices(4);
    for (int rank = 0; rank < 3; rank++)
    {
        fill_sort_device(devices[rank], rank);
        EthernetPort& port = devices[rank].ports[0];
        port.instance = rank + 1;
        port.speed = { true, 100 };
        const uint32_t flags[] = { 0x00, 0x01, 0x03 }; // link down, 100M half, 100M full
        port.flags = { true, flags[rank] };
        port.has_mac = true;
        port.mac = { 0x00, 0x00, 0xBC, 0x00, 0x00, (uint8_t)(rank + 1) };
        const uint32_t counts[] = { 5, 10, 200 };
        port.has_interface_counters = true;
        port.interface_counters.fill(counts[rank]);
        port.media_counters.fill(counts[rank]);
    }
    devices[3].ip = "10.0.0.1";
    devices[3].ports.push_back(EthernetPort()); // instance 0, nothing read

    const char letters[] = { 'A', 'B', 'C', 'D' };
    for (int column = 0; column < PORT_COLUMN_COUNT; column++)
    {
        bool d_has_value = column == PORT_COLUMN_IP || column == PORT_COLUMN_PORT;
        for (int pass = 0; pass < 2; pass++)
        {
            const int order_in[] = { 2, 0, 3, 1 };
            std::vector<PortRow> rows;
            for (int index : order_in)
            {
                PortRow row;
                row.report = &devices[index];
                row.port = &devices[index].ports[0];
                rows.push_back(row);
            }
            table_sort_ports(rows, column, pass == 1);
            std::string order;
            for (const PortRow& row : rows)
            {
                order += letters[row.report - devices.data()];
            }
            check_order("ports", column, pass == 1, order,
                        pass == 1 ? "CBAD" : (d_has_value ? "DABC" : "ABCD"));
        }
    }
}

// Every Modules column, both ways: module A < B < C; module D answered nothing, slot 0.
static void test_module_sort()
{
    std::vector<DeviceReport> devices(4);
    for (int rank = 0; rank < 3; rank++)
    {
        fill_sort_device(devices[rank], rank);
        ModuleSlot& module = devices[rank].modules[0];
        module.slot = rank + 1;
        module.identity = devices[rank].identity; // product, revision, status, serial ranked
        const char* errors[] = { "a: late", "B: refused", "c: timed out" };
        module.error = errors[rank];
    }
    devices[3].ip = "10.0.0.1";
    devices[3].modules.push_back(ModuleSlot()); // slot 0, no answer, no error text

    const char letters[] = { 'A', 'B', 'C', 'D' };
    for (int column = 0; column < MODULE_COLUMN_COUNT; column++)
    {
        bool d_has_value = column == MODULE_COLUMN_IP || column == MODULE_COLUMN_SLOT;
        for (int pass = 0; pass < 2; pass++)
        {
            const int order_in[] = { 2, 0, 3, 1 };
            std::vector<ModuleRow> rows;
            for (int index : order_in)
            {
                ModuleRow row;
                row.report = &devices[index];
                row.module = &devices[index].modules[0];
                rows.push_back(row);
            }
            table_sort_modules(rows, column, pass == 1);
            std::string order;
            for (const ModuleRow& row : rows)
            {
                order += letters[row.report - devices.data()];
            }
            check_order("modules", column, pass == 1, order,
                        pass == 1 ? "CBAD" : (d_has_value ? "DABC" : "ABCD"));
        }
    }
}

// Every column of every table has a full name and help text, and every column that can show a
// problem (red text or a red count) has troubleshooting with all three parts.
static void test_column_text()
{
    DeviceReport rack;
    fill_sort_device(rack, 2); // three standard, two safety, two that didn't answer
    check(table_device_modules(rack, false) == 3 && table_device_modules(rack, true) == 2 &&
              table_device_bad_modules(rack) == 2,
          "standard, safety and bad modules counted apart");
    // Type and code from 1734-UM013 p.98; the names say nothing.
    struct SafetyCase
    {
        uint16_t type;
        uint16_t code;
        const char* catalog;
    };
    const SafetyCase cases[] = {
        { 35, 15, "1734-IB8S" }, { 35, 16, "1734-OB8S" }, { 35, 32, "1734-OBV2S" },
        { 42, 1, "1734-IE4S" },
    };
    Identity module;
    module.valid = true;
    module.vendor = 1;
    for (const SafetyCase& item : cases)
    {
        module.device_type = item.type;
        module.product_code = item.code;
        check(probe_is_safety_module(module) &&
                  std::string(probe_safety_catalog(module)) == item.catalog,
              "safety module by type and code");
    }
    module.device_type = 7;
    module.product_code = 15;
    check(!probe_is_safety_module(module) && probe_safety_catalog(module)[0] == 0,
          "a standard module with the same product code isn't safety");

    // Names as real modules report them, with type and code that say nothing.
    module.product_code = 0;
    module.product_name = "A-B 1734-IB8S 8 In";
    check(probe_is_safety_module(module) &&
              std::string(probe_safety_catalog(module)) == "1734-IB8S",
          "real IB8S by its name");
    const char* standard[] = { "1734-IB8 8 PT 24VDC SINK IN", "1734-OB8E 8 PT 24VDC SOURCE OUT" };
    for (const char* name : standard)
    {
        module.product_name = name;
        check(!probe_is_safety_module(module), "real standard module by its name");
    }

    const int device_problem_columns[] = { COLUMN_RESULT, COLUMN_STATUS, COLUMN_RING,
                                           COLUMN_RING_STATUS, COLUMN_SUPERVISOR,
                                           COLUMN_WEB_CONNECTIONS,
                                           COLUMN_PORT_ERRORS, COLUMN_BAD_MODULES,
                                           COLUMN_FIRST_ERROR };
    for (int column : device_problem_columns)
    {
        const Troubleshooting* trouble = table_device_column_troubleshooting(column);
        check(trouble != nullptr && trouble->causes != nullptr && trouble->check != nullptr,
              "devices problem column has troubleshooting");
    }
    for (int column = COLUMN_COUNTERS; column < COLUMN_PORT_ERRORS; column++)
    {
        check(table_device_column_troubleshooting(column) != nullptr,
              "connection counter has troubleshooting");
    }
    for (int i = 0; i < PORT_COUNTER_COLUMN_COUNT; i++)
    {
        if (PORT_COUNTER_COLUMNS[i].is_error)
        {
            check(table_port_column_troubleshooting(PORT_COLUMN_COUNTERS + i) != nullptr,
                  "port error counter has troubleshooting");
        }
    }
    check(table_port_column_troubleshooting(PORT_COLUMN_LINK) != nullptr &&
              table_port_column_troubleshooting(PORT_COLUMN_ERROR_TOTAL) != nullptr,
          "link and error total have troubleshooting");
    check(table_module_column_troubleshooting(MODULE_COLUMN_PRODUCT) != nullptr &&
              table_module_column_troubleshooting(MODULE_COLUMN_STATUS) != nullptr &&
              table_module_column_troubleshooting(MODULE_COLUMN_ERROR) != nullptr,
          "module problem columns have troubleshooting");
    check(table_device_column_troubleshooting(COLUMN_NAME) == nullptr &&
              table_port_column_troubleshooting(PORT_COLUMN_MAC) == nullptr,
          "plain columns have no troubleshooting");

    for (int column = 0; column < DEVICE_COLUMN_COUNT; column++)
    {
        check(table_device_column_name(column)[0] != '\0' &&
                  strlen(table_device_column_help(column)) > 40,
              "devices column has a name and help");
    }
    for (int column = 0; column < PORT_COLUMN_COUNT; column++)
    {
        check(table_port_column_name(column)[0] != '\0' &&
                  strlen(table_port_column_help(column)) > 40,
              "ports column has a name and help");
    }
    for (int column = 0; column < MODULE_COLUMN_COUNT; column++)
    {
        check(table_module_column_name(column)[0] != '\0' &&
                  strlen(table_module_column_help(column)) > 40,
              "modules column has a name and help");
    }

    // Short header names: present, no longer than the full name, unique in their table.
    typedef const char* (*NameFunction)(int);
    struct NamePair
    {
        NameFunction full;
        NameFunction shortened;
        int count;
        const char* table;
    };
    const NamePair pairs[] = {
        { table_device_column_name, table_device_column_short_name, DEVICE_COLUMN_COUNT,
          "devices" },
        { table_port_column_name, table_port_column_short_name, PORT_COLUMN_COUNT, "ports" },
        { table_module_column_name, table_module_column_short_name, MODULE_COLUMN_COUNT,
          "modules" },
    };
    for (const NamePair& pair : pairs)
    {
        for (int column = 0; column < pair.count; column++)
        {
            const char* shortened = pair.shortened(column);
            bool ok = shortened != nullptr && shortened[0] != '\0' &&
                      strlen(shortened) <= strlen(pair.full(column));
            for (int other = 0; ok && other < column; other++)
            {
                ok = strcmp(shortened, pair.shortened(other)) != 0;
            }
            if (!ok)
            {
                printf("  %s column %d: short name \"%s\" for \"%s\"\n", pair.table, column,
                       shortened ? shortened : "(null)", pair.full(column));
            }
            check(ok, "short column name present, shorter, unique");
        }
    }
}

// The POINT Guard fault causes decode as 1734-UM013 Tables 25-29 list them.
static void test_details_text()
{
    check(std::string(details_safety_kind("1734-IB8S")) == "Safety input",
          "IB8S is a safety input");
    check(std::string(details_safety_kind("1734-OB8S")) == "Safety output",
          "OB8S is a safety output");
    check(details_safety_kind("1734-IB8/C")[0] == 0, "a standard IB8 isn't a safety module");
    check(details_fault_text("1734-IB8S", false, 4) == "Discrepancy error",
          "IB8S input code 4");
    check(details_fault_text("1734-IB8S", true, 2) == "Overload detected",
          "IB8S test output code 2");
    check(details_fault_text("1734-OB8S", false, 3) == "Short circuit detected",
          "OB8S code 3");
    check(details_fault_text("1734-OB8S", false, 9) == "Short circuit detected at safety output",
          "OB8S code 9");
    check(details_fault_text("1734-OB8S", false, 6) == "Code 6", "OB8S unused code 6");
    check(details_fault_text("1734-IE4S", false, 1) == "No error", "IE4S code 1 is no error");
    check(details_fault_text("1734-IE4S", false, 105).find("Module fault 105") == 0,
          "IE4S module fault");

    DeviceReport rack;
    ModuleSlot safety;
    safety.identity.valid = true;
    safety.identity.vendor = 1;
    safety.identity.product_name = "A-B 1734-OB8S 8 Out";
    check(!details_has_product_data(rack), "an empty rack has no product data");
    rack.modules.push_back(safety);
    check(details_has_product_data(rack), "a rack with a safety module has product data");
}

static void check_order(const char* table, int column, bool descending, const std::string& order,
                        const char* expected)
{
    if (order == expected)
    {
        return;
    }
    failures++;
    log_error("FAILED: %s sort column %d %s: got %s, expected %s", table, column,
              descending ? "descending" : "ascending", order.c_str(), expected);
}

// Rank 0, 1 or 2: the smallest, middle or largest value in every column.
static void fill_sort_device(DeviceReport& report, int rank)
{
    const char* names[] = { "alpha", "Bravo", "charlie" };
    const char* ips[] = { "10.0.0.9", "10.0.0.10", "10.0.1.2" };
    const ProbeResult results[] = { ProbeResult::OK, ProbeResult::PARTIAL,
                                    ProbeResult::NO_ANSWER };
    const char* products[] = { "1734-AENTR/C", "ACS880", "guardLogix 5580" };
    const uint8_t majors[] = { 2, 6, 38 };
    const uint16_t statuses[] = { 0x0065, 0x0025, 0x0400 }; // fine, faulted, faulted (major)
    const uint32_t counters[] = { 5, 10, 200 };
    const uint32_t fcs[] = { 0, 9, 100 };
    const int bad_modules[] = { 0, 1, 2 };
    const uint32_t serials[] = { 0x10, 0x20, 0xF0000000 };
    const char* errors[] = { "a: no reply", "B: refused", "c: closed" };
    const char* resets[] = { "Cleared 2 ports", "not reset: no reply", "Refused: 0x08" };

    report.name = names[rank];
    report.ip = ips[rank];
    report.result = results[rank];
    report.error = errors[rank];
    report.counter_reset = resets[rank];
    report.identity.valid = true;
    report.identity.product_name = products[rank];
    report.identity.revision_major = majors[rank];
    report.identity.revision_minor = 1;
    report.identity.status = statuses[rank];
    report.identity.serial = serials[rank];
    report.dlr.topology = { true, (uint32_t)rank };
    report.dlr.network_status = { true, (uint32_t)rank };
    report.dlr.has_supervisor = true;
    report.dlr.supervisor_ip = 0x0A000001u + (uint32_t)rank;
    for (ReadValue& counter : report.connections)
    {
        counter = { true, counters[rank] };
    }
    report.web_io_connections = { true, counters[rank] };

    EthernetPort port;
    port.has_media_counters = true;
    port.media_counters[(int)MediaCounter::FCS_ERRORS] = fcs[rank];
    report.ports.push_back(port);

    ModuleSlot good;
    good.identity.valid = true;
    good.identity.status = 0x0065;
    report.modules.push_back(good);
    for (int i = 0; i < rank; i++)
    {
        good.identity.vendor = 1;
        good.identity.device_type = 7;
        report.modules.push_back(good);
        good.identity.device_type = 35;
        report.modules.push_back(good);
    }
    for (int i = 0; i < bad_modules[rank]; i++)
    {
        report.modules.push_back(ModuleSlot()); // didn't answer
    }
}

static int run_read(int count, char** arguments)
{
    ProbeSettings settings;
    for (int i = 3; i < count; i++)
    {
        if (strcmp(arguments[i], "--trace") == 0)
        {
            settings.trace = true;
        }
        else if (strcmp(arguments[i], "--slots") == 0 && i + 1 < count)
        {
            settings.slots = atoi(arguments[i + 1]);
            i++;
        }
        else if (strcmp(arguments[i], "--no-modules") == 0)
        {
            settings.read_modules = false;
        }
    }
    DeviceReport report;
    probe_device("", arguments[2], settings, report);
    print_report(report);
    if (details_has_product_data(report))
    {
        DeviceDetails details;
        details_read(report, settings, details);
        log_output("   safety points (%d ms)%s%s", details.read_ms,
                   details.error.empty() ? "" : ": ", details.error.c_str());
        for (const SafetyModuleDetails& module : details.safety_modules)
        {
            for (const PointFault& fault : module.points)
            {
                if (!fault.valid || fault.code != 0)
                {
                    log_output("   slot %2d %s %s %d: %s", module.slot, module.product.c_str(),
                               fault.test_output ? "test output" : "Pt", fault.point,
                               fault.text.c_str());
                }
            }
        }
    }
    return report.result == ProbeResult::NO_ANSWER ? 1 : 0;
}

static int run_live(const char* devices_path, const char* out_folder)
{
    DeviceList list;
    std::vector<std::string> errors;
    if (!scan_load_devices(devices_path, list, errors))
    {
        log_error("can't read %s", devices_path);
        return 1;
    }
    for (const std::string& error : errors)
    {
        log_warning("%s", error.c_str());
    }

    // Progress messages need a window; a console run just watches the count.
    HWND message_window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                          nullptr, nullptr);
    Scan* scan = new Scan();
    scan_start(*scan, list, message_window, WM_APP);
    while (!scan_check_finished(*scan))
    {
        Sleep(LIVE_POLL_MS);
    }
    for (const DeviceReport& report : scan->reports)
    {
        print_report(report);
    }

    std::string folder;
    std::string out = out_folder;
    if (!out.empty() && out.back() != '\\')
    {
        out += '\\';
    }
    bool saved = report_save(out, scan->started_time, scan->reports, folder);
    log_output("saved to %s", folder.c_str());
    delete scan;
    DestroyWindow(message_window);
    return saved ? 0 : 1;
}

static int run_find(const char* range)
{
    std::vector<std::string> addresses;
    std::string error;
    if (!scan_expand_range(range, addresses, error))
    {
        log_error("%s", error.c_str());
        return 1;
    }
    std::vector<EnipIdentity> found;
    if (!enip_list_identity(addresses, FIND_WAIT_MS, found))
    {
        return 1;
    }
    for (const EnipIdentity& identity : found)
    {
        log_output("%-15s %-32s rev %u.%03u serial %08X", identity.ip.c_str(),
                   identity.product_name.c_str(), identity.revision_major,
                   identity.revision_minor, identity.serial);
    }
    log_output("%d of %d answered", (int)found.size(), (int)addresses.size());
    return 0;
}

static int run_web(const char* host, const char* out_folder)
{
    std::string folder = out_folder;
    if (!folder.empty() && folder.back() != '\\')
    {
        folder += '\\';
    }
    WebResult result;
    result.ip = host;
    std::string known_path;
    volatile LONG stop = 0;
    web_scan_read(result, "", "", folder, known_path, &stop);
    if (result.outcome == WebOutcome::LOGIN_NEEDED)
    {
        std::string user;
        std::string password;
        log_output("the adapter asks for a login");
        if (!ask_line("user name: ", false, user) ||
            !ask_line("password (not shown): ", true, password) || user.empty())
        {
            log_error("no login given");
            return 1;
        }
        web_scan_read(result, user, password, folder, known_path, &stop);
        SecureZeroMemory(password.data(), password.size());
    }

    const WebConnections& found = result.connections;
    log_output("%s: %s %s", host, web_outcome_text(result.outcome), result.error.c_str());
    log_output("I/O connections: %s in use, limit %s, max observed %s",
               value_text(found.io_current).c_str(), value_text(found.io_limit).c_str(),
               value_text(found.io_max).c_str());
    log_output("message connections: %s in use, limit %s, max observed %s",
               value_text(found.message_current).c_str(), value_text(found.message_limit).c_str(),
               value_text(found.message_max).c_str());
    log_output("uptime %s, CPU %s", found.uptime.c_str(), found.cpu.c_str());
    log_output("pages saved to %s", folder.c_str());
    return result.outcome == WebOutcome::OK ? 0 : 1;
}

// Asks on the console and reads one line; hidden turns the echo off. Reads a pipe too.
static bool ask_line(const char* question, bool hidden, std::string& answer)
{
    log_output("%s", question);
    fflush(stdout);
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    answer.clear();
    if (!GetConsoleMode(input, &mode))
    {
        char letter = 0;
        DWORD received = 0;
        while (ReadFile(input, &letter, 1, &received, nullptr) && received == 1 && letter != '\n')
        {
            answer += letter;
        }
    }
    else
    {
        if (hidden && !SetConsoleMode(input, mode & ~(DWORD)ENABLE_ECHO_INPUT))
        {
            log_error("can't hide the password; not asking for it");
            return false;
        }
        std::vector<wchar_t> line(CONSOLE_LINE_SIZE + 1);
        DWORD received = 0;
        bool ok = ReadConsoleW(input, line.data(), CONSOLE_LINE_SIZE, &received, nullptr);
        SetConsoleMode(input, mode);
        line[received] = 0;
        ok = ok && utf8_from_wide(line.data(), answer);
        SecureZeroMemory(line.data(), line.size() * sizeof(wchar_t));
        if (!ok)
        {
            return false;
        }
    }
    while (!answer.empty() && (answer.back() == '\r' || answer.back() == '\n'))
    {
        answer.pop_back();
    }
    return true;
}

static std::string value_text(const ReadValue& value)
{
    return value.valid ? std::to_string(value.value) : "?";
}

static void test_web_links()
{
    std::string path;
    check(web_resolve("diag.htm", "10.1.1.20", "/a/home.htm", path) && path == "/a/diag.htm",
          "relative link");
    check(web_resolve("../x.asp?n=I/O Conn#top", "10.1.1.20", "/a/home.htm", path) &&
              path == "/x.asp?n=I/O%20Conn",
          "parent folder, query, space and fragment");
    check(web_resolve("http://10.1.1.20/y.htm", "10.1.1.20", "/", path) && path == "/y.htm",
          "full address of the same host");
    check(!web_resolve("http://10.1.1.200/y.htm", "10.1.1.20", "/", path), "another host");
    check(!web_resolve("http://www.ab.com/", "10.1.1.20", "/", path), "vendor site");
    check(!web_resolve("//10.1.1.9/y.htm", "10.1.1.20", "/", path), "host without scheme");
    check(!web_resolve("javascript:go()", "10.1.1.20", "/", path), "script link");
    check(!web_resolve("logo.gif", "10.1.1.20", "/", path), "image");

    std::vector<WebLink> links;
    web_find_links("<frame src=menu.htm><a HREF='p1.htm'><b>Diagnostic</b> Overview</a>"
                   "<a href=\"p2.htm\">Configuration</a><script>add(\"p3.asp\",'x')</script>",
                   "10.1.1.20", "/", links);
    check(links.size() == 4, "links found");
    if (links.size() == 4)
    {
        check(links[0].path == "/menu.htm" && web_link_is_safe(links[0]), "frame link");
        check(links[1].text == "Diagnostic Overview" && web_link_is_safe(links[1]), "link text");
        check(!web_link_is_safe(links[2]), "Configuration by its text is not opened");
        check(links[3].path == "/p3.asp", "page named in a script");
    }
    check(!web_link_is_safe({ .path = "/ResetModule", .text = "" }), "reset is not opened");
    check(!web_link_is_safe({ .path = "/%72eset", .text = "" }), "escaped word is not opened");
}

static void test_web_connections()
{
    WebConnections found;
    check(web_parse_connections("<script>var a='Current CIP I/O Connections 99';</script>"
                                "<tr><td>Current CIP I/O Connections</td><td>&nbsp;12</td></tr>"
                                "<tr><td>CIP I/O Connection Limit:</td><td>20</td></tr>"
                                "<tr><td>Max I/O\n Connections Observed: 14</td></tr>"
                                "<tr><td>Current CIP MSG Connections</td><td></td></tr>",
                                found),
          "connections found");
    check(found.io_current.valid && found.io_current.value == 12, "current from the next cell");
    check(found.io_limit.valid && found.io_limit.value == 20, "limit after a colon");
    check(found.io_max.valid && found.io_max.value == 14, "max in the same cell");
    check(!found.message_current.valid, "an empty cell is not a value");
    check(!web_parse_connections("<p>Home</p>", found), "page without connections");

    // The layout of a real 1734-AENTR's ModuleDiags.html.
    check(web_parse_connections("<tr><td width=\"250\">CPU\nUtilization</td><td id=\"cpu\"><div>"
                                "2.1%</div></td></tr><tr><td>Module Uptime</td><td>"
                                "<div id=\"uptime\">\n03h:41m:38s</div></td></tr>"
                                "<tr><td>Current CIP I/O Connections</td><td>\n<div id=\"ioconn\">"
                                "3</div></td></tr>",
                                found) &&
              found.io_current.value == 3 && found.uptime == "03h:41m:38s" && found.cpu == "2.1%",
          "uptime, CPU and connections in divs");
    check(!web_parse_connections("<td>Current CIP I/O Connections</td><td><div id=\"ioconn\">"
                                 "</div></td><td>CIP I/O Connection Limit</td>",
                                 found),
          "values a script fills in later aren't there");
    check(web_login_lines("a\nb\nc\nd\nx.send(user)\ne\nf\ng\n") ==
              "3: c\n4: d\n5: x.send(user)\n6: e\n7: f\n",
          "login lines with their neighbours");

    WebResult result;
    result.name = "RACK, A";
    result.ip = "10.1.1.20";
    result.outcome = WebOutcome::OK;
    result.connections.io_current = { true, 12 };
    result.connections.io_limit = { true, 20 };
    result.connections.cpu = "2.1%";
    check(web_scan_csv({ result }).find("10.1.1.20,\"RACK, A\",12,20,60%,2.1%,,,,,,OK\r\n") !=
              std::string::npos,
          "web CSV row");

    check(web_password_fields("<input type=password><INPUT TYPE='password'>") == 2,
          "password change page");
    check(web_password_fields("<input type=text name=password>") == 0, "no password field");
}

static void print_report(const DeviceReport& report)
{
    log_output("== %s %s: %s (%d ms, %d requests, %d failed)", report.ip.c_str(),
               report.name.c_str(), probe_result_text(report.result), report.read_ms,
               report.requests, report.failed_requests);
    if (!report.error.empty())
    {
        log_output("   first error: %s", report.error.c_str());
    }
    const Identity& identity = report.identity;
    if (identity.valid)
    {
        log_output("   %s rev %u.%03u serial %08X vendor %u product %u", identity.product_name.c_str(),
                   identity.revision_major, identity.revision_minor, identity.serial,
                   identity.vendor, identity.product_code);
        log_output("   status 0x%04X: %s", identity.status,
                   probe_identity_status_text(identity.status).c_str());
    }
    const DlrState& dlr = report.dlr;
    if (dlr.topology.valid)
    {
        log_output("   ring: %s, %s, %s, supervisor %s %s, faults %s",
                   probe_dlr_topology_text(dlr.topology.value),
                   dlr.network_status.valid ? probe_dlr_status_text(dlr.network_status.value) : "?",
                   dlr.supervisor_status.valid ? probe_dlr_role_text(dlr.supervisor_status.value)
                                               : "?",
                   dlr.has_supervisor ? enip_ip_text(dlr.supervisor_ip).c_str() : "?",
                   dlr.has_supervisor ? probe_mac_text(dlr.supervisor_mac).c_str() : "",
                   dlr.ring_faults.valid ? std::to_string(dlr.ring_faults.value).c_str() : "-");
    }
    std::string connections = "   connections:";
    for (int i = 0; i < CONNECTION_COUNTER_COUNT; i++)
    {
        if (report.connections[i].valid)
        {
            connections += std::string(" ") + probe_connection_counter_name(i) + " " +
                           std::to_string(report.connections[i].value) + ",";
        }
    }
    if (report.cpu.valid)
    {
        connections += " CPU raw " + std::to_string(report.cpu.value);
    }
    log_output("%s", connections.c_str());
    for (const EthernetPort& port : report.ports)
    {
        std::string line = "   port " + std::to_string(port.instance) + " " + port.label + ": " +
                           probe_link_text(port) + ", errors " +
                           std::to_string(probe_port_error_total(port));
        if (port.has_media_counters)
        {
            line += ", FCS " +
                    std::to_string(port.media_counters[(int)MediaCounter::FCS_ERRORS]) +
                    ", align " +
                    std::to_string(port.media_counters[(int)MediaCounter::ALIGNMENT_ERRORS]);
        }
        if (port.has_interface_counters)
        {
            line += ", in unicast " +
                    std::to_string(port.interface_counters[(int)InterfaceCounter::IN_UNICAST]);
        }
        log_output("%s", line.c_str());
    }
    for (const ModuleSlot& module : report.modules)
    {
        if (module.identity.valid)
        {
            log_output("   slot %2d: %s rev %u.%03u, %s", module.slot,
                       module.identity.product_name.c_str(), module.identity.revision_major,
                       module.identity.revision_minor,
                       probe_identity_status_text(module.identity.status).c_str());
        }
        else
        {
            log_output("   slot %2d: no answer: %s", module.slot, module.error.c_str());
        }
    }
}

// ---- Fuzzing ----

static uint32_t fuzz_state = 1;

static uint32_t fuzz_next()
{
    // xorshift32
    fuzz_state ^= fuzz_state << 13;
    fuzz_state ^= fuzz_state >> 17;
    fuzz_state ^= fuzz_state << 5;
    return fuzz_state;
}

static uint32_t fuzz_below(uint32_t limit)
{
    return limit == 0 ? 0 : fuzz_next() % limit;
}

// Random bytes, or a good template with a few bytes changed, cut short or lengthened.
static void fuzz_bytes(const std::vector<uint8_t>& good, std::vector<uint8_t>& out)
{
    out = good;
    switch (fuzz_below(4))
    {
        case 0:
        {
            out.resize(fuzz_below(700));
            for (uint8_t& byte : out)
            {
                byte = (uint8_t)fuzz_next();
            }
            break;
        }
        case 1:
        {
            for (uint32_t i = 0, n = 1 + fuzz_below(4); i < n && !out.empty(); i++)
            {
                out[fuzz_below((uint32_t)out.size())] = (uint8_t)fuzz_next();
            }
            break;
        }
        case 2:
            out.resize(fuzz_below((uint32_t)out.size() + 1));
            break;
        default:
        {
            for (uint32_t i = 0, n = fuzz_below(64); i < n; i++)
            {
                out.push_back((uint8_t)fuzz_next());
            }
            // and a length field set to its largest
            if (out.size() >= 6)
            {
                size_t at = fuzz_below((uint32_t)out.size() - 1);
                out[at] = 0xFF;
                out[at + 1] = 0xFF;
            }
            break;
        }
    }
}

static void fuzz_text(std::string& out)
{
    static const char* const PIECES[] = {
        "[device]", "[settings]", "name", "ip", "=", "slots", "timeout_ms", "threads", "\n",
        "\r\n", " ", ";", "#", "10.1.1.", "255", "-", "/", "0", "99999999999", ".", "\xEF\xBB\xBF",
        "\xFF", "find_range", "read_modules", "yes", "127.0.0.1", "/20", "/32", "-254", "\t",
    };
    out.clear();
    for (uint32_t i = 0, n = fuzz_below(40); i < n; i++)
    {
        if (fuzz_below(5) == 0)
        {
            out.push_back((char)fuzz_next());
        }
        else
        {
            out += PIECES[fuzz_below((uint32_t)(sizeof(PIECES) / sizeof(PIECES[0])))];
        }
    }
}

static int run_fuzz(int iterations, uint32_t seed)
{
    fuzz_state = seed == 0 ? 1 : seed;
    // Good templates to corrupt: a CIP reply with data, an RR payload, a ListIdentity reply.
    std::vector<uint8_t> cip_good = { 0x81, 0x00, 0x00, 0x00, 0x01, 0x00, 0x0C, 0x00, 0xC4, 0x00,
                                      0x07, 0x0E, 0x65, 0x00, 0x02, 0xEE, 0xFF, 0xC0, 0x05, 'A',
                                      'E',  'N',  'T',  'R' };
    std::vector<uint8_t> rr_good;
    enip_build_rr_payload(cip_good, 2, rr_good);
    std::vector<uint8_t> identity_good;
    {
        std::vector<uint8_t> item;
        cip_put_u16(item, 1);
        item.resize(item.size() + 16, 0);
        cip_put_u16(item, 1);
        cip_put_u16(item, 12);
        cip_put_u16(item, 196);
        item.push_back(7);
        item.push_back(14);
        cip_put_u16(item, 0x0065);
        cip_put_u32(item, 0xC0FFEE01);
        item.push_back(5);
        item.insert(item.end(), { 'A', 'E', 'N', 'T', 'R' });
        item.push_back(3);
        cip_put_u16(identity_good, 1);
        cip_put_u16(identity_good, 0x000C);
        cip_put_u16(identity_good, (uint16_t)item.size());
        identity_good.insert(identity_good.end(), item.begin(), item.end());
    }

    ULONGLONG started = GetTickCount64();
    uint64_t parsed = 0;
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> found;
    std::string text;
    for (int i = 0; i < iterations; i++)
    {
        fuzz_bytes(cip_good, bytes);
        CipReply reply;
        if (cip_parse_reply(bytes.data(), bytes.size(), reply))
        {
            parsed++;
            cip_status_text(reply);
            CipReader reader = cip_reader(reply.data);
            while (reader.ok)
            {
                switch (fuzz_below(6))
                {
                    case 0: cip_read_u8(reader); break;
                    case 1: cip_read_u16(reader); break;
                    case 2: cip_read_u32(reader); break;
                    case 3: cip_read_u64(reader); break;
                    case 4: cip_read_short_string(reader); break;
                    default: cip_read_string(reader); break;
                }
            }
        }
        cip_general_status_name((uint8_t)fuzz_next());
        cip_extended_status_name((uint16_t)fuzz_next());

        fuzz_bytes(rr_good, bytes);
        parsed += enip_parse_rr_payload(bytes.data(), bytes.size(), found) ? 1 : 0;

        fuzz_bytes(identity_good, bytes);
        EnipIdentity identity;
        parsed += enip_parse_list_identity(bytes.data(), bytes.size(), identity) ? 1 : 0;
        if (bytes.size() >= 24)
        {
            enip_parse_header(bytes.data());
        }

        fuzz_text(text);
        std::vector<WebLink> links;
        web_find_links(text, "10.1.1.20", "/a/b", links);
        WebConnections web_found;
        web_parse_connections(text, web_found);
        web_password_fields(text);
        web_login_lines(text);
        IniFile ini;
        std::vector<int> bad_lines;
        ini_parse(text, ini, bad_lines);
        std::vector<std::string> addresses;
        std::string error;
        scan_expand_range(text, addresses, error);
        uint32_t address = 0;
        enip_parse_ip(text, address);
        details_fault_text(fuzz_below(2) ? "1734-IB8S" : text, fuzz_below(2) == 0,
                           (int)fuzz_next());
    }
    log_output("fuzz: %d rounds (seed %u), %llu inputs parsed as valid, %llu ms, no crash",
               iterations, seed, (unsigned long long)parsed,
               (unsigned long long)(GetTickCount64() - started));
    return failures == 0 ? 0 : 1;
}
