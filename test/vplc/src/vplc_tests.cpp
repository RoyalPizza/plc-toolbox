// Tests of the library's virtual PLC. Exit code 1 if any check failed.
//
//     vplc-tests.exe [fuzz rounds] [seed]
//
// The first half sends it packets made here by hand, good and bad. The second starts this program
// again with "serve" and reads six virtual PLCs with the library's own Allen-Bradley driver.

#include "abcip.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"
#include "protocol.hpp"
#include "vplc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

constexpr const char* RAW_ADDRESS = "127.0.0.50";
constexpr int PLC_COUNT = 6;
constexpr int SERVE_SECONDS = 50;
constexpr int MANY_TAGS = 30000;
constexpr int ARRAY_LENGTH = 5000;
constexpr int DEFAULT_ROUNDS = 100000;
constexpr int QUIET_TICKS = 300; // about that many ms: nothing is coming
constexpr int SMOOTH_TICK_MS = 50;

typedef std::vector<unsigned char> Bytes;

static int checks = 0;
static int failures = 0;
static Vplc* vplc;
static unsigned session = 0;
static unsigned connection_id = 0;
static char names[1024][MAX_NAME];
static unsigned char types[1024];

static int serve();
static void check(bool ok, const char* what);
static void put(Bytes& out, unsigned value, int size);
static unsigned get(const Bytes& in, size_t at, int size);
static Bytes frame(unsigned command, unsigned session_id, const Bytes& data);
static Bytes connected_data(const Bytes& request);
static Bytes tag_request(unsigned service, const char* name, const Bytes& data);
static Bytes open_request(unsigned serial, unsigned interval_us, unsigned size, unsigned slot);
static int connect_client();
static bool ask(int sock, const Bytes& packet, Bytes& reply);
static Bytes ask_unconnected(int sock, const Bytes& request);
static Bytes ask_connected(int sock, const Bytes& request);
static int start_session(unsigned serial);
static Value dint(int number);
static Bytes words(unsigned first, int first_size, unsigned second, int second_size);
static void test_tags_from_code();
static void test_session();
static void test_reads_and_writes();
static void test_connections();
static void test_slow_reader();
static void test_hostile(int rounds, unsigned seed);
static Bytes instance_path(unsigned service, unsigned object_class, unsigned instance,
                           const Bytes& more, const Bytes& data);
static Bytes ask_fragments(int sock, const Bytes& request, size_t offset_at, int header);
static bool is_bytes(const Bytes& answer, size_t at, const Bytes& expected);
static unsigned find_instance(int sock, const char* name, unsigned* type);
static Bytes ask_markers(int sock);
static void test_layout();
static void test_templates();
static void test_structure_access();
static void test_instances();
static void test_markers_and_mode();
static void test_download();
static void test_speed();
static void test_six();
static void test_discovery();

int main(int argc, char** argv)
{
    if (argc > 1 && strcmp(argv[1], "serve") == 0)
    {
        return serve();
    }
    int rounds = argc > 1 ? atoi(argv[1]) : DEFAULT_ROUNDS;
    unsigned seed = argc > 2 ? (unsigned)atoi(argv[2]) : 1;

    vplc = vplc_create();
    test_tags_from_code();
    check(vplc_listen(vplc, RAW_ADDRESS) == 0, "listen");
    check(vplc_listen(vplc, RAW_ADDRESS) < 0, "listening twice is refused");
    Vplc* second = vplc_create();
    check(vplc_listen(second, RAW_ADDRESS) < 0, "a taken address is refused");
    vplc_destroy(second);

    test_session();
    test_reads_and_writes();
    test_connections();
    test_slow_reader();
    test_layout();
    test_templates();
    test_structure_access();
    test_instances();
    test_markers_and_mode();
    test_download();
    test_hostile(rounds, seed);
    vplc_destroy(vplc);
    test_speed();

    wchar_t path[MAX_PATH_CHARS];
    GetModuleFileNameW(nullptr, path, MAX_PATH_CHARS);
    std::wstring command = L"\"" + std::wstring(path) + L"\" serve";
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    bool started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                  nullptr, &startup, &process) != 0;
    check(started, "start the six PLCs");
    if (started)
    {
        Sleep(700);
        test_six();
        test_discovery();
        TerminateProcess(process.hProcess, 0);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }

    log_output("%d checks, %d failed", checks, failures);
    return failures > 0 ? 1 : 0;
}

// Six PLCs in one loop, each with its own numbers and its own ladder.
static int serve()
{
    Vplc* plcs[PLC_COUNT];
    int counters[PLC_COUNT];
    int clears[PLC_COUNT];
    for (int i = 0; i < PLC_COUNT; i++)
    {
        plcs[i] = vplc_create();
        vplc_set(plcs[i], vplc_add_tag(plcs[i], "Me", TAG_DINT, 1), 0, dint(i + 1));
        counters[i] = vplc_add_tag(plcs[i], "Counter", TAG_DINT, 1);
        clears[i] = vplc_add_tag(plcs[i], "Station.Clear", TAG_BOOL, 1);
        vplc_add_tag(plcs[i], "Station.Number", TAG_DINT, 1);
        int real = vplc_add_tag(plcs[i], "Program:Main.Speed", TAG_REAL, 1);
        Value value = {};
        value.f = 2.5f;
        vplc_set(plcs[i], real, 0, value);
        vplc_set_read_only(plcs[i], vplc_add_tag(plcs[i], "Locked", TAG_INT, 1), true);
        int array = vplc_add_tag(plcs[i], "Numbers", TAG_DINT, ARRAY_LENGTH);
        for (int k = 0; k < ARRAY_LENGTH; k++)
        {
            vplc_set(plcs[i], array, k, dint(k));
        }
        for (int k = 0; i == 0 && k < MANY_TAGS; k++)
        {
            char name[32];
            snprintf(name, sizeof(name), "Many_%d", k);
            vplc_set(plcs[i], vplc_add_tag(plcs[i], name, TAG_DINT, 1), 0, dint(k));
        }
        char address[32];
        snprintf(address, sizeof(address), "127.0.0.%d", 41 + i);
        if (vplc_listen(plcs[i], address) < 0)
        {
            log_error("%s", plc_last_error());
            return 1;
        }
    }
    vplc_set_refuse_large_open(plcs[1], true);

    int64_t end = plc_monotonic_ms() + SERVE_SECONDS * 1000;
    while (plc_monotonic_ms() < end)
    {
        for (int i = 0; i < PLC_COUNT; i++)
        {
            vplc_tick(plcs[i]);
            vplc_set(plcs[i], counters[i], 0, dint(vplc_get(plcs[i], counters[i], 0).i + 1));
            if (vplc_get(plcs[i], clears[i], 0).i != 0)
            {
                vplc_set(plcs[i], clears[i], 0, Value{});
            }
        }
        SwitchToThread();
    }
    return 0;
}

static void check(bool ok, const char* what)
{
    checks++;
    if (!ok)
    {
        failures++;
        log_error("FAILED: %s (last error: %s)", what, plc_last_error());
    }
}

static Value dint(int number)
{
    Value value = {};
    value.type = TAG_DINT;
    value.good = 1;
    value.i = number;
    return value;
}

// ---------------------------------------------------------------------------
//  Packets by hand.
// ---------------------------------------------------------------------------

static void put(Bytes& out, unsigned value, int size)
{
    for (int i = 0; i < size; i++)
    {
        out.push_back((unsigned char)(value >> (8 * i)));
    }
}

static unsigned get(const Bytes& in, size_t at, int size)
{
    unsigned value = 0;
    for (int i = 0; i < size; i++)
    {
        value |= at + (size_t)i < in.size() ? (unsigned)in[at + (size_t)i] << (8 * i) : 0;
    }
    return value;
}

static Bytes words(unsigned first, int first_size, unsigned second, int second_size)
{
    Bytes out;
    put(out, first, first_size);
    put(out, second, second_size);
    return out;
}

static Bytes frame(unsigned command, unsigned session_id, const Bytes& data)
{
    Bytes out;
    put(out, command, 2);
    put(out, (unsigned)data.size(), 2);
    put(out, session_id, 4);
    put(out, 0, 4);
    put(out, 0x11223344, 4);
    put(out, 0x55667788, 4);
    put(out, 0, 4);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

static Bytes connected_data(const Bytes& request)
{
    Bytes out;
    put(out, 0, 4);
    put(out, 0, 2);
    put(out, 2, 2);
    put(out, 0xA1, 2);
    put(out, 4, 2);
    put(out, connection_id, 4);
    put(out, 0xB1, 2);
    put(out, (unsigned)request.size() + 2, 2);
    put(out, 7, 2);
    out.insert(out.end(), request.begin(), request.end());
    return out;
}

static Bytes tag_request(unsigned service, const char* name, const Bytes& data)
{
    unsigned char path[1100];
    int len = abcip_build_tag_path(name, path, (int)sizeof(path));
    Bytes out;
    put(out, service, 1);
    put(out, (unsigned)len / 2, 1);
    out.insert(out.end(), path, path + len);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

static Bytes open_request(unsigned serial, unsigned interval_us, unsigned size, unsigned slot)
{
    Bytes out = { 0x54, 2, 0x20, 0x06, 0x24, 0x01, 6, 157 };
    put(out, 0, 4);
    put(out, 0x50000000 + serial, 4);
    put(out, serial, 2);
    put(out, 0x0F1C, 2);
    put(out, 99, 4);
    put(out, 0, 4); // the shortest timeout: 4 intervals
    put(out, interval_us, 4);
    put(out, 0x4200 | size, 2);
    put(out, interval_us, 4);
    put(out, 0x4200 | size, 2);
    put(out, 0xA3, 1);
    put(out, 3, 1);
    put(out, 0x01, 1);
    put(out, slot, 1);
    put(out, 0x01240220, 4);
    return out;
}

static int connect_client()
{
    int sock = net_connect_begin(RAW_ADDRESS, 44818);
    while (net_connect_poll(sock) == 0)
    {
        vplc_tick(vplc);
    }
    vplc_tick(vplc);
    return sock;
}

// Sends and ticks until a whole frame is back. False if none comes, or it hangs up.
static bool ask(int sock, const Bytes& packet, Bytes& reply)
{
    reply.clear();
    net_send(sock, packet.data(), (int)packet.size());
    for (int i = 0; i < QUIET_TICKS; i++)
    {
        vplc_tick(vplc);
        unsigned char chunk[8192];
        int got = net_recv(sock, chunk, (int)sizeof(chunk));
        if (got < 0)
        {
            return false;
        }
        reply.insert(reply.end(), chunk, chunk + got);
        if (reply.size() >= 24 && reply.size() >= 24 + get(reply, 2, 2))
        {
            return true;
        }
        if (got == 0 && i > 20)
        {
            net_sleep(1);
        }
    }
    return false;
}

// Both return the CIP answer alone, empty when there was none.
static Bytes ask_unconnected(int sock, const Bytes& request)
{
    Bytes data;
    put(data, 0, 4);
    put(data, 5, 2);
    put(data, 2, 2);
    put(data, 0, 4);
    put(data, 0xB2, 2);
    put(data, (unsigned)request.size(), 2);
    data.insert(data.end(), request.begin(), request.end());
    Bytes reply;
    if (!ask(sock, frame(0x6F, session, data), reply) || reply.size() < 40)
    {
        return Bytes();
    }
    return Bytes(reply.begin() + 40, reply.end());
}

static Bytes ask_connected(int sock, const Bytes& request)
{
    Bytes reply;
    if (!ask(sock, frame(0x70, session, connected_data(request)), reply) || reply.size() < 46)
    {
        return Bytes();
    }
    return Bytes(reply.begin() + 46, reply.end());
}

// A client with a session and a 500-byte connection.
static int start_session(unsigned serial)
{
    int sock = connect_client();
    Bytes reply;
    ask(sock, frame(0x65, 0, words(1, 2, 0, 2)), reply);
    session = get(reply, 4, 4);
    Bytes opened = ask_unconnected(sock, open_request(serial, 1000000, 500, 0));
    connection_id = get(opened, 4, 4);
    return sock;
}

// ---------------------------------------------------------------------------
//  The tests.
// ---------------------------------------------------------------------------

static void test_tags_from_code()
{
    check(vplc_add_tag(vplc, "Counter", TAG_DINT, 1) == 0, "add a tag");
    check(vplc_add_tag(vplc, "COUNTER", TAG_DINT, 1) < 0, "the same name in capitals is refused");
    check(vplc_add_tag(vplc, "Flags", TAG_BOOL, 32) < 0, "an array of BOOL is refused");
    check(vplc_add_tag(vplc, "", TAG_DINT, 1) < 0, "an empty name is refused");
    check(vplc_add_tag(vplc, "A..B", TAG_DINT, 1) < 0, "an empty component is refused");
    check(vplc_add_tag(vplc, "Has space", TAG_DINT, 1) < 0, "a space is refused");
    check(vplc_add_tag(vplc, "None", TAG_DINT, 0) < 0, "no elements is refused");
    check(vplc_add_tag(vplc, "Numbers", TAG_INT, 1000) == 1, "add an array");
    check(vplc_add_tag(vplc, "Line[2].Run", TAG_BOOL, 1) == 2, "add a member of an array");
    check(vplc_add_tag(vplc, "Speed", TAG_REAL, 1) == 3, "add a real");
    for (int i = 0; i < 1000; i++)
    {
        vplc_set(vplc, 1, i, dint(i - 500));
    }
    vplc_set(vplc, 1, 0, dint(40000));
    check(vplc_get(vplc, 1, 0).i == 40000 - 65536, "an INT holds 16 bits");
    vplc_set(vplc, 1, 1000, dint(5));
    vplc_set(vplc, 99, 0, dint(5));
    check(!vplc_get(vplc, 1, 1000).good && !vplc_get(vplc, -1, 0).good, "nothing there is bad");
}

static void test_session()
{
    int sock = connect_client();
    Bytes reply;
    check(ask(sock, frame(0x6F, 0, Bytes(20)), reply) && get(reply, 8, 4) == 0x64,
          "no session, no service");
    check(ask(sock, frame(0x65, 0, words(2, 2, 0, 2)), reply) && get(reply, 8, 4) == 0x69,
          "another protocol version is refused");
    check(ask(sock, frame(0x1234, 0, Bytes()), reply) && get(reply, 8, 4) == 1,
          "an unknown command is refused");
    check(ask(sock, frame(0x65, 0, words(1, 2, 0, 2)), reply) && get(reply, 4, 4) != 0 &&
              get(reply, 12, 4) == 0x11223344,
          "a session, with the sender's context back");
    check(ask(sock, frame(0x63, 0, Bytes()), reply) && get(reply, 26, 2) == 0x0C,
          "identity over TCP");
    check(vplc_client_count(vplc) == 1, "one client");
    check(!ask(sock, frame(0x66, get(reply, 4, 4), Bytes()), reply), "unregister hangs up");
    net_close(sock);
    vplc_tick(vplc);
    check(vplc_client_count(vplc) == 0, "and it is forgotten");

    vplc_set_silent(vplc, true);
    sock = connect_client();
    check(!ask(sock, frame(0x65, 0, words(1, 2, 0, 2)), reply) && vplc_client_count(vplc) == 1,
          "a silent PLC takes the client and says nothing");
    vplc_set_silent(vplc, false);
    net_close(sock);
}

static void test_reads_and_writes()
{
    int sock = start_session(1);
    Bytes answer = ask_connected(sock, tag_request(0x4C, "counter", words(1, 2, 0, 0)));
    check(answer.size() == 10 && answer[0] == 0xCC && answer[2] == 0 && get(answer, 4, 2) == 0xC4,
          "read, whatever the capitals");
    answer = ask_connected(sock, tag_request(0x4C, "Missing", words(1, 2, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x04, "a missing tag");
    answer = ask_connected(sock, tag_request(0x4C, "Numbers[1000]", words(1, 2, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x05, "a missing element");
    answer = ask_connected(sock, tag_request(0x4C, "Numbers[1,2]", words(1, 2, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x05, "a dimension too many");
    answer = ask_connected(sock, tag_request(0x4C, "Numbers[999]", words(2, 2, 0, 0)));
    check(answer.size() == 6 && answer[2] == 0xFF && get(answer, 4, 2) == 0x2105,
          "a count past the end");
    answer = ask_connected(sock, tag_request(0x4C, "Counter", words(1, 1, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x13, "half a count");

    // 498 bytes of room: 6 of header, 246 INTs.
    answer = ask_connected(sock, tag_request(0x4C, "Numbers[300]", words(700, 2, 0, 0)));
    check(answer.size() == 498 && answer[2] == 0x06 && (int16_t)get(answer, 6, 2) == -200,
          "a read that does not fit comes in part");
    int got = 0;
    bool right = true;
    for (int i = 0; i < 20 && got < 700; i++)
    {
        answer = ask_connected(
            sock, tag_request(0x52, "Numbers[300]", words(700, 2, (unsigned)got * 2, 4)));
        right = right && answer.size() > 6;
        for (size_t at = 6; at < answer.size(); at += 2, got++)
        {
            right = right && (int16_t)get(answer, at, 2) == got - 200;
        }
        right = right && answer[2] == (got < 700 ? 0x06 : 0x00);
    }
    check(right && got == 700, "and whole in fragments");
    answer = ask_connected(sock, tag_request(0x52, "Numbers", words(10, 2, 20, 4)));
    check(answer.size() == 6 && get(answer, 4, 2) == 0x2105, "a fragment past the end");

    Bytes data = words(0xC4, 2, 1, 2);
    put(data, 123456, 4);
    answer = ask_connected(sock, tag_request(0x4D, "Counter", data));
    check(answer.size() == 4 && answer[2] == 0 && vplc_get(vplc, 0, 0).i == 123456, "write");
    data.pop_back();
    answer = ask_connected(sock, tag_request(0x4D, "Counter", data));
    check(answer.size() == 4 && answer[2] == 0x13 && vplc_get(vplc, 0, 0).i == 123456,
          "a write cut short changes nothing");
    data = words(0xC3, 2, 1, 2);
    put(data, 1, 2);
    answer = ask_connected(sock, tag_request(0x4D, "Counter", data));
    check(answer.size() == 6 && get(answer, 4, 2) == 0x2107, "a write of the wrong type");
    vplc_set_read_only(vplc, 1, true);
    answer = ask_connected(sock, tag_request(0x4D, "Numbers[3]", data));
    check(answer.size() == 4 && answer[2] == 0x0F, "a read-only tag");
    vplc_set_read_only(vplc, 1, false);
    data = words(0xC3, 2, 2, 2);
    put(data, 11, 2);
    put(data, 22, 2);
    answer = ask_connected(sock, tag_request(0x4D, "Numbers[3]", data));
    check(vplc_get(vplc, 1, 3).i == 11 && vplc_get(vplc, 1, 4).i == 22, "two elements at once");
    data = words(0xC1, 2, 1, 2);
    put(data, 0xFF, 1);
    ask_connected(sock, tag_request(0x4D, "Line[2].Run", data));
    check(vplc_get(vplc, 2, 0).i == 1, "a BOOL in an array of structures");
    answer = ask_connected(sock, tag_request(0x4C, "Line[2].Run", words(1, 2, 0, 0)));
    check(answer.size() == 7 && answer[6] == 0xFF, "true is FF");

    // Two reads and one that fails, in one packet.
    Bytes parts[3] = { tag_request(0x4C, "Counter", words(1, 2, 0, 0)),
                       tag_request(0x4C, "Missing", words(1, 2, 0, 0)),
                       tag_request(0x4C, "Speed", words(1, 2, 0, 0)) };
    Bytes multiple = { 0x0A, 2, 0x20, 0x02, 0x24, 0x01, 3, 0 };
    unsigned at = 8;
    for (const Bytes& part : parts)
    {
        put(multiple, at, 2);
        at += (unsigned)part.size();
    }
    for (const Bytes& part : parts)
    {
        multiple.insert(multiple.end(), part.begin(), part.end());
    }
    answer = ask_connected(sock, multiple);
    check(answer.size() == 4 + 8 + 10 + 4 + 10 && answer[2] == 0x1E && get(answer, 4, 2) == 3 &&
              answer[get(answer, 8, 2) + 4 + 2] == 0x04,
          "several services in one packet, one of them failing");
    multiple[8] = 200;
    answer = ask_connected(sock, multiple);
    check(answer.size() == 4 && answer[2] == 0x13, "an offset outside the packet");
    net_close(sock);
}

static void test_connections()
{
    int before = vplc_connection_count(vplc);
    int sock = start_session(2);
    Bytes answer = ask_unconnected(sock, open_request(3, 1000000, 500, 3));
    check(answer.size() == 6 && answer[2] == 1 && get(answer, 4, 2) == 0x0312, "a wrong slot");
    answer = ask_unconnected(sock, open_request(3, 1000000, 8, 0));
    check(answer.size() == 6 && get(answer, 4, 2) == 0x0109, "too small a connection");
    answer = ask_unconnected(sock, open_request(3, 50000, 500, 0)); // gone after 4 x 50 ms
    check(answer.size() == 30 && answer[2] == 0, "a second connection");
    net_close(sock);
    vplc_tick(vplc);
    vplc_tick(vplc);
    check(vplc_connection_count(vplc) == before + 2, "hanging up leaves the connections held");

    sock = connect_client();
    Bytes reply;
    ask(sock, frame(0x65, 0, words(1, 2, 0, 2)), reply);
    session = get(reply, 4, 4);
    answer = ask_unconnected(sock, open_request(3, 50000, 500, 0));
    check(answer.size() == 6 && get(answer, 4, 2) == 0x0100, "held serials are refused");
    check(ask_connected(sock, tag_request(0x4C, "Counter", words(1, 2, 0, 0))).empty(),
          "another client's connection is no use");
    net_sleep(300);
    vplc_tick(vplc);
    answer = ask_unconnected(sock, open_request(3, 1000000, 500, 0));
    check(answer.size() == 30 && answer[2] == 0, "until they time out");

    Bytes close = { 0x4E, 2, 0x20, 0x06, 0x24, 0x01, 6, 157, 3, 0, 0x1C, 0x0F, 99, 0, 0, 0 };
    int held = vplc_connection_count(vplc);
    answer = ask_unconnected(sock, close);
    check(answer.size() == 14 && vplc_connection_count(vplc) == held - 1, "Forward Close");
    answer = ask_unconnected(sock, close);
    check(answer.size() == 6 && get(answer, 4, 2) == 0x0107, "closing it again");
    vplc_set_connection_limit(vplc, vplc_connection_count(vplc));
    answer = ask_unconnected(sock, open_request(4, 1000000, 500, 0));
    check(answer.size() == 6 && get(answer, 4, 2) == 0x0113, "out of connections");
    vplc_set_connection_limit(vplc, 32);

    vplc_drop_clients(vplc);
    check(!ask(sock, frame(0x63, 0, Bytes()), reply) && vplc_client_count(vplc) == 0,
          "a pulled cable");
    net_close(sock);
}

// A client that asks and asks, and never takes an answer, must not hold up the loop.
static void test_slow_reader()
{
    int sock = start_session(10);
    Bytes packet =
        frame(0x70, session, connected_data(tag_request(0x4C, "Numbers", words(246, 2, 0, 0))));
    u_long no_wait = 1;
    ioctlsocket((SOCKET)sock, FIONBIO, &no_wait);
    int longest = 0;
    for (int i = 0; i < 40000; i++)
    {
        send((SOCKET)sock, (const char*)packet.data(), (int)packet.size(), 0);
        int64_t start = plc_monotonic_ms();
        vplc_tick(vplc);
        longest = std::max(longest, (int)(plc_monotonic_ms() - start));
    }
    log_output("  longest tick with a client that never reads: %d ms", longest);
    check(longest < SMOOTH_TICK_MS, "a client that never reads does not hold up the loop");
    net_close(sock);
}

// Good packets with bytes changed, cut, or repeated, and plain noise.
static void test_hostile(int rounds, unsigned seed)
{
    srand(seed);
    int hostile_type = vplc_add_type(vplc, "HostileType");
    vplc_add_member(vplc, hostile_type, "A", TAG_BOOL, 1);
    vplc_add_member(vplc, hostile_type, "B", VPLC_LREAL, 4);
    vplc_add_member(vplc, hostile_type, "C", VPLC_STRING, 2);
    vplc_add_tag(vplc, "Hostile", hostile_type, 3);
    int64_t start = plc_monotonic_ms();
    int longest = 0;
    int answered = 0;
    int sock = -1;
    for (int i = 0; i < rounds; i++)
    {
        if (sock < 0)
        {
            sock = start_session((unsigned)(1000 + i % 50000));
        }
        Bytes inner;
        if (rand() % 1000 == 0) // programs come and go meanwhile
        {
            vplc_download_begin(vplc);
            vplc_clear_type(vplc, hostile_type);
            vplc_add_member(vplc, hostile_type, "A", TAG_BOOL, 1);
            vplc_add_member(vplc, hostile_type, "B", VPLC_LREAL, 1 + rand() % 5);
            vplc_add_member(vplc, hostile_type, "C", VPLC_STRING, 1 + rand() % 3);
            vplc_download_end(vplc);
        }
        unsigned any = (unsigned)rand() % 40;
        unsigned offset = rand() % 4 == 0 ? (unsigned)rand() * 65537u : (unsigned)rand() % 600;
        switch (rand() % 14)
        {
            case 0:
                inner = tag_request(0x4C, "Numbers[7]", words((unsigned)rand(), 2, 0, 0));
                break;
            case 1:
                inner = tag_request(0x52, "Numbers", words(1000, 2, (unsigned)rand(), 4));
                break;
            case 2:
                inner = tag_request(0x4D, "Line[2].Run", words(0xC1, 2, 0x10001, 3));
                break;
            case 3:
                inner = { 0x55, 3, 0x20, 0x6B, 0x25, 0, 0, 0, 2, 0, 1, 0, 2, 0 };
                break;
            case 4:
            {
                inner = { 0x0A, 2, 0x20, 0x02, 0x24, 0x01, 2, 0, 6, 0, 20, 0 };
                Bytes read = tag_request(0x4C, "Counter", words(1, 2, 0, 0));
                inner.insert(inner.end(), read.begin(), read.end());
                inner.insert(inner.end(), read.begin(), read.end());
                break;
            }
            case 5:
                inner.resize((size_t)(rand() % 400));
                for (unsigned char& byte : inner)
                {
                    byte = (unsigned char)rand();
                }
                break;
            case 6:
                inner = open_request((unsigned)rand(), 1000, 500, 0);
                break;
            case 7:
                inner = tag_request(0x52, "Hostile", words(3, 2, offset, 4));
                break;
            case 8:
                inner = tag_request(0x4C, "Hostile[1].C[1].DATA[80]", words(any, 2, 0, 0));
                break;
            case 9:
                inner = tag_request(0x4D, "Hostile[2].A", words(0xC1, 2, 0xFF0001, 3));
                break;
            case 10:
                inner = instance_path(0x4C, 0x6C, 0x100 + (unsigned)rand() % 0xF00, Bytes(),
                                      words(offset, 4, (unsigned)rand(), 2));
                break;
            case 11:
                inner = instance_path(0x4C, 0x6B, any, { 0x28, 1, 0x91, 1, 'B', 0, 0x28, 1 },
                                      words(1, 2, 0, 0));
                break;
            case 12:
                inner = instance_path(0x03, rand() % 2 == 0 ? 0x6B : 0xAC, any, Bytes(),
                                      { 4, 0, 1, 0, 2, 0, 7, 0, 8, 0 });
                break;
            case 13:
                inner = tag_request(0x4D, "Hostile[1].C", words(0x0FCE02A0, 4, 1, 2));
                inner.resize(inner.size() + 88, (unsigned char)rand());
                break;
        }
        for (int k = rand() % 4; k > 0 && !inner.empty(); k--)
        {
            inner[(size_t)rand() % inner.size()] = (unsigned char)rand();
        }
        if (rand() % 8 == 0)
        {
            inner.resize((size_t)rand() % (inner.size() + 1));
        }

        Bytes data = connected_data(inner);
        unsigned command = 0x70;
        if (rand() % 3 == 0)
        {
            command = 0x6F;
            data = Bytes(10);
            data[6] = 2;
            put(data, 0, 2);
            put(data, 0xB2, 2);
            put(data, (unsigned)inner.size(), 2);
            data.insert(data.end(), inner.begin(), inner.end());
        }
        if (rand() % 4 == 0 && !data.empty())
        {
            data[(size_t)rand() % data.size()] = (unsigned char)rand();
        }
        Bytes packet = frame(command, session, data);
        if (rand() % 20 == 0)
        {
            packet[(size_t)rand() % 24] = (unsigned char)rand();
        }
        send((SOCKET)sock, (const char*)packet.data(), (int)packet.size(), 0);

        int64_t tick_start = plc_monotonic_ms();
        vplc_tick(vplc);
        longest = std::max(longest, (int)(plc_monotonic_ms() - tick_start));
        unsigned char chunk[8192];
        int got = net_recv(sock, chunk, (int)sizeof(chunk));
        answered += got > 0 ? 1 : 0;
        if (got < 0 || i % 500 == 499) // hung up on, or stuck behind half a frame
        {
            net_close(sock);
            sock = -1;
        }
    }
    net_close(sock);
    for (int i = 0; i < 20; i++)
    {
        vplc_tick(vplc);
        net_sleep(1);
    }
    log_output("  %d hostile packets, %d answers, %d ms, longest tick %d ms", rounds, answered,
               (int)(plc_monotonic_ms() - start), longest);
    check(answered > rounds / 4, "most of them were read");

    vplc_set_connection_limit(vplc, 1000);
    sock = start_session(5);
    Bytes answer = ask_connected(sock, tag_request(0x4C, "Counter", words(1, 2, 0, 0)));
    check(answer.size() == 10 && answer[2] == 0, "it still answers after all that");
    net_close(sock);
}

// ---------------------------------------------------------------------------
//  Types, structures and instances. "The manual" is Rockwell's 1756-PM020D.
// ---------------------------------------------------------------------------

static Bytes instance_path(unsigned service, unsigned object_class, unsigned instance,
                           const Bytes& more, const Bytes& data)
{
    Bytes path = { 0x20, (unsigned char)object_class };
    put(path, instance > UINT16_MAX ? 0x0026 : 0x0025, 2);
    put(path, instance, instance > UINT16_MAX ? 4 : 2);
    path.insert(path.end(), more.begin(), more.end());
    Bytes out;
    put(out, service, 1);
    put(out, (unsigned)path.size() / 2, 1);
    out.insert(out.end(), path.begin(), path.end());
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

// Asks again and again with the offset moved on, and joins what comes after the header. Empty if
// anything goes wrong.
static Bytes ask_fragments(int sock, const Bytes& request, size_t offset_at, int header)
{
    Bytes whole;
    Bytes asking = request;
    for (int i = 0; i < 1000; i++)
    {
        for (int k = 0; k < 4; k++)
        {
            asking[offset_at + (size_t)k] = (unsigned char)(whole.size() >> (8 * k));
        }
        Bytes answer = ask_connected(sock, asking);
        if (answer.size() <= (size_t)header || (answer[2] != 0 && answer[2] != 0x06))
        {
            return Bytes();
        }
        whole.insert(whole.end(), answer.begin() + header, answer.end());
        if (answer[2] == 0)
        {
            return whole;
        }
    }
    return Bytes();
}

static bool is_bytes(const Bytes& answer, size_t at, const Bytes& expected)
{
    return answer.size() == at + expected.size() &&
           std::equal(expected.begin(), expected.end(), answer.begin() + (ptrdiff_t)at);
}

// Lists the tags as a client does, in as many pieces as it takes. 0 when it is not there.
static unsigned find_instance(int sock, const char* name, unsigned* type)
{
    unsigned next = 0;
    for (;;)
    {
        Bytes answer =
            ask_connected(sock, instance_path(0x55, 0x6B, next, Bytes(), { 2, 0, 1, 0, 2, 0 }));
        if (answer.size() < 4 || (answer[2] != 0 && answer[2] != 0x06))
        {
            return 0;
        }
        size_t at = 4;
        while (at + 8 <= answer.size())
        {
            unsigned instance = get(answer, at, 4);
            size_t len = get(answer, at + 4, 2);
            if (instance < next)
            {
                return 0; // going backwards
            }
            next = instance + 1;
            if (len == strlen(name) && memcmp(&answer[at + 6], name, len) == 0)
            {
                if (type != nullptr)
                {
                    *type = get(answer, at + 6 + len, 2);
                }
                return instance;
            }
            at += 8 + len;
        }
        if (answer[2] == 0)
        {
            return 0;
        }
    }
}

static Bytes ask_markers(int sock)
{
    return ask_connected(
        sock, instance_path(0x03, 0xAC, 1, Bytes(), { 5, 0, 1, 0, 2, 0, 3, 0, 4, 0, 10, 0 }));
}

// The manual's own structures, with the bytes it prints for them.
static void test_layout()
{
    int a = vplc_add_type(vplc, "STRUCT_A");
    vplc_add_member(vplc, a, "limit4", TAG_BOOL, 1);
    vplc_add_member(vplc, a, "limit7", TAG_BOOL, 1);
    vplc_add_member(vplc, a, "travel", TAG_DINT, 1);
    vplc_add_member(vplc, a, "errors", VPLC_SINT, 1);
    vplc_add_member(vplc, a, "wear", TAG_REAL, 1);
    int b = vplc_add_type(vplc, "STRUCT_B");
    vplc_add_member(vplc, b, "pilot_on", TAG_BOOL, 1);
    vplc_add_member(vplc, b, "hourlyCount", TAG_INT, 12);
    vplc_add_member(vplc, b, "rate", TAG_REAL, 1);
    int c = vplc_add_type(vplc, "STRUCT_C");
    vplc_add_member(vplc, c, "hours_full", TAG_BOOL, 1);
    vplc_add_member(vplc, c, "today", b, 1);
    vplc_add_member(vplc, c, "sampleTime", TAG_DINT, 1);
    vplc_add_member(vplc, c, "shipped", TAG_DINT, 1);
    int d = vplc_add_type(vplc, "STRUCT_D");
    vplc_add_member(vplc, d, "myint", TAG_INT, 1);
    vplc_add_member(vplc, d, "myfloat", TAG_REAL, 1);
    vplc_add_member(vplc, d, "myarray", c, 8);
    vplc_add_member(vplc, d, "mypid", TAG_REAL, 1);
    check(d > c && c > b && b > a && a > 0, "make the manual's types");

    check(vplc_add_type(vplc, "struct_a") < 0, "a type's name twice is refused");
    check(vplc_add_type(vplc, "9lives") < 0, "a type's name can't start with a digit");
    check(vplc_add_member(vplc, a, "WEAR", TAG_DINT, 1) < 0, "a member's name twice is refused");
    check(vplc_add_member(vplc, a, "loop", a, 1) < 0, "a type can't hold itself");
    check(vplc_add_member(vplc, a, "later", d, 1) < 0, "nor one made after it");
    check(vplc_add_member(vplc, a, "huge", d, 65535) < 0, "nor get too large");
    check(vplc_add_member(vplc, a, "bits", TAG_BOOL, 8) < 0, "an array of BOOL is refused");
    check(vplc_add_member(vplc, b, "late", TAG_DINT, 1) < 0, "a type in use is not changed");

    vplc_add_tag(vplc, "struct1", a, 1);
    vplc_add_tag(vplc, "MachineSummary", b, 1);
    vplc_add_tag(vplc, "myDstruct4", d, 2);
    check(vplc_set_integer(vplc, "struct1.limit4", 1) == 0 &&
              vplc_set_integer(vplc, "struct1.limit7", 5) == 0 &&
              vplc_set_integer(vplc, "struct1.travel", 0x55) == 0 &&
              vplc_set_integer(vplc, "struct1.errors", 0x77) == 0 &&
              vplc_set_real(vplc, "struct1.wear", 10.7) == 0,
          "set members by path");
    vplc_set_integer(vplc, "MachineSummary.pilot_on", 1);
    for (int i = 0; i < 12; i++)
    {
        char path[64];
        snprintf(path, sizeof(path), "machinesummary.HourlyCount[%d]", i);
        vplc_set_integer(vplc, path, i);
    }
    vplc_set_real(vplc, "MachineSummary.rate", 1.0);

    int sock = start_session(20);
    Bytes answer = ask_connected(sock, tag_request(0x4C, "struct1", words(1, 2, 0, 0)));
    check(get(answer, 4, 2) == 0x02A0 &&
              is_bytes(answer, 8,
                       { 3, 0, 0, 0, 0x55, 0, 0, 0, 0x77, 0, 0, 0, 0x33, 0x33, 0x2B, 0x41 }),
          "STRUCT_A reads as the manual prints it");
    answer = ask_connected(sock, tag_request(0x4C, "MachineSummary", words(1, 2, 0, 0)));
    check(is_bytes(answer, 8, { 1, 0, 0, 0, 0, 0, 1, 0, 2,  0, 3,  0, 4, 0, 5,    0,
                                6, 0, 7, 0, 8, 0, 9, 0, 10, 0, 11, 0, 0, 0, 0x80, 0x3F }),
          "and STRUCT_B");

    // Everything else a member can be, and where it has to go.
    int odd = vplc_add_type(vplc, "Everything");
    const int kinds[] = { VPLC_SINT,  VPLC_LINT,  VPLC_USINT, VPLC_UINT,
                          VPLC_UDINT, VPLC_ULINT, TAG_INT,    VPLC_LREAL };
    for (int kind : kinds)
    {
        char name[16];
        snprintf(name, sizeof(name), "m%d", kind);
        vplc_add_member(vplc, odd, name, kind, 1);
    }
    for (int i = 0; i < 9; i++)
    {
        char name[16];
        snprintf(name, sizeof(name), "bit%d", i);
        vplc_add_member(vplc, odd, name, TAG_BOOL, 1);
    }
    vplc_add_member(vplc, odd, "Flags", VPLC_DWORD, 2);
    vplc_add_member(vplc, odd, "apart", TAG_BOOL, 1);
    vplc_add_member(vplc, odd, "Text", VPLC_STRING, 1);
    vplc_add_tag(vplc, "Everything", odd, 1);
    vplc_set_integer(vplc, "Everything.m17", INT64_MIN);
    vplc_set_integer(vplc, "Everything.m21", -1);
    vplc_set_integer(vplc, "Everything.m16", -2);
    vplc_set_integer(vplc, "Everything.m18", 254);
    vplc_set_real(vplc, "Everything.m22", 0.1);
    vplc_set_integer(vplc, "Everything.bit8", 1);
    vplc_set_integer(vplc, "Everything.Flags[37]", 1);
    vplc_set_integer(vplc, "Everything.apart", 1);
    vplc_set_text(vplc, "Everything.Text", "Hello");
    check(vplc_get_integer(vplc, "Everything.m17") == INT64_MIN &&
              vplc_get_integer(vplc, "Everything.m16") == -2 &&
              vplc_get_integer(vplc, "Everything.m18") == 254 &&
              vplc_get_real(vplc, "Everything.m22") == 0.1 &&
              vplc_get_integer(vplc, "Everything.Flags[37]") == 1 &&
              vplc_get_integer(vplc, "Everything.Flags[36]") == 0 &&
              vplc_get_integer(vplc, "Everything.bit8") == 1 &&
              vplc_get_integer(vplc, "Everything.bit7") == 0 &&
              vplc_get_text(vplc, "Everything.Text") == "Hello",
          "every kind of member reads back");
    // 0 SINT, 8 LINT, 16 USINT, 18 UINT, 20 UDINT, 24 ULINT, 32 INT, 40 LREAL, 48 and 49 the nine
    // bits, 52 Flags, 60 apart, 64 Text, 152 in all.
    answer = ask_connected(sock, tag_request(0x4C, "Everything", words(1, 2, 0, 0)));
    check(answer.size() == 8 + 152 && answer[8] == 0xFE && answer[8 + 15] == 0x80 &&
              answer[8 + 16] == 254 && get(answer, 8 + 24, 4) == 0xFFFFFFFF &&
              answer[8 + 49] == 1 && get(answer, 8 + 56, 4) == 1u << 5 && answer[8 + 60] == 1 &&
              get(answer, 8 + 64, 4) == 5 && answer[8 + 68] == 'H',
          "and every one sits on its boundary");
    std::string longer(200, 'x');
    vplc_set_text(vplc, "Everything.Text", longer.c_str());
    check(vplc_get_text(vplc, "Everything.Text").size() == 82, "a string is cut to what fits");
    check(vplc_set_integer(vplc, "Everything.Nothing", 1) < 0 &&
              vplc_set_integer(vplc, "Everything", 1) < 0 &&
              vplc_set_integer(vplc, "Everything.Flags[64]", 1) < 0 &&
              vplc_set_integer(vplc, "Everything.Flags[", 1) < 0 &&
              vplc_set_integer(vplc, "]", 1) < 0 && vplc_set_integer(vplc, nullptr, 1) < 0 &&
              vplc_set_text(vplc, "struct1", "x") < 0 &&
              vplc_get_text(vplc, "struct1.wear").empty(),
          "a path to nothing does nothing");
    net_close(sock);
}

static void test_templates()
{
    int sock = start_session(21);
    unsigned type = 0;
    find_instance(sock, "MachineSummary", &type);
    check((type & 0xF000) == 0x8000 && (type & 0xFFF) >= 0x100 && (type & 0xFFF) <= 0xEFF,
          "a tag of a UDT points to a template");
    Bytes answer = ask_connected(
        sock, instance_path(0x03, 0x6C, type & 0xFFF, Bytes(), { 4, 0, 4, 0, 5, 0, 2, 0, 1, 0 }));
    check(answer.size() == 34 && answer[2] == 0 && get(answer, 4, 2) == 4 &&
              get(answer, 10, 4) == 0x1E && get(answer, 18, 4) == 0x20 && get(answer, 26, 2) == 4,
          "its attributes are what the manual prints");
    unsigned handle = get(answer, 32, 2);
    Bytes read = ask_connected(sock, tag_request(0x4C, "MachineSummary", words(1, 2, 0, 0)));
    check(get(read, 6, 2) == handle, "and its handle is the one reads carry");

    answer = ask_connected(
        sock, instance_path(0x4C, 0x6C, type & 0xFFF, Bytes(), words(0, 4, 0x1E * 4 - 23, 2)));
    const char manual_names[] =
        "STRUCT_B;nEBECEAHA\0ZZZZZZZZZZSTRUCT_B0\0pilot_on\0hourlyCount\0rate";
    Bytes expected = { 0,    0, 0xC2, 0,    0, 0, 0, 0, 0, 0, 0xC1, 0, 0,    0, 0, 0,
                       0x0C, 0, 0xC3, 0x20, 4, 0, 0, 0, 0, 0, 0xCA, 0, 0x1C, 0, 0, 0 };
    expected.insert(expected.end(), manual_names, manual_names + sizeof(manual_names));
    check(is_bytes(answer, 4, expected), "and so is the definition, byte for byte");
    answer = ask_connected(
        sock, instance_path(0x4C, 0x6C, type & 0xFFF, Bytes(), words(0, 4, 0x1E * 4 - 22, 2)));
    check(answer.size() == 6 && answer[2] == 0xFF, "one byte more is refused");

    // A nested one: the member points to the inner template.
    unsigned outer = 0;
    find_instance(sock, "myDstruct4", &outer);
    check((outer & 0xF000) == 0xA000, "an array of structures says so");
    answer =
        ask_connected(sock, instance_path(0x4C, 0x6C, outer & 0xFFF, Bytes(), words(0, 4, 32, 2)));
    unsigned inner = get(answer, 4 + 2 * 8 + 2, 2);
    check((inner & 0xF000) == 0xA000 && get(answer, 4 + 2 * 8, 2) == 8,
          "an array of a nested UDT");
    answer =
        ask_connected(sock, instance_path(0x4C, 0x6C, inner & 0xFFF, Bytes(), words(0, 4, 40, 2)));
    check(get(answer, 4 + 2 * 8 + 2, 2) == (type & 0xFFFF), "and one inside that");

    // A large definition over a small connection.
    unsigned large = 0;
    find_instance(sock, "Everything", &large);
    answer = ask_connected(
        sock, instance_path(0x03, 0x6C, large & 0xFFF, Bytes(), { 2, 0, 4, 0, 2, 0 }));
    unsigned bytes = get(answer, 10, 4) * 4 - 23;
    check(bytes > 300 && get(answer, 18, 2) == 23, "twenty members and three hosts");
    bool same = true;
    Bytes at_once = ask_connected(
        sock, instance_path(0x4C, 0x6C, large & 0xFFF, Bytes(), words(0, 4, bytes, 2)));
    for (unsigned at = 0; at + 4 < at_once.size(); at += 50)
    {
        unsigned count = std::min(50u, bytes - at);
        answer = ask_connected(
            sock, instance_path(0x4C, 0x6C, large & 0xFFF, Bytes(), words(at, 4, count, 2)));
        same = same && answer.size() == 4 + count &&
               std::equal(answer.begin() + 4, answer.end(), at_once.begin() + 4 + at);
    }
    check(same, "a definition read in pieces is the same");

    answer =
        ask_connected(sock, instance_path(0x03, 0x6C, 0xFCE, Bytes(), { 3, 0, 1, 0, 5, 0, 2, 0 }));
    check(get(answer, 10, 2) == 0xFCE && get(answer, 16, 4) == 88 && get(answer, 24, 2) == 2,
          "STRING is the predefined one, 88 bytes");
    answer = ask_connected(sock,
                           instance_path(0x03, 0x6C, type & 0xFFF, Bytes(), { 2, 0, 1, 0, 9, 0 }));
    check(answer[2] == 0x0A && get(answer, 14, 2) == 0x14, "an attribute there is not");
    answer = ask_connected(sock, instance_path(0x4C, 0x6C, 0x0FFF, Bytes(), words(0, 4, 8, 2)));
    check(answer.size() == 4 && answer[2] == 0x05, "a template there is not");
    net_close(sock);
}

static void test_structure_access()
{
    vplc_set_integer(vplc, "myDstruct4[0].myarray[1].today.hourlyCount[3]", 23760);
    vplc_set_integer(vplc, "myDstruct4[1].myarray[7].shipped", 424242);
    int sock = start_session(22);
    Bytes answer =
        ask_connected(sock, tag_request(0x4C, "myDstruct4[0].myarray[1].today.hourlyCount[3]",
                                        words(1, 2, 0, 0)));
    check(is_bytes(answer, 4, { 0xC3, 0, 0xD0, 0x5C }),
          "deep into nested arrays, as in the manual");
    answer = ask_connected(sock, tag_request(0x4C, "struct1.limit7", words(1, 2, 0, 0)));
    check(is_bytes(answer, 4, { 0xC1, 1, 0xFF }), "a BOOL in a structure, bit 1");
    answer =
        ask_connected(sock, tag_request(0x4C, "MachineSummary.hourlyCount[4]", words(2, 2, 0, 0)));
    check(is_bytes(answer, 4, { 0xC3, 0, 4, 0, 5, 0 }), "two elements of a member");

    const char* missing[] = { "struct1.nothing", "struct1.travel.more", "myDstruct4.myint",
                              "struct1.ZZZZZZZZZZSTRUCT_A0" };
    for (const char* name : missing)
    {
        answer = ask_connected(sock, tag_request(0x4C, name, words(1, 2, 0, 0)));
        check(answer.size() == 4 && answer[2] == 0x04, "a member that is not there");
    }
    answer = ask_connected(sock, tag_request(0x4C, "myDstruct4[2]", words(1, 2, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x05, "an element that is not there");
    answer = ask_connected(sock,
                           tag_request(0x4C, "MachineSummary.hourlyCount[11]", words(2, 2, 0, 0)));
    check(answer[2] == 0xFF, "a count that runs out of a member into the next");

    // 2 x (4 + 4 + 8 x 44 + 4) bytes do not fit 500.
    answer = ask_connected(sock, tag_request(0x4C, "myDstruct4", words(2, 2, 0, 0)));
    check(answer[2] == 0x06 && answer.size() == 8 + 488, "a structure too large comes in part");
    Bytes request = tag_request(0x52, "myDstruct4", words(2, 2, 0, 4));
    Bytes whole = ask_fragments(sock, request, request.size() - 4, 8);
    check(whole.size() == 728 && get(whole, 8 + 44 + 4 + 4 + 6, 2) == 23760 &&
              get(whole, 364 + 8 + 7 * 44 + 40, 4) == 424242,
          "and whole in fragments, every member where it should be");

    unsigned handle =
        get(ask_connected(sock, tag_request(0x4C, "struct1", words(1, 2, 0, 0))), 6, 2);
    Bytes data = words(0x02A0, 2, handle, 2);
    put(data, 1, 2);
    Bytes image = { 1, 0, 0, 0, 7, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0x80, 0x3F };
    data.insert(data.end(), image.begin(), image.end());
    answer = ask_connected(sock, tag_request(0x4D, "struct1", data));
    check(answer[2] == 0 && vplc_get_integer(vplc, "struct1.travel") == 7 &&
              vplc_get_integer(vplc, "struct1.limit7") == 0 &&
              vplc_get_real(vplc, "struct1.wear") == 1.0,
          "write a whole structure");
    data[2] ^= 1;
    answer = ask_connected(sock, tag_request(0x4D, "struct1", data));
    check(get(answer, 4, 2) == 0x2107, "with another handle it is refused");
    data = words(0xC1, 2, 1, 2);
    put(data, 1, 1);
    ask_connected(sock, tag_request(0x4D, "struct1.limit7", data));
    check(vplc_get_integer(vplc, "struct1.limit4") == 1 &&
              vplc_get_integer(vplc, "struct1.limit7") == 1,
          "writing one BOOL leaves its neighbours");

    vplc_add_tag(vplc, "Flags", VPLC_DWORD, 3);
    vplc_set_integer(vplc, "Flags[65]", 1);
    answer = ask_connected(sock, tag_request(0x4C, "Flags[2]", words(1, 2, 0, 0)));
    check(is_bytes(answer, 4, { 0xD3, 0, 2, 0, 0, 0 }), "an array of BOOL is DWORDs");
    vplc_add_tag(vplc, "Program:Main.Pump", 0 + vplc_add_type(vplc, "Empty"), 1);
    check(strstr(plc_last_error(), "no members") != nullptr, "a tag of an empty type is refused");
    net_close(sock);
}

static void test_instances()
{
    int sock = start_session(23);
    unsigned type = 0;
    unsigned counter = find_instance(sock, "Counter", &type);
    check(counter > 0 && type == 0xC4, "find a tag's number");
    Bytes by_name = ask_connected(sock, tag_request(0x4C, "Counter", words(1, 2, 0, 0)));
    Bytes answer =
        ask_connected(sock, instance_path(0x4C, 0x6B, counter, Bytes(), words(1, 2, 0, 0)));
    check(answer == by_name && answer.size() == 10, "and read it by that");
    Bytes wide = { 0x4C, 4, 0x20, 0x6B, 0x26, 0 };
    put(wide, counter, 4);
    put(wide, 1, 2);
    check(ask_connected(sock, wide) == by_name, "a 32-bit number works too");

    unsigned machine = find_instance(sock, "MachineSummary", nullptr);
    answer = ask_connected(sock, instance_path(0x4C, 0x6B, machine,
                                               { 0x91, 11, 'h', 'o', 'u', 'r', 'l', 'y', 'C', 'o',
                                                 'u', 'n', 't', 0, 0x28, 9 },
                                               words(1, 2, 0, 0)));
    check(is_bytes(answer, 4, { 0xC3, 0, 9, 0 }), "a member and an element after the number");
    Bytes request = instance_path(0x52, 0x6B, find_instance(sock, "myDstruct4", nullptr), Bytes(),
                                  words(2, 2, 0, 4));
    check(ask_fragments(sock, request, request.size() - 4, 8).size() == 728,
          "a large structure in fragments");
    answer = ask_connected(sock, instance_path(0x4C, 0x6B, find_instance(sock, "Line", nullptr),
                                               { 0x28, 2, 0x91, 3, 'R', 'u', 'n', 0 },
                                               words(1, 2, 0, 0)));
    check(answer.size() == 7 && answer[2] == 0, "a structure that is only names");
    answer = ask_connected(sock, instance_path(0x4C, 0x6B, 60000, Bytes(), words(1, 2, 0, 0)));
    check(answer.size() == 4 && answer[2] == 0x05, "a number nobody has");
    answer = ask_connected(
        sock, instance_path(0x4D, 0x6B, counter, Bytes(), { 0xC4, 0, 1, 0, 9, 0, 0, 0 }));
    check(answer[2] == 0 && vplc_get(vplc, 0, 0).i == 9, "write by number");

    answer = ask_connected(sock, instance_path(0x03, 0x6B, find_instance(sock, "Numbers", nullptr),
                                               Bytes(), { 2, 0, 7, 0, 8, 0 }));
    check(get(answer, 10, 2) == 2 && get(answer, 16, 4) == 1000, "an array's length");

    vplc_set_old_firmware(vplc, true);
    answer = ask_connected(sock, instance_path(0x4C, 0x6B, counter, Bytes(), words(1, 2, 0, 0)));
    Bytes identity = ask_connected(sock, { 0x01, 2, 0x20, 1, 0x24, 1 });
    check(answer[2] == 0x05 && identity[4 + 6] == 20 &&
              ask_connected(sock, tag_request(0x4C, "Counter", words(1, 2, 0, 0))).size() == 10,
          "version 20 knows tags by name only");
    vplc_set_old_firmware(vplc, false);
    net_close(sock);
}

static void test_markers_and_mode()
{
    int sock = start_session(24);
    Bytes before = ask_markers(sock);
    // The manual's reply: 2, 2, 4, 4 and 4 bytes of value, each after its number and its status.
    check(before.size() == 4 + 2 + 5 * 4 + 16 && before[2] == 0 && get(before, 4, 2) == 5 &&
              get(before, 6, 2) == 1 && get(before, 12, 2) == 2 && get(before, 18, 2) == 3 &&
              get(before, 26, 2) == 4 && get(before, 34, 2) == 10,
          "the five change markers");
    vplc_set_integer(vplc, "Counter", 77);
    check(ask_markers(sock) == before, "values do not change them");

    int tag = vplc_add_tag(vplc, "AddedOnline", TAG_DINT, 1);
    Bytes after = ask_markers(sock);
    check(after != before && find_instance(sock, "AddedOnline", nullptr) > 0,
          "a tag added online does, and is there at once");
    unsigned freed = find_instance(sock, "AddedOnline", nullptr);
    vplc_remove_tag(vplc, tag);
    check(ask_markers(sock) != after && find_instance(sock, "AddedOnline", nullptr) == 0,
          "so does one taken away");
    Bytes answer = ask_connected(sock, tag_request(0x4C, "AddedOnline", words(1, 2, 0, 0)));
    check(answer[2] == 0x04 && !vplc_get(vplc, tag, 0).good, "which is gone");
    vplc_add_tag(vplc, "TookItsPlace", TAG_DINT, 1);
    check(find_instance(sock, "TookItsPlace", nullptr) == freed,
          "its number goes to the next tag");

    vplc_set_locked(vplc, true);
    answer = ask_markers(sock);
    check(answer.size() == 4 && answer[2] == 0x10, "a locked controller answers 10");
    vplc_set_locked(vplc, false);
    vplc_set_no_change_markers(vplc, true);
    answer = ask_markers(sock);
    check(answer.size() == 4 && answer[2] == 0x08, "one that has no markers");
    vplc_set_no_change_markers(vplc, false);

    const VplcMode modes[] = { VplcMode::PROGRAM, VplcMode::FAULTED, VplcMode::RUN };
    const unsigned statuses[] = { 0x3070, 0x3450, 0x3060 };
    for (int i = 0; i < 3; i++)
    {
        vplc_set_mode(vplc, modes[i]);
        answer = ask_connected(sock, { 0x03, 2, 0x20, 1, 0x24, 1, 1, 0, 5, 0 });
        Bytes all = ask_connected(sock, { 0x01, 2, 0x20, 1, 0x24, 1 });
        check(get(answer, 10, 2) == statuses[i] && get(all, 4 + 8, 2) == statuses[i],
              "the mode is in the identity's status");
    }
    net_close(sock);
}

static void test_download()
{
    int sock = start_session(25);
    int first = vplc_add_tag(vplc, "TempOne", VPLC_LREAL, 1);
    vplc_add_tag(vplc, "TempTwo", VPLC_LREAL, 1);
    vplc_add_tag(vplc, "TempThree", VPLC_LREAL, 1);
    vplc_set_real(vplc, "TempOne", 1.0);
    vplc_set_real(vplc, "TempTwo", 2.0);
    vplc_set_real(vplc, "TempThree", 3.0);
    unsigned two = find_instance(sock, "TempTwo", nullptr);
    unsigned old_template = 0;
    find_instance(sock, "MachineSummary", &old_template);
    Bytes markers = ask_markers(sock);
    Bytes read_two = instance_path(0x4C, 0x6B, two, Bytes(), words(1, 2, 0, 0));
    Bytes before = ask_connected(sock, read_two);
    check(before.size() == 14 && before[4] == 0xCB, "an LREAL by number");

    vplc_set_mode(vplc, VplcMode::PROGRAM);
    vplc_download_begin(vplc);
    Bytes multiple = { 0x0A, 2, 0x20, 0x02, 0x24, 0x01, 2, 0, 6, 0, 26, 0 };
    Bytes ask_mark =
        instance_path(0x03, 0xAC, 1, Bytes(), { 5, 0, 1, 0, 2, 0, 3, 0, 4, 0, 10, 0 });
    multiple.insert(multiple.end(), ask_mark.begin(), ask_mark.end());
    multiple.insert(multiple.end(), read_two.begin(), read_two.end());
    Bytes answer = ask_connected(sock, multiple);
    check(ask_mark.size() == 20 && answer[2] == 0x1E && answer[10 + 2] == 0x05 &&
              answer[14 + 2] == 0x05,
          "during a download the markers and the tags answer 05");
    answer = ask_connected(sock, tag_request(0x4C, "Counter", words(1, 2, 0, 0)));
    check(answer[2] == 0x05, "by name as well");
    check(ask_connected(sock, { 0x01, 2, 0x20, 1, 0x24, 1 }).size() > 10,
          "the identity still answers");

    vplc_remove_tag(vplc, first);
    int type = vplc_add_type(vplc, "MadeInDownload");
    vplc_add_member(vplc, type, "Speed", TAG_REAL, 1);
    vplc_add_tag(vplc, "NewPump", type, 2);
    vplc_download_end(vplc);
    vplc_set_mode(vplc, VplcMode::RUN);

    answer = ask_connected(sock, read_two);
    check(answer.size() == before.size() && answer[2] == 0 && answer != before,
          "the old number reads another tag's value without a word");
    unsigned now = find_instance(sock, "TempTwo", nullptr);
    check(now != two && ask_connected(sock, instance_path(0x4C, 0x6B, now, Bytes(),
                                                          words(1, 2, 0, 0))) == before,
          "the new one reads the right tag");
    Bytes new_markers = ask_markers(sock);
    check(new_markers != markers, "and the markers tell");
    unsigned new_template = 0;
    find_instance(sock, "MachineSummary", &new_template);
    check(new_template != old_template, "templates have new numbers too");
    check(vplc_get_real(vplc, "TempTwo") == 2.0 &&
              vplc_get_integer(vplc, "MachineSummary.hourlyCount[5]") == 5,
          "a tag that did not change keeps its value");
    check(find_instance(sock, "TempOne", nullptr) == 0 &&
              find_instance(sock, "NewPump", nullptr) > 0,
          "tags come and go");

    // A UDT changed inside a UDT: everything that holds it moves.
    Bytes old_read = ask_connected(sock, tag_request(0x4C, "NewPump", words(1, 2, 0, 0)));
    int motor = vplc_add_type(vplc, "MotorType");
    vplc_add_member(vplc, motor, "Amps", TAG_REAL, 1);
    int line = vplc_add_type(vplc, "LineType");
    vplc_add_member(vplc, line, "Motor", motor, 1);
    vplc_add_member(vplc, line, "Count", TAG_DINT, 1);
    vplc_add_tag(vplc, "NestedLine", line, 1);
    vplc_set_integer(vplc, "NestedLine.Count", 5);
    Bytes small = ask_connected(sock, tag_request(0x4C, "NestedLine", words(1, 2, 0, 0)));
    check(vplc_clear_type(vplc, motor) < 0, "no change outside a download");
    vplc_download_begin(vplc);
    check(vplc_clear_type(vplc, motor) == 0 &&
              vplc_add_member(vplc, motor, "Running", TAG_BOOL, 1) == 0 &&
              vplc_add_member(vplc, motor, "Amps", TAG_REAL, 1) == 0 &&
              vplc_add_member(vplc, motor, "Name", VPLC_STRING, 1) == 0,
          "give a type other members");
    vplc_download_end(vplc);
    Bytes large = ask_connected(sock, tag_request(0x4C, "NestedLine", words(1, 2, 0, 0)));
    check(small.size() == 8 + 8 && large.size() == 8 + 100 && get(small, 6, 2) != get(large, 6, 2),
          "the outer type grows, with another handle");
    check(vplc_get_integer(vplc, "NestedLine.Count") == 0 &&
              vplc_set_text(vplc, "NestedLine.Motor.Name", "M1") == 0 &&
              vplc_get_text(vplc, "NestedLine.Motor.Name") == "M1",
          "its tags start again at zero");
    check(ask_connected(sock, tag_request(0x4C, "NewPump", words(1, 2, 0, 0))) == old_read,
          "others are left alone");

    vplc_download_begin(vplc);
    vplc_clear_type(vplc, motor);
    vplc_add_member(vplc, line, "More", TAG_DINT, 1);
    vplc_download_end(vplc);
    answer = ask_connected(sock, tag_request(0x4C, "NestedLine.Motor", words(1, 2, 0, 0)));
    check(answer.size() == 6 && answer[2] == 0xFF, "a type left empty has nothing to read");
    net_close(sock);
}

// What it costs to be a large PLC: 30,000 tags, half of them in UDTs, asked for by number.
static void test_speed()
{
    vplc = vplc_create();
    int type = vplc_add_type(vplc, "PumpType");
    vplc_add_member(vplc, type, "Running", TAG_BOOL, 1);
    vplc_add_member(vplc, type, "Speed", TAG_REAL, 1);
    vplc_add_member(vplc, type, "Hours", TAG_DINT, 1);
    vplc_add_tag(vplc, "Pumps", type, 5000);
    int64_t start = plc_monotonic_ms();
    for (int i = 0; i < MANY_TAGS; i++)
    {
        char name[40];
        snprintf(name, sizeof(name), "Conveyor_Zone_Speed_%05d", i);
        vplc_set(vplc, vplc_add_tag(vplc, name, TAG_DINT, 1), 0, dint(i));
    }
    int made_ms = (int)(plc_monotonic_ms() - start);
    check(vplc_listen(vplc, RAW_ADDRESS) == 0, "listen with many tags");

    start = plc_monotonic_ms();
    for (int i = 0; i < 1000; i++)
    {
        vplc_tick(vplc);
    }
    int idle_ms = (int)(plc_monotonic_ms() - start);
    start = plc_monotonic_ms();
    for (int i = 0; i < MANY_TAGS; i++)
    {
        char path[40];
        snprintf(path, sizeof(path), "Pumps[%d].Speed", i % 5000);
        vplc_set_real(vplc, path, i);
    }
    int paths_ms = (int)(plc_monotonic_ms() - start);

    int sock = start_session(30);
    start = plc_monotonic_ms();
    unsigned last = find_instance(sock, "Conveyor_Zone_Speed_29999", nullptr);
    int list_ms = (int)(plc_monotonic_ms() - start);
    check(last > 30000, "list them all");

    start = plc_monotonic_ms();
    vplc_download_begin(vplc);
    vplc_download_end(vplc);
    int download_ms = (int)(plc_monotonic_ms() - start);
    check(find_instance(sock, "Conveyor_Zone_Speed_29999", nullptr) != last, "deal out anew");
    log_output("  30000 tags: made in %d ms, 1000 idle ticks %d ms, 30000 sets by path %d ms, "
               "listed over 500 bytes in %d ms, download %d ms",
               made_ms, idle_ms, paths_ms, list_ms, download_ms);
    check(idle_ms < 1000, "many tags do not slow the tick");
    net_close(sock);
    vplc_destroy(vplc);
}

// The library's own driver against six PLCs, from one loop.
static void test_six()
{
    static Plc plcs[PLC_COUNT];
    bool connected = true;
    for (int i = 0; i < PLC_COUNT; i++)
    {
        plcs[i].sock = -1;
        plcs[i].protocol = PROTO_ABCIP;
        snprintf(plcs[i].name, sizeof(plcs[i].name), "plc %d", i + 1);
        snprintf(plcs[i].address, sizeof(plcs[i].address), "127.0.0.%d", 41 + i);
        connected = connected && abcip_connect(&plcs[i]) == 0;
    }
    check(connected, "connect to all six");
    if (!connected)
    {
        return;
    }

    int found = abcip_browse(&plcs[2], names, types, 1024);
    check(found == 3, "browse lists the plain tags, not the structure, array or program");

    static Tag tags[5];
    const char* tag_names[] = { "Me", "Counter", "Program:Main.Speed", "Numbers[4321]", "Locked" };
    const int tag_types[] = { TAG_DINT, TAG_DINT, TAG_REAL, TAG_DINT, TAG_INT };
    for (int i = 0; i < 5; i++)
    {
        snprintf(tags[i].name, sizeof(tags[i].name), "%s", tag_names[i]);
        tags[i].type = (unsigned char)tag_types[i];
    }
    bool right = true;
    int sweeps = 0;
    Value values[5];
    int64_t end = plc_monotonic_ms() + 2000;
    while (right && plc_monotonic_ms() < end)
    {
        for (Plc& plc : plcs)
        {
            right = right && abcip_poll_begin(&plc, tags, 5) == 0;
        }
        for (int i = 0; i < PLC_COUNT && right; i++)
        {
            int ready = 0;
            while (ready == 0)
            {
                ready = abcip_poll_read(&plcs[i], tags, 5, values);
            }
            right = ready == 1 && values[0].i == i + 1 && values[1].good && values[2].f == 2.5f &&
                    values[3].i == 4321 && values[4].good;
        }
        sweeps++;
    }
    log_output("  %d sweeps over six PLCs in 2 s", sweeps);
    check(right && sweeps > 10, "each answers with its own values");

    Tag number = {};
    snprintf(number.name, sizeof(number.name), "Station.Number");
    number.type = TAG_DINT;
    Tag clear = {};
    snprintf(clear.name, sizeof(clear.name), "Station.Clear");
    clear.type = TAG_BOOL;
    Value on = dint(1);
    on.type = TAG_BOOL;
    check(protocol_write(&plcs[3], &number, dint(77)) == 0, "write to one");
    Value read = {};
    for (int i = 0; i < PLC_COUNT; i++)
    {
        abcip_poll_begin(&plcs[i], &number, 1);
        while (abcip_poll_read(&plcs[i], &number, 1, &read) == 0)
        {
        }
        check(read.good && read.i == (i == 3 ? 77 : 0), "and only that one has it");
    }
    check(protocol_write(&plcs[3], &clear, on) == 0, "set a bool");
    net_sleep(50);
    abcip_poll_begin(&plcs[3], &clear, 1);
    while (abcip_poll_read(&plcs[3], &clear, 1, &read) == 0)
    {
    }
    check(read.good && read.i == 0, "the PLC's own code sets it back");
    check(protocol_write(&plcs[3], &tags[4], dint(1)) == WRITE_REFUSED, "a read-only tag refuses");

    std::vector<Tag> many((size_t)MANY_TAGS);
    std::vector<Value> many_values((size_t)MANY_TAGS);
    for (int i = 0; i < MANY_TAGS; i++)
    {
        snprintf(many[i].name, sizeof(many[i].name), "Many_%d", i);
        many[i].type = TAG_DINT;
    }
    int64_t start = plc_monotonic_ms();
    right = true;
    for (int i = 0; i < MANY_TAGS && right; i += MAX_TAGS)
    {
        int count = std::min(MAX_TAGS, MANY_TAGS - i);
        int ready = abcip_poll_begin(&plcs[0], &many[i], count);
        while (ready == 0)
        {
            ready = abcip_poll_read(&plcs[0], &many[i], count, &many_values[i]);
        }
        right = ready == 1;
    }
    for (int i = 0; i < MANY_TAGS; i++)
    {
        right = right && many_values[i].good && many_values[i].i == i;
    }
    log_output("  %d tags by name in %d ms", MANY_TAGS, (int)(plc_monotonic_ms() - start));
    check(right, "tens of thousands of tags by name");
    for (Plc& plc : plcs)
    {
        abcip_disconnect(&plc);
    }
}

// ListIdentity over UDP: each of the six answers, with its own address.
static void test_discovery()
{
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    DWORD timeout_ms = 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout_ms, (int)sizeof(timeout_ms));
    Bytes packet = frame(0x63, 0, Bytes());
    for (int i = 0; i < PLC_COUNT; i++)
    {
        char address[32];
        snprintf(address, sizeof(address), "127.0.0.%d", 41 + i);
        sockaddr_in to = {};
        to.sin_family = AF_INET;
        to.sin_port = htons(44818);
        inet_pton(AF_INET, address, &to.sin_addr);
        sendto(sock, (const char*)packet.data(), (int)packet.size(), 0, (sockaddr*)&to,
               (int)sizeof(to));
        Bytes reply(512);
        int got = recv(sock, (char*)reply.data(), (int)reply.size(), 0);
        check(got > 60 && get(reply, 26, 2) == 0x0C && memcmp(&reply[36], &to.sin_addr, 4) == 0,
              "identity over UDP, with the PLC's own address");
    }
    closesocket(sock);
}
