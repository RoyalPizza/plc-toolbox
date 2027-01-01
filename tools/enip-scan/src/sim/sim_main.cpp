// enip-scan-sim.exe: pretend EtherNet/IP devices on this computer's loopback addresses, for
// testing enip-scan without hardware. Runs until Ctrl+C. Everything in it is made up.
//
//   enip-scan-sim.exe devices            six devices, port 44818:
//     127.0.0.2  healthy 1734-AENTR, 14 modules, ring normal
//     127.0.0.3  AENTR: slot 5 missing, thousands of open rejects, three safety module faults
//     127.0.0.4  AENTR: ring fault, half duplex, errors on port 2, 4 modules; its connection
//                counters only reset with Get_And_Clear
//     127.0.0.5  nothing there (a device that doesn't answer)
//     127.0.0.6  a drive: one port, no ring, no connection counters, no backplane
//     127.0.0.7  an 843ES safety encoder, errors on port 2
//     127.0.0.8  healthy AENTR that ignores the first session it is asked for, and refuses resets
//   enip-scan-sim.exe web                adapter web pages (login: admin / secret):
//     127.0.0.1:8081 no login   :8082 Basic       :8083 Digest
//              :8084 new password wanted   :8085 login form   :8086 redirects to https
//     port 8080 of the devices above: .2 Digest, .3 new password, .4 Basic, .8 no login
//   enip-scan-sim.exe stress [--many <n>] [--seed <n>]
//     n healthy AENTRs (200) from 127.0.1.1, and the hostile devices on 127.0.3.1 to .12
//     (SimFault in sim_device.hpp), which answer ListIdentity the same way
//   --print after devices or stress prints the devices.ini for them and quits
#include "log.hpp"
#include "sim/sim_device.hpp"
#include "sim/sim_web.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

constexpr int ENIP_PORT = 44818;
constexpr int WEB_PORT = 8080; // on the devices' own addresses
constexpr size_t HEADER_SIZE = 24;
constexpr size_t CONTEXT_AT = 12;
constexpr size_t CONTEXT_SIZE = 8;
constexpr uint32_t REGISTER_SESSION = 0x0065;
constexpr uint32_t UNREGISTER_SESSION = 0x0066;
constexpr uint32_t SEND_RR_DATA = 0x006F;
constexpr uint32_t LIST_IDENTITY = 0x0063;
constexpr uint32_t STATUS_BAD_COMMAND = 0x0001;
constexpr uint32_t STATUS_BAD_SESSION = 0x0064;
constexpr uint32_t UNCONNECTED_DATA = 0x00B2;
constexpr const char* WRONG_CONTEXT = "wrongctx";

constexpr int DEFAULT_MANY = 200;
constexpr int MAX_MANY = 500;
constexpr int HEALTHY_PER_SUBNET = 250;
constexpr uint32_t FIRST_HEALTHY_SERIAL = 0xC1000000;
constexpr uint32_t FIRST_HOSTILE_SERIAL = 0xBAD00000;
constexpr uint32_t FIRST_SESSION = 0x1000;
constexpr ULONGLONG DRIP_MS = 150;
constexpr ULONGLONG SLOW_MS = 700;
constexpr size_t FLOOD_BYTES = 256 * 1024;
constexpr int FLOOD_DATAGRAMS = 50;
constexpr size_t MAX_HTTP_REQUEST = 64 * 1024;
constexpr ULONGLONG CLOSE_WAIT_MS = 2000; // for the other side to close first
constexpr int WAITING_POLL_MS = 10;       // while an answer is being held back
constexpr int IDLE_POLL_MS = 1000;

struct HostileName
{
    SimFault fault;
    const char* name;
};
// In address order.
constexpr HostileName HOSTILE[] = {
    { SimFault::GARBAGE, "GARBAGE" }, { SimFault::HUGE_REPLY, "HUGE" },
    { SimFault::HANG, "HANG" },       { SimFault::DRIP, "DRIP" },
    { SimFault::SLAM, "SLAM" },       { SimFault::MUTATE, "MUTATE" },
    { SimFault::CUT_SHORT, "SHORT" }, { SimFault::WRONG, "WRONG" },
    { SimFault::FLOOD, "FLOOD" },     { SimFault::BAD_CIP, "BAD_CIP" },
    { SimFault::SLOW, "SLOW" },       { SimFault::RANDOM_CIP, "RANDOM_CIP" },
};
constexpr int HOSTILE_COUNT = (int)(sizeof(HOSTILE) / sizeof(HOSTILE[0]));

enum class PlaceKind
{
    DEVICE_TCP,
    DEVICE_UDP,
    WEB,
};

// An address and port that is answered.
struct Place
{
    PlaceKind kind = PlaceKind::DEVICE_TCP;
    SOCKET socket = INVALID_SOCKET;
    int device = -1;
    SimWebKind web = SimWebKind::NO_LOGIN;
    int port = 0;
};

struct Client
{
    SOCKET socket = INVALID_SOCKET;
    int place = 0;
    uint32_t session = 0;
    std::string received;
    std::string sending;
    size_t sent = 0;
    ULONGLONG send_at = 0; // not before this tick
    bool finished = false; // close once everything is sent
    ULONGLONG close_at = 0;
    bool closed = false;
};

static std::vector<SimDevice> devices;
static std::vector<Place> places;
static std::vector<Client> clients;
static uint32_t last_session = FIRST_SESSION;
static uint32_t random_state = 1;

static int print_usage();
static bool is_word(const char* argument, const char* word);
static void add_stress_devices(int many);
static std::string healthy_ip(int index);
static void print_stress_devices(int many);
static bool add_device_places();
static bool add_web_places();
static bool open_place(PlaceKind kind, const char* ip, int port, int device, SimWebKind web);
static void run();
static void accept_client(int place);
static void receive_from(Client& client);
static void handle_received(Client& client);
static void handle_enip(Client& client);
static void handle_web(Client& client);
static void send_to(Client& client);
static void close_client(Client& client);
static bool find_cip(const std::string& payload, std::string& request);
static std::string make_bad_cip(const std::string& request);
static std::string wrap_cip(const std::string& cip);
static std::string encapsulate(uint32_t command, uint32_t session, const std::string& context,
                               const std::string& payload, uint32_t status);
static void answer_datagram(const Place& place);
static uint32_t next_random();
static uint32_t random_below(uint32_t limit);
static std::string random_bytes(size_t count);
static void mutate(std::string& data);

int main(int count, char** arguments)
{
    bool stress = count > 1 && is_word(arguments[1], "stress");
    bool web = count > 1 && is_word(arguments[1], "web");
    bool plain = count > 1 && is_word(arguments[1], "devices");
    if (!stress && !web && !plain)
    {
        return print_usage();
    }
    bool print = false;
    int many = DEFAULT_MANY;
    for (int i = 2; i < count; i++)
    {
        bool has_next = i + 1 < count;
        if (is_word(arguments[i], "--print") && !web)
        {
            print = true;
        }
        else if (is_word(arguments[i], "--many") && has_next && stress)
        {
            many = atoi(arguments[++i]);
        }
        else if (is_word(arguments[i], "--seed") && has_next && stress)
        {
            random_state = (uint32_t)atoi(arguments[++i]) * 2654435761u | 1u;
        }
        else
        {
            return print_usage();
        }
    }
    if (many < 0 || many > MAX_MANY)
    {
        log_error("--many: 0 to %d", MAX_MANY);
        return 1;
    }
    if (print)
    {
        if (stress)
        {
            print_stress_devices(many);
        }
        else
        {
            sim_print_devices();
        }
        return 0;
    }

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        log_error("Winsock can't start");
        return 1;
    }
    if (stress)
    {
        add_stress_devices(many);
    }
    else if (plain)
    {
        sim_make_devices(devices);
    }
    if (!(web ? add_web_places() : add_device_places()))
    {
        WSACleanup();
        return 1;
    }

    if (stress)
    {
        log_output("%d healthy devices from 127.0.1.1, %d hostile on 127.0.3.1-%d. Ctrl+C stops.",
                   many, HOSTILE_COUNT, HOSTILE_COUNT);
    }
    else if (web)
    {
        log_output("web pages on 127.0.0.1:8081-8086 and 127.0.0.2, .3, .4, .8 port 8080. "
                   "Ctrl+C stops.");
    }
    else
    {
        log_output("devices on 127.0.0.2, .3, .4, .6, .7, .8 (port 44818); .5 is silent. "
                   "Ctrl+C stops.");
    }
    run();
    WSACleanup();
    return 1; // only reached when the sockets fail
}

static int print_usage()
{
    log_error("usage: enip-scan-sim devices [--print] | web | "
              "stress [--many <n>] [--seed <n>] [--print]");
    return 1;
}

static bool is_word(const char* argument, const char* word)
{
    return strcmp(argument, word) == 0;
}

static void add_stress_devices(int many)
{
    for (int i = 0; i < many; i++)
    {
        devices.push_back(sim_make_healthy(healthy_ip(i), FIRST_HEALTHY_SERIAL + (uint32_t)i));
    }
    for (int i = 0; i < HOSTILE_COUNT; i++)
    {
        SimDevice device = sim_make_healthy("127.0.3." + std::to_string(i + 1),
                                            FIRST_HOSTILE_SERIAL + (uint32_t)i);
        device.fault = HOSTILE[i].fault;
        devices.push_back(device);
    }
}

static std::string healthy_ip(int index)
{
    return "127.0." + std::to_string(1 + index / HEALTHY_PER_SUBNET) + "." +
           std::to_string(1 + index % HEALTHY_PER_SUBNET);
}

static void print_stress_devices(int many)
{
    log_output("[settings]\ntimeout_ms = 800\nslot_timeout_ms = 500\nthreads = 8\n"
               "read_modules = yes\ntrace = no\nfind_range = 127.0.3.1-127.0.3.20");
    for (int i = 0; i < HOSTILE_COUNT; i++)
    {
        log_output("\n[device]\nname = HOSTILE_%s\nip = 127.0.3.%d\nslots = 14", HOSTILE[i].name,
                   i + 1);
    }
    for (int i = 0; i < many; i++)
    {
        log_output("\n[device]\nname = STRESS_RACK_%03d\nip = %s\nslots = 14", i + 1,
                   healthy_ip(i).c_str());
    }
}

static bool add_device_places()
{
    for (int i = 0; i < (int)devices.size(); i++)
    {
        const char* ip = devices[i].ip.c_str();
        if (!open_place(PlaceKind::DEVICE_TCP, ip, ENIP_PORT, i, SimWebKind::NO_LOGIN) ||
            !open_place(PlaceKind::DEVICE_UDP, ip, ENIP_PORT, i, SimWebKind::NO_LOGIN))
        {
            return false;
        }
    }
    return true;
}

static bool add_web_places()
{
    struct WebPlace
    {
        const char* ip;
        int port;
        SimWebKind kind;
    };
    constexpr WebPlace WEB_PLACES[] = {
        { "127.0.0.1", 8081, SimWebKind::NO_LOGIN },
        { "127.0.0.1", 8082, SimWebKind::BASIC_LOGIN },
        { "127.0.0.1", 8083, SimWebKind::DIGEST_LOGIN },
        { "127.0.0.1", 8084, SimWebKind::PASSWORD_CHANGE },
        { "127.0.0.1", 8085, SimWebKind::LOGIN_FORM },
        { "127.0.0.1", 8086, SimWebKind::HTTPS_REDIRECT },
        { "127.0.0.2", WEB_PORT, SimWebKind::DIGEST_LOGIN },
        { "127.0.0.3", WEB_PORT, SimWebKind::PASSWORD_CHANGE },
        { "127.0.0.4", WEB_PORT, SimWebKind::BASIC_LOGIN },
        { "127.0.0.8", WEB_PORT, SimWebKind::NO_LOGIN },
    };
    for (const WebPlace& place : WEB_PLACES)
    {
        if (!open_place(PlaceKind::WEB, place.ip, place.port, -1, place.kind))
        {
            return false;
        }
    }
    return true;
}

static bool open_place(PlaceKind kind, const char* ip, int port, int device, SimWebKind web)
{
    bool udp = kind == PlaceKind::DEVICE_UDP;
    SOCKET handle = socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons((u_short)port);
    u_long nonblocking = 1;
    BOOL exclusive = TRUE; // another simulator already there is an error, not a silent share
    if (handle == INVALID_SOCKET || inet_pton(AF_INET, ip, &address.sin_addr) != 1 ||
        setsockopt(handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&exclusive,
                   sizeof(exclusive)) != 0 ||
        bind(handle, (const sockaddr*)&address, sizeof(address)) != 0 ||
        (!udp && listen(handle, SOMAXCONN) != 0) ||
        ioctlsocket(handle, FIONBIO, &nonblocking) != 0)
    {
        log_error("can't listen on %s port %d (Winsock error %d). Is a simulator already running?",
                  ip, port, WSAGetLastError());
        return false;
    }

    Place place;
    place.kind = kind;
    place.socket = handle;
    place.device = device;
    place.web = web;
    place.port = port;
    places.push_back(place);
    return true;
}

// One loop for everything: wait for a socket, or until a held-back answer is due.
static void run()
{
    std::vector<WSAPOLLFD> polls;
    for (;;)
    {
        ULONGLONG now = GetTickCount64();
        int timeout = IDLE_POLL_MS;
        polls.clear();
        for (const Place& place : places)
        {
            polls.push_back({ place.socket, POLLRDNORM, 0 });
        }
        for (const Client& client : clients)
        {
            bool sending = client.sent < client.sending.size();
            bool due = sending && now >= client.send_at;
            if ((sending && !due) || client.close_at != 0)
            {
                timeout = WAITING_POLL_MS;
            }
            polls.push_back({ client.socket, (SHORT)(POLLRDNORM | (due ? POLLWRNORM : 0)), 0 });
        }
        if (WSAPoll(polls.data(), (ULONG)polls.size(), timeout) < 0)
        {
            log_error("waiting for the sockets failed (Winsock error %d)", WSAGetLastError());
            return;
        }

        size_t client_count = clients.size(); // those accepted below were not polled
        now = GetTickCount64();
        for (size_t i = 0; i < client_count; i++)
        {
            Client& client = clients[i];
            if (polls[places.size() + i].revents != 0)
            {
                receive_from(client);
            }
            if (!client.closed)
            {
                handle_received(client);
                send_to(client);
            }
            if (client.close_at != 0 && now >= client.close_at)
            {
                close_client(client);
            }
        }
        for (int i = 0; i < (int)places.size(); i++)
        {
            if (polls[(size_t)i].revents == 0)
            {
                continue;
            }
            if (places[(size_t)i].kind == PlaceKind::DEVICE_UDP)
            {
                answer_datagram(places[(size_t)i]);
            }
            else
            {
                accept_client(i);
            }
        }
        for (size_t i = clients.size(); i > 0; i--)
        {
            if (clients[i - 1].closed)
            {
                clients.erase(clients.begin() + (ptrdiff_t)(i - 1));
            }
        }
    }
}

static void accept_client(int place)
{
    SOCKET handle = accept(places[(size_t)place].socket, nullptr, nullptr);
    if (handle == INVALID_SOCKET)
    {
        return;
    }
    int device = places[(size_t)place].device;
    if (device >= 0 && devices[(size_t)device].fault == SimFault::SLAM)
    {
        linger hard = { 1, 0 };
        setsockopt(handle, SOL_SOCKET, SO_LINGER, (const char*)&hard, sizeof(hard));
        closesocket(handle);
        return;
    }

    u_long nonblocking = 1;
    BOOL no_delay = TRUE;
    ioctlsocket(handle, FIONBIO, &nonblocking);
    setsockopt(handle, IPPROTO_TCP, TCP_NODELAY, (const char*)&no_delay, sizeof(no_delay));
    Client client;
    client.socket = handle;
    client.place = place;
    clients.push_back(client);
}

static void receive_from(Client& client)
{
    char buffer[16 * 1024];
    int got = recv(client.socket, buffer, sizeof(buffer), 0);
    if (got == 0 || (got < 0 && WSAGetLastError() != WSAEWOULDBLOCK))
    {
        close_client(client);
        return;
    }
    if (got > 0 && !client.finished)
    {
        client.received.append(buffer, (size_t)got);
    }
}

// One request at a time: the next waits until the answer to this one has gone.
static void handle_received(Client& client)
{
    size_t before = client.received.size() + 1;
    while (!client.closed && !client.finished && client.sending.empty() &&
           client.received.size() < before)
    {
        before = client.received.size();
        if (places[(size_t)client.place].kind == PlaceKind::WEB)
        {
            handle_web(client);
        }
        else
        {
            handle_enip(client);
        }
    }
}

static void handle_web(Client& client)
{
    size_t end = client.received.find("\r\n\r\n");
    if (end == std::string::npos)
    {
        if (client.received.size() > MAX_HTTP_REQUEST)
        {
            close_client(client);
        }
        return;
    }
    const Place& place = places[(size_t)client.place];
    client.sending = sim_web_answer(place.web, place.port, client.received.substr(0, end + 2));
    client.received.clear();
    client.finished = true;
}

static void handle_enip(Client& client)
{
    if (client.received.size() < HEADER_SIZE)
    {
        return;
    }
    size_t size = HEADER_SIZE + sim_get_u16(client.received, 2);
    if (client.received.size() < size)
    {
        return;
    }
    uint32_t command = sim_get_u16(client.received, 0);
    uint32_t handle =
        sim_get_u16(client.received, 4) | ((uint32_t)sim_get_u16(client.received, 6) << 16);
    std::string context = client.received.substr(CONTEXT_AT, CONTEXT_SIZE);
    std::string payload = client.received.substr(HEADER_SIZE, size - HEADER_SIZE);
    client.received.erase(0, size);

    SimDevice& device = devices[(size_t)places[(size_t)client.place].device];
    if (device.fault == SimFault::HANG)
    {
        return;
    }
    if (device.fault == SimFault::GARBAGE)
    {
        client.sending = random_bytes(1 + random_below(199));
        return;
    }

    std::string answer;
    if (command == REGISTER_SESSION)
    {
        if (device.ignore_sessions > 0)
        {
            device.ignore_sessions--; // the client gives up and tries again
            return;
        }
        client.session = ++last_session;
        answer = encapsulate(command, client.session, context, payload, 0);
    }
    else if (command == UNREGISTER_SESSION)
    {
        close_client(client);
        return;
    }
    else if (command == SEND_RR_DATA && (client.session == 0 || handle != client.session) &&
             device.fault == SimFault::NONE)
    {
        answer = encapsulate(command, handle, context, "", STATUS_BAD_SESSION);
    }
    else if (command == SEND_RR_DATA)
    {
        std::string request;
        std::string cip;
        if (!find_cip(payload, request) || !sim_answer(device, request, cip))
        {
            close_client(client);
            return;
        }
        if (device.fault == SimFault::BAD_CIP)
        {
            cip = make_bad_cip(request);
        }
        else if (device.fault == SimFault::RANDOM_CIP)
        {
            cip = random_bytes(random_below(600));
        }
        else if (device.fault == SimFault::CUT_SHORT)
        {
            cip.resize(random_below((uint32_t)cip.size()));
        }
        answer = encapsulate(command, client.session, context, wrap_cip(cip), 0);
    }
    else
    {
        answer = encapsulate(command, handle, context, "", STATUS_BAD_COMMAND);
    }

    switch (device.fault)
    {
        case SimFault::HUGE_REPLY:
            answer = encapsulate(command, client.session, context, "xx", 0);
            answer[2] = '\xFF';
            answer[3] = '\xFF';
            break;
        case SimFault::MUTATE:
            mutate(answer);
            break;
        case SimFault::WRONG:
            answer = encapsulate(command, client.session + 7, WRONG_CONTEXT,
                                 answer.substr(HEADER_SIZE), 0);
            break;
        case SimFault::FLOOD:
            answer += random_bytes(FLOOD_BYTES);
            break;
        case SimFault::SLOW:
            client.send_at = GetTickCount64() + SLOW_MS;
            break;
        case SimFault::NONE:
        case SimFault::GARBAGE:
        case SimFault::HANG:
        case SimFault::DRIP:
        case SimFault::SLAM:
        case SimFault::CUT_SHORT:
        case SimFault::BAD_CIP:
        case SimFault::RANDOM_CIP:
            break;
    }
    client.sending = answer;
}

static void send_to(Client& client)
{
    ULONGLONG now = GetTickCount64();
    if (client.sending.empty() || now < client.send_at)
    {
        return;
    }
    int device = places[(size_t)client.place].device;
    bool drip = device >= 0 && devices[(size_t)device].fault == SimFault::DRIP;
    size_t left = client.sending.size() - client.sent;
    int sent = send(client.socket, client.sending.data() + client.sent, drip ? 1 : (int)left, 0);
    if (sent < 0)
    {
        if (WSAGetLastError() != WSAEWOULDBLOCK)
        {
            close_client(client);
        }
        return;
    }
    client.sent += (size_t)sent;
    if (drip)
    {
        client.send_at = now + DRIP_MS;
    }
    if (client.sent < client.sending.size())
    {
        return;
    }

    client.sending.clear();
    client.sent = 0;
    if (client.finished)
    {
        // Closing with data still unread would reset the connection and lose the reply.
        shutdown(client.socket, SD_SEND);
        client.close_at = now + CLOSE_WAIT_MS;
    }
}

static void close_client(Client& client)
{
    if (!client.closed)
    {
        closesocket(client.socket);
        client.closed = true;
    }
}

// The unconnected data item of a SendRRData payload.
static bool find_cip(const std::string& payload, std::string& request)
{
    size_t at = 8; // interface handle, timeout, item count
    while (at + 4 <= payload.size())
    {
        size_t size = sim_get_u16(payload, at + 2);
        if (at + 4 + size > payload.size())
        {
            return false;
        }
        if (sim_get_u16(payload, at) == UNCONNECTED_DATA)
        {
            request = payload.substr(at + 4, size);
            return true;
        }
        at += 4 + size;
    }
    return false;
}

// Sizes inside the CIP reply that point far past its end.
static std::string make_bad_cip(const std::string& request)
{
    std::string out;
    sim_put_u8(out, (uint8_t)request[0] | 0x80u);
    sim_put_u8(out, 0);
    switch (random_below(4))
    {
        case 0: // 255 words of extended status, one given
            return out + "\x01\xFF\x01\x02";
        case 1: // a string length
            sim_put_u16(out, 0);
            sim_put_u16(out, 60000);
            return out + "abc";
        case 2: // an item count
            sim_put_u16(out, 0);
            sim_put_u16(out, 65535);
            return out + std::string(6, '\0');
        default: // a short string length
            sim_put_u16(out, 0);
            sim_put_u8(out, 250);
            return out + "short";
    }
}

static std::string wrap_cip(const std::string& cip)
{
    std::string out;
    sim_put_u32(out, 0); // interface handle
    sim_put_u16(out, 0); // timeout
    sim_put_u16(out, 2); // items: a null address, then the data
    sim_put_u32(out, 0);
    sim_put_u16(out, UNCONNECTED_DATA);
    sim_put_u16(out, (uint32_t)cip.size());
    return out + cip;
}

static std::string encapsulate(uint32_t command, uint32_t session, const std::string& context,
                               const std::string& payload, uint32_t status)
{
    std::string out;
    sim_put_u16(out, command);
    sim_put_u16(out, (uint32_t)payload.size());
    sim_put_u32(out, session);
    sim_put_u32(out, status);
    out += context;
    sim_put_u32(out, 0); // options
    return out + payload;
}

static void answer_datagram(const Place& place)
{
    char buffer[1500];
    sockaddr_in sender = {};
    int sender_size = sizeof(sender);
    int got = recvfrom(place.socket, buffer, sizeof(buffer), 0, (sockaddr*)&sender, &sender_size);
    if (got < (int)HEADER_SIZE)
    {
        return; // an error here is an earlier reply nobody was waiting for
    }
    std::string request(buffer, (size_t)got);
    if (sim_get_u16(request, 0) != LIST_IDENTITY)
    {
        return;
    }

    const SimDevice& device = devices[(size_t)place.device];
    std::string context = request.substr(CONTEXT_AT, CONTEXT_SIZE);
    std::string identity = sim_list_identity(device);
    std::string answer = encapsulate(LIST_IDENTITY, 0, context, identity, 0);
    int copies = 1;
    switch (device.fault)
    {
        case SimFault::NONE:
        case SimFault::SLOW:
        case SimFault::DRIP:
        case SimFault::HANG:
        case SimFault::SLAM:
            break;
        case SimFault::GARBAGE:
        case SimFault::RANDOM_CIP:
            answer = random_bytes(1 + random_below(599));
            break;
        case SimFault::HUGE_REPLY:
        case SimFault::BAD_CIP:
        {
            std::string bad;
            sim_put_u16(bad, 65535);
            sim_put_u16(bad, 0x000C);
            sim_put_u16(bad, 65000);
            answer = encapsulate(LIST_IDENTITY, 0, context, bad + identity.substr(6, 10), 0);
            break;
        }
        case SimFault::MUTATE:
            mutate(answer);
            break;
        case SimFault::CUT_SHORT:
            answer.resize(1 + random_below((uint32_t)answer.size() - 1));
            break;
        case SimFault::FLOOD:
            copies = FLOOD_DATAGRAMS;
            break;
        case SimFault::WRONG:
            answer = encapsulate(LIST_IDENTITY, 0, WRONG_CONTEXT, identity, 0);
            break;
    }
    for (int i = 0; i < copies; i++)
    {
        sendto(place.socket, answer.data(), (int)answer.size(), 0, (const sockaddr*)&sender,
               sender_size);
    }
}

// xorshift: the same seed gives the same bytes for the same requests.
static uint32_t next_random()
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

// 0 up to, not including, limit.
static uint32_t random_below(uint32_t limit)
{
    return limit == 0 ? 0 : next_random() % limit;
}

static std::string random_bytes(size_t count)
{
    std::string out(count, '\0');
    for (char& byte : out)
    {
        byte = (char)(next_random() >> 24);
    }
    return out;
}

static void mutate(std::string& data)
{
    uint32_t changes = 1 + random_below(4);
    for (uint32_t i = 0; i < changes; i++)
    {
        data[random_below((uint32_t)data.size())] = (char)(next_random() >> 24);
    }
}
