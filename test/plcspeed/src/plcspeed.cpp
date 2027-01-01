// plcspeed.exe: how fast a Logix processor hands over tags. Read only.
//
//     plcspeed <address> <DINT array> <elements> [--seconds <s>] [--connections <most>] [--check]
//
// Reads the elements of one array as separate tags, over 1, 2, 4 and 8 connections, then by the
// PLC's own tag numbers as the data logger does, then the whole array in blocks. Prints a table
// and adds it to plcspeed.csv beside the exe.
//
// It never writes: no write service is named here (build.bat checks), and guard_request stops the
// program before anything but a read would leave the computer.

#include "abcip.hpp"
#include "bulk.hpp"
#include "log.hpp"
#include "net.hpp"
#include "plc.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#pragma comment(lib, "winmm.lib") // timeBeginPeriod

constexpr int MOST_CONNECTIONS = 8;
constexpr int CONNECTION_STEPS[] = { 1, 2, 4, 8 };
constexpr int TAG_STEPS[] = { 100, 500, 1000, 5000, 10000 };
constexpr int MOST_TAGS = 10000;
constexpr int MOST_ELEMENTS = 2000000;
constexpr double DEFAULT_SECONDS = 3.0;
constexpr double MOST_SECONDS = 600.0;
constexpr DWORD CLOSE_WAIT_MS = 4000; // Windows ends a closed console's program after 5 s

constexpr int ENCAP_HEADER_SIZE = 24;
constexpr unsigned ENCAP_SEND_UNIT = 0x70; // the command that carries every read
constexpr int UNIT_SERVICE_AT = 22;        // where the CIP request starts in its data
constexpr unsigned SERVICE_READ_TAG = 0x4C;
constexpr unsigned SERVICE_MULTIPLE = 0x0A;
// Everything else that bulk reading and the questions about the processor send: it all only asks.
constexpr unsigned SERVICES_THAT_ASK[] = {
    SERVICE_READ_TAG, // on a template, its definition
    0x01,             // Get Attributes All
    0x03,             // Get Attribute List
    0x52,             // Read Tag Fragmented
    0x55,             // Get Instance Attribute List
};
constexpr int BY_ID_STEPS[] = { 1000, 10000 };
constexpr int BY_ID_LOOKUP_MS = 30000;
constexpr int CIP_PARTIAL = 0x06;   // the reply was full: what fits is there, ask for the rest
constexpr int BLOCK_ELEMENTS = 998; // DINTs in a 4000-byte connection's reply
constexpr int PATH_SIZE = 2 * MAX_NAME + 8;

enum class Waiting
{
    NOTHING,
    HEADER_SENT,
    REPLY,
    REPLY_ARRIVING,
};

// One connection, and the part of the tag list it reads.
struct Link
{
    Plc plc;
    bool open;

    // Round trips, from the packet trace.
    Waiting waiting;
    unsigned command;
    int64_t sent_us;
    int64_t arrived_us;

    int first;
    int end;
    int next;
    int slice; // tags in the request under way, 0 for none
};

struct Result
{
    const char* test;
    int connections;
    int tags;
    double seconds;
    int sweeps;
    int errors;
    std::string problem;
    std::vector<int> trips_us;
};

static Link links[MOST_CONNECTIONS];
static Link bulk_link; // the connection inside the bulk reader, for the packet trace
static bool bulk_running = false;
static std::vector<Tag> tags;
static std::vector<Result> results;
static std::vector<int> trips_us; // of the step under way
static std::vector<int> connects_us;
static Value values[MAX_TAGS];
static const char* address;
static const char* array_name;
static int elements;
static double step_seconds = DEFAULT_SECONDS;
static int most_connections = MOST_CONNECTIONS;
static bool check_values = false;
static volatile LONG stopping = 0;
static HANDLE closed_event;

static bool read_command_line(int argc, char** argv);
static BOOL WINAPI on_console_event(DWORD event);
static int64_t now_us();
static void trace(int sock, int sending, const unsigned char* data, int len);
static void guard_request(const unsigned char* request, int len);
static bool only_asks(unsigned service);
static void take_trip(Link& link);
static bool open_links(int count, std::string& problem);
static void close_links();
static void make_tags(int count);
static bool check_array();
static int read_block(int first, int count, const unsigned char** data, int* data_len);
static bool test_tags(int connections);
static Result run_tags(int connections, int count);
static Result run_by_id(int count);
static Result run_blocks();
static void print_processor();
static void print_connects();
static void print_result(const Result& result);
static int percentile_us(std::vector<int>& sorted, int percent);
static bool save_csv();

int main(int argc, char** argv)
{
    if (!read_command_line(argc, argv))
    {
        log_output("plcspeed <address> <DINT array> <elements> [--seconds <s>] "
                   "[--connections <most>] [--check]");
        log_output("  plcspeed 192.168.1.10/1/0 SpeedTest 10000");
        return 1;
    }
    closed_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(on_console_event, TRUE);
    timeBeginPeriod(1); // the first questions wait in 1 ms sleeps
    net_set_trace(trace);

    std::string problem;
    bool ready = open_links(1, problem);
    if (!ready)
    {
        log_error("%s", problem.c_str());
    }
    ready = ready && check_array();
    if (ready)
    {
        print_processor();
    }
    close_links();

    if (ready)
    {
        make_tags(std::min(elements, MOST_TAGS));
        log_output("%-7s %5s %7s %9s %10s %8s %8s %8s %8s %6s", "test", "conns", "tags",
                   "sweeps/s", "tags/s", "requests", "min ms", "mid ms", "max ms", "errors");
        for (int connections : CONNECTION_STEPS)
        {
            if (connections > most_connections || stopping || !test_tags(connections))
            {
                break;
            }
        }
        int last = 0;
        for (int step : BY_ID_STEPS)
        {
            int count = std::min(step, (int)tags.size());
            if (count != last && !stopping)
            {
                results.push_back(run_by_id(count));
                print_result(results.back());
            }
            last = count;
        }
        if (!stopping)
        {
            results.push_back(run_blocks());
            print_result(results.back());
        }
        print_connects();
        if (stopping)
        {
            log_output("Stopped early.");
        }
        ready = save_csv();
    }

    close_links();
    timeEndPeriod(1);
    SetEvent(closed_event);
    for (const Result& result : results)
    {
        ready = ready && result.errors == 0 && result.problem.empty();
    }
    return ready ? 0 : 1;
}

static bool read_command_line(int argc, char** argv)
{
    if (argc < 4)
    {
        return false;
    }
    address = argv[1];
    array_name = argv[2];
    elements = atoi(argv[3]);
    for (int i = 4; i < argc; i++)
    {
        if (strcmp(argv[i], "--check") == 0)
        {
            check_values = true;
        }
        else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc)
        {
            step_seconds = atof(argv[++i]);
        }
        else if (strcmp(argv[i], "--connections") == 0 && i + 1 < argc)
        {
            most_connections = atoi(argv[++i]);
        }
        else
        {
            return false;
        }
    }
    // The name needs room for an index after it.
    return elements > 0 && elements <= MOST_ELEMENTS && step_seconds > 0.0 &&
           step_seconds <= MOST_SECONDS && most_connections > 0 && strlen(array_name) > 0 &&
           strlen(array_name) < MAX_NAME - 16 && strlen(address) < MAX_ADDRESS;
}

// Runs on a thread of Windows' own. Only asks: the test loop finishes its requests and closes the
// connections, which a processor has few of.
static BOOL WINAPI on_console_event(DWORD event)
{
    InterlockedExchange(&stopping, 1);
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
    {
        WaitForSingleObject(closed_event, CLOSE_WAIT_MS);
    }
    return TRUE;
}

static int64_t now_us()
{
    LARGE_INTEGER frequency;
    LARGE_INTEGER now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return now.QuadPart / frequency.QuadPart * 1000000 +
           now.QuadPart % frequency.QuadPart * 1000000 / frequency.QuadPart;
}

// ---------------------------------------------------------------------------
//  The packet trace: times every round trip, and lets nothing but reads out.
// ---------------------------------------------------------------------------

static void trace(int sock, int sending, const unsigned char* data, int len)
{
    Link* link = nullptr;
    for (Link& candidate : links)
    {
        if (candidate.plc.state != nullptr && candidate.plc.sock == sock)
        {
            link = &candidate;
        }
    }
    if (link == nullptr && bulk_running)
    {
        link = &bulk_link;
    }
    if (link == nullptr)
    {
        return;
    }

    if (!sending)
    {
        link->waiting = Waiting::REPLY_ARRIVING;
        link->arrived_us = now_us();
        return;
    }
    // The driver sends a header and then, separately, its data.
    if (link->waiting == Waiting::HEADER_SENT)
    {
        if (link->command == ENCAP_SEND_UNIT)
        {
            guard_request(data + UNIT_SERVICE_AT, len - UNIT_SERVICE_AT);
        }
        link->waiting = Waiting::REPLY;
        link->sent_us = now_us();
        return;
    }
    take_trip(*link);
    bool has_data = len == ENCAP_HEADER_SIZE && (data[2] != 0 || data[3] != 0);
    link->command = (unsigned)data[0] | ((unsigned)data[1] << 8);
    link->waiting = has_data ? Waiting::HEADER_SENT : Waiting::NOTHING;
}

// Ends the program rather than let a request through that could change something.
static void guard_request(const unsigned char* request, int len)
{
    bool allowed = len >= 2 && (only_asks(request[0]) || request[0] == SERVICE_MULTIPLE);
    if (allowed && request[0] == SERVICE_MULTIPLE)
    {
        int list = 2 + request[1] * 2;
        allowed = list + 2 <= len;
        int count = allowed ? request[list] | (request[list + 1] << 8) : 0;
        for (int i = 0; i < count && allowed; i++)
        {
            int entry = list + 2 + 2 * i;
            int at = entry + 2 <= len ? list + (request[entry] | (request[entry + 1] << 8)) : len;
            allowed = at < len && only_asks(request[at]);
        }
    }
    if (!allowed)
    {
        log_error("a request that is not a read was about to be sent; stopping");
        ExitProcess(2);
    }
}

static bool only_asks(unsigned service)
{
    for (unsigned known : SERVICES_THAT_ASK)
    {
        if (service == known)
        {
            return true;
        }
    }
    return false;
}

// Keeps the round trip that has just ended, if one has.
static void take_trip(Link& link)
{
    if (link.waiting == Waiting::REPLY_ARRIVING)
    {
        trips_us.push_back((int)(link.arrived_us - link.sent_us));
        link.waiting = Waiting::NOTHING;
    }
}

// ---------------------------------------------------------------------------
//  Connections and the array.
// ---------------------------------------------------------------------------

// Opens them one after another, timing each. On failure the ones already open stay open.
static bool open_links(int count, std::string& problem)
{
    for (int i = 0; i < count; i++)
    {
        Link& link = links[i];
        if (link.open)
        {
            continue;
        }
        link = {};
        link.plc.sock = -1;
        link.plc.protocol = PROTO_ABCIP;
        snprintf(link.plc.name, sizeof(link.plc.name), "connection %d", i + 1);
        snprintf(link.plc.address, sizeof(link.plc.address), "%s", address);

        int64_t start = now_us();
        int result = abcip_connect_begin(&link.plc);
        while (result == 0)
        {
            SwitchToThread();
            result = abcip_connect_poll(&link.plc);
        }
        if (result < 0)
        {
            problem = plc_last_error();
            return false;
        }
        connects_us.push_back((int)(now_us() - start));
        link.open = true;
    }
    return true;
}

static void close_links()
{
    for (Link& link : links)
    {
        if (link.open)
        {
            abcip_disconnect(&link.plc);
            link.open = false;
        }
    }
}

static void make_tags(int count)
{
    tags.resize((size_t)count);
    for (int i = 0; i < count; i++)
    {
        snprintf(tags[i].name, sizeof(tags[i].name), "%s[%d]", array_name, i);
        tags[i].type = TAG_DINT;
    }
}

// Reads count elements from first on. Returns the CIP status, or -1 if the connection broke.
static int read_block(int first, int count, const unsigned char** data, int* data_len)
{
    char name[MAX_NAME];
    unsigned char request[PATH_SIZE + 4];
    snprintf(name, sizeof(name), "%s[%d]", array_name, first);
    int path_len = abcip_build_tag_path(name, request + 2, PATH_SIZE);
    if (path_len < 0)
    {
        return -1;
    }
    request[0] = SERVICE_READ_TAG;
    request[1] = (unsigned char)(path_len / 2);
    request[2 + path_len] = (unsigned char)(count & 0xFF);
    request[3 + path_len] = (unsigned char)(count >> 8);

    // Without sleeping between looks, like the tag test: a sleep of 1 ms would be most of the time.
    if (abcip_request_begin(&links[0].plc, request, 4 + path_len) < 0)
    {
        return -1;
    }
    int status = 0;
    unsigned extended = 0;
    int ready = 0;
    while (ready == 0)
    {
        ready = abcip_request_poll(&links[0].plc, &status, &extended, data, data_len);
    }
    return ready < 0 ? -1 : status;
}

// Is it there, is it DINTs, and is it as long as was said? A shorter one is used as it is.
static bool check_array()
{
    const unsigned char* data = nullptr;
    int len = 0;
    if (read_block(0, 1, &data, &len) != 0)
    {
        log_error("can't read %s[0]: %s", array_name, plc_last_error());
        return false;
    }
    Value value;
    if (len < 2 ||
        abcip_decode_value((unsigned)(data[0] | (data[1] << 8)), data + 2, len - 2, TAG_DINT,
                           &value) < 0 ||
        len != 6)
    {
        log_error("%s is not an array of DINT", array_name);
        return false;
    }

    int readable = 0;      // an index that answers
    int beyond = elements; // one that does not, or the end of what was asked for
    int probe = elements - 1;
    while (readable + 1 < beyond)
    {
        int status = read_block(probe, 1, &data, &len);
        if (status < 0)
        {
            log_error("%s", plc_last_error());
            return false;
        }
        (status == 0 ? readable : beyond) = probe;
        probe = readable + (beyond - readable) / 2;
    }
    if (readable + 1 < elements)
    {
        log_output("The array has %d elements, not %d. Using those.", readable + 1, elements);
        elements = readable + 1;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  The tests.
// ---------------------------------------------------------------------------

// False if the processor would not take that many connections.
static bool test_tags(int connections)
{
    int last = 0;
    for (int step : TAG_STEPS)
    {
        int count = std::min(step, (int)tags.size());
        if (count == last || stopping)
        {
            continue;
        }
        last = count;

        // Opened again after a step that lost one.
        std::string problem;
        if (!open_links(connections, problem))
        {
            log_output("%d connections: not possible. %s", connections, problem.c_str());
            close_links();
            return false;
        }
        results.push_back(run_tags(connections, count));
        print_result(results.back());
        if (!results.back().problem.empty())
        {
            close_links();
        }
    }
    close_links();
    return true;
}

// Every connection reads its share over and over; a sweep is done when all shares are in.
static Result run_tags(int connections, int count)
{
    Result result = { .test = "tags", .connections = connections, .tags = count };
    for (int i = 0; i < connections; i++)
    {
        links[i].first = (int)((int64_t)count * i / connections);
        links[i].end = (int)((int64_t)count * (i + 1) / connections);
        links[i].next = links[i].first;
        links[i].slice = 0;
        links[i].waiting = Waiting::NOTHING;
    }
    trips_us.clear();

    int64_t start = now_us();
    int64_t finish = start + (int64_t)(step_seconds * 1e6);
    int64_t swept = start;
    bool running = true;
    while (running)
    {
        bool in_flight = false;
        bool all_read = true;
        for (int i = 0; i < connections; i++)
        {
            Link& link = links[i];
            bool failed = false;
            if (link.slice > 0)
            {
                int ready = abcip_poll_read(&link.plc, &tags[link.next], link.slice, values);
                failed = ready < 0;
                if (ready == 1)
                {
                    for (int k = 0; k < link.slice; k++)
                    {
                        bool right =
                            values[k].good && (!check_values || values[k].i == link.next + k);
                        result.errors += right ? 0 : 1;
                    }
                    link.next += link.slice;
                    link.slice = 0;
                }
            }
            // After an error or Ctrl+C nothing new is asked, and what is on its way is waited for.
            if (link.slice == 0 && link.next < link.end && result.errors == 0 && !stopping)
            {
                link.slice = std::min(link.end - link.next, MAX_TAGS);
                failed = abcip_poll_begin(&link.plc, &tags[link.next], link.slice) < 0;
            }
            if (failed)
            {
                result.errors++;
                result.problem = plc_last_error();
                link.slice = 0;
            }
            in_flight = in_flight || link.slice > 0;
            all_read = all_read && link.next >= link.end;
        }
        if (in_flight)
        {
            SwitchToThread();
            continue;
        }

        if (!all_read || result.errors > 0)
        {
            break;
        }
        result.sweeps++;
        swept = now_us();
        running = swept < finish && !stopping;
        for (int i = 0; i < connections && running; i++)
        {
            links[i].next = links[i].first;
        }
    }

    for (int i = 0; i < connections; i++)
    {
        take_trip(links[i]);
    }
    if (result.errors > 0 && result.problem.empty())
    {
        result.problem = check_values ? "a value was missing or wrong" : "a value was missing";
    }
    result.seconds = (double)(swept - start) / 1e6;
    result.trips_us = trips_us;
    return result;
}

// The elements as separate tags once more, the way the data logger reads: by the number the PLC
// gives the tag, with its change markers asked for in every message. Backwards, because the reader
// would join neighbours into one block.
static Result run_by_id(int count)
{
    Result result = { .test = "by ID", .connections = 1, .tags = count };
    bulk_link = {};
    bulk_running = true;
    Bulk* bulk = bulk_create("bulk", address);
    for (int i = count - 1; i >= 0; i--)
    {
        bulk_add(bulk, tags[i].name, MIN_PERIOD_MS);
    }

    int64_t asked = now_us();
    while (bulk_status(bulk).state != BulkState::READING && !stopping &&
           now_us() - asked < BY_ID_LOOKUP_MS * 1000LL)
    {
        bulk_tick(bulk);
        bulk_wait(&bulk, 1, 1);
    }
    int64_t lookup_us = now_us() - asked;

    trips_us.clear();
    bulk_link.waiting = Waiting::NOTHING;
    int64_t start = now_us();
    int64_t finish = start + (int64_t)(step_seconds * 1e6);
    int64_t swept = start;
    int updated = 0;
    bool reading = bulk_status(bulk).state == BulkState::READING;
    while (reading && !stopping && result.errors == 0 && swept < finish)
    {
        bulk_tick(bulk);
        for (const BulkEvent& event : bulk_events(bulk))
        {
            if (event.kind != BulkEventKind::UPDATED)
            {
                continue;
            }
            const BulkValue& value =
                bulk_leaves(bulk)[bulk_requests(bulk)[event.request].first_leaf].value;
            bool right =
                value.good && (!check_values || value.integer == count - 1 - event.request);
            result.errors += right ? 0 : 1;
            updated++;
            if (updated == count)
            {
                updated = 0;
                result.sweeps++;
                swept = now_us();
            }
        }
        reading = bulk_status(bulk).state == BulkState::READING;
    }
    int busy_percent = bulk_status(bulk).busy_percent;

    if (!reading && !stopping)
    {
        result.errors++;
        result.problem = bulk_status(bulk).error.empty() ? "the tags could not be looked up"
                                                         : bulk_status(bulk).error;
    }
    else if (result.errors > 0)
    {
        result.problem = "a value was missing or wrong";
    }
    else
    {
        log_output("        %d tags looked up in %.0f ms; read by %s", count, lookup_us / 1000.0,
                   bulk_status(bulk).by_name ? "NAME, this PLC allows no better" : "ID");
        if (busy_percent < 100)
        {
            log_output("        held back to %d sweeps a second by the reader, %d%% busy at that",
                       1000 / MIN_PERIOD_MS, busy_percent);
        }
    }
    take_trip(bulk_link);
    bulk_destroy(bulk);
    bulk_running = false;
    result.seconds = (double)(swept - start) / 1e6;
    result.trips_us = trips_us;
    return result;
}

// Two things only a real processor can tell: whether it gives its change markers, and what its
// status says in each position of the key. No serial number: this may end up in a public repo.
static void print_processor()
{
    const unsigned char identity[] = { 0x01, 2, 0x20, 0x01, 0x24, 1 };
    const unsigned char markers[] = { 0x03, 3, 0x20, 0xAC, 0x25, 0, 1, 0, 5,  0,
                                      1,    0, 2,    0,    3,    0, 4, 0, 10, 0 };
    const unsigned char* data = nullptr;
    int len = 0;
    unsigned extended = 0;
    int status =
        abcip_request(&links[0].plc, identity, (int)sizeof(identity), &extended, &data, &len);
    if (status == 0 && len >= 10)
    {
        unsigned word = (unsigned)data[8] | ((unsigned)data[9] << 8);
        unsigned detail = (word >> 4) & 0x0F;
        const char* mode = (word & 0x0C00) != 0 || detail == 5 ? "faulted"
                           : detail == 6                       ? "running"
                           : detail == 7                       ? "program mode"
                                                               : "a state we do not know";
        log_output("Firmware %d.%d. Status word 0x%04X, which we read as: %s.", data[6], data[7],
                   word, mode);
    }
    else
    {
        log_output("It does not say what it is (status 0x%02X).", status);
    }

    status = abcip_request(&links[0].plc, markers, (int)sizeof(markers), &extended, &data, &len);
    log_output("Change markers (class 0xAC): %s (status 0x%02X, %d bytes).",
               status == 0      ? "yes"
               : status == 0x10 ? "locked by CPU Lock"
                                : "NO, so tags are read by name",
               status, status == 0 ? len : 0);
    links[0].waiting = Waiting::NOTHING;
}

// The whole array on one connection, as many elements a request as its reply has room for.
static Result run_blocks()
{
    Result result = { .test = "blocks", .connections = 1, .tags = elements };
    if (!open_links(1, result.problem))
    {
        result.errors = 1;
        return result;
    }
    links[0].waiting = Waiting::NOTHING;
    trips_us.clear();

    int block = BLOCK_ELEMENTS;
    int at = 0;
    int64_t start = now_us();
    int64_t finish = start + (int64_t)(step_seconds * 1e6);
    int64_t swept = start;
    while (!stopping)
    {
        const unsigned char* data = nullptr;
        int len = 0;
        int asked = std::min(block, elements - at);
        int status = read_block(at, asked, &data, &len);
        int got = (len - 2) / (int)sizeof(int32_t);
        bool whole = status == 0 && len == 2 + asked * (int)sizeof(int32_t);
        bool part = status == CIP_PARTIAL && got > 0 && got < asked;
        if (!whole && !part)
        {
            result.errors++;
            result.problem =
                status == 0 ? "a reply held the wrong number of values" : plc_last_error();
            break;
        }
        for (int i = 0; i < got; i++)
        {
            int32_t value;
            memcpy(&value, data + 2 + i * (int)sizeof(value), sizeof(value));
            result.errors += check_values && value != at + i ? 1 : 0;
        }
        if (result.errors > 0)
        {
            result.problem = "a value was wrong";
            break;
        }
        block = part ? got : block; // a small connection: ask for what fits from now on
        at += got;
        if (at < elements)
        {
            continue;
        }
        at = 0;
        result.sweeps++;
        swept = now_us();
        if (swept >= finish)
        {
            break;
        }
    }
    take_trip(links[0]);
    close_links();
    result.seconds = (double)(swept - start) / 1e6;
    result.trips_us = trips_us;
    return result;
}

// ---------------------------------------------------------------------------
//  Results.
// ---------------------------------------------------------------------------

static int percentile_us(std::vector<int>& sorted, int percent)
{
    return sorted.empty() ? 0 : sorted[(sorted.size() - 1) * (size_t)percent / 100];
}

static void print_connects()
{
    std::sort(connects_us.begin(), connects_us.end());
    log_output("Connecting, %d times: min %.1f ms, mid %.1f ms, max %.1f ms",
               (int)connects_us.size(), percentile_us(connects_us, 0) / 1000.0,
               percentile_us(connects_us, 50) / 1000.0, percentile_us(connects_us, 100) / 1000.0);
}

static void print_result(const Result& result)
{
    std::vector<int> trips = result.trips_us;
    std::sort(trips.begin(), trips.end());
    double rate = result.seconds > 0.0 ? result.sweeps / result.seconds : 0.0;
    log_output("%-7s %5d %7d %9.1f %10.0f %8d %8.2f %8.2f %8.2f %6d", result.test,
               result.connections, result.tags, rate, rate * result.tags, (int)trips.size(),
               percentile_us(trips, 0) / 1000.0, percentile_us(trips, 50) / 1000.0,
               percentile_us(trips, 100) / 1000.0, result.errors);
    if (!result.problem.empty())
    {
        log_output("        stopped: %s", result.problem.c_str());
    }
}

// No address and no tag name: the file may end up in a public repo.
static bool save_csv()
{
    wchar_t path[MAX_PATH_CHARS];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH_CHARS);
    wchar_t* slash = length > 0 && length < MAX_PATH_CHARS ? wcsrchr(path, L'\\') : nullptr;
    if (slash == nullptr)
    {
        log_error("can't tell where the exe is, so plcspeed.csv was not saved");
        return false;
    }
    std::wstring file_path = std::wstring(path, slash + 1) + L"plcspeed.csv";

    FILE* file = _wfopen(file_path.c_str(), L"ab");
    if (file == nullptr)
    {
        log_error("can't write plcspeed.csv; is it open in Excel?");
        return false;
    }
    fseek(file, 0, SEEK_END);
    bool ok = true;
    if (ftell(file) == 0)
    {
        ok = fprintf(file, "time,test,connections,tags,seconds,sweeps,sweeps_per_s,tags_per_s,"
                           "requests,min_ms,median_ms,max_ms,errors\n") > 0;
    }
    SYSTEMTIME now;
    GetLocalTime(&now);
    for (const Result& result : results)
    {
        std::vector<int> trips = result.trips_us;
        std::sort(trips.begin(), trips.end());
        double rate = result.seconds > 0.0 ? result.sweeps / result.seconds : 0.0;
        ok = fprintf(file,
                     "%04d-%02d-%02d %02d:%02d,%s,%d,%d,%.3f,%d,%.2f,%.0f,%d,%.3f,%.3f,%.3f,%d\n",
                     now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, result.test,
                     result.connections, result.tags, result.seconds, result.sweeps, rate,
                     rate * result.tags, (int)trips.size(), percentile_us(trips, 0) / 1000.0,
                     percentile_us(trips, 50) / 1000.0, percentile_us(trips, 100) / 1000.0,
                     result.errors) > 0 &&
             ok;
    }
    ok = fclose(file) == 0 && ok;
    if (!ok)
    {
        log_error("can't write all of plcspeed.csv");
        return false;
    }
    log_output("Added to plcspeed.csv beside the exe.");
    return true;
}
