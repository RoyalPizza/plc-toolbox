#include "profinet.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

// Cyclic PROFINET data has the same Ethernet type and there can be thousands of its frames a
// second, so only DCP's frame ids come through. Behind a VLAN tag they can't be told apart.
constexpr const char* FILTER = "(ether proto 0x8892 and ether[14:2] >= 0xfefc) or arp or "
                               "(vlan and ether proto 0x8892)";
constexpr int FRAMES_A_TICK = 2000;

// DCP, docs/protocol-profinet.md section 2.
constexpr uint16_t FRAME_GET_SET = 0xFEFD;
constexpr uint16_t FRAME_IDENTIFY_ANSWER = 0xFEFF;
constexpr uint8_t SERVICE_GET = 3;
constexpr uint8_t SERVICE_SET = 4;
constexpr uint8_t TYPE_REQUEST = 0;
constexpr uint8_t TYPE_ANSWER = 1;
constexpr uint8_t TYPE_UNSUPPORTED = 5;
constexpr int DCP_HEADER = 12;
constexpr uint8_t OPTION_IP = 1;
constexpr uint8_t SUBOPTION_IP_PARAMETER = 2;
constexpr uint8_t OPTION_DEVICE = 2;
constexpr uint8_t SUBOPTION_NAME = 2;
constexpr uint8_t OPTION_CONTROL = 5;
constexpr uint8_t SUBOPTION_SIGNAL = 3;
constexpr uint8_t SUBOPTION_RESPONSE = 4;
constexpr uint16_t QUALIFIER_TEMPORARY = 0;
constexpr uint16_t QUALIFIER_PERMANENT = 1;
constexpr uint16_t SIGNAL_FLASH_ONCE = 0x0100;

constexpr int64_t ASK_AT_MS[] = { 0, 1000, 2000 };
constexpr int64_t FIND_MS = 3600;  // devices spread their answers over 1.3 s
constexpr int64_t CHECK_MS = 1700; // as much after one question
constexpr int64_t ARP_EVERY_MS = 400;
constexpr int64_t ANSWER_MS = 5000; // some devices answer only when the value is stored
constexpr int64_t READ_EVERY_MS = 1000;
constexpr int READ_TRIES = 8;

constexpr int64_t RECORD_ANSWER_MS = 1000;
constexpr int RECORD_TRIES = 3;
constexpr int PACKETS_A_TICK = 200;
constexpr int MAX_PORTS = 64;

constexpr size_t MAX_NAME_LEN = 240;
constexpr size_t MAX_LABEL_LEN = 63;

// What is read of a device, in this order; then its ports, two records each, until there is none.
constexpr struct
{
    uint16_t subslot;
    uint16_t index;
} RECORDS[] = {
    { 1, PN_RECORD_IM0 },
    { 1, PN_RECORD_IM1 },
    { 1, PN_RECORD_IM3 },
    { PN_SUBSLOT_INTERFACE, PN_RECORD_INTERFACE },
};
constexpr int RECORD_COUNT = 4;

struct Profinet
{
    RawEthernet* raw = nullptr;
    RawAdapter adapter;
    PnTrace trace = nullptr;
    std::vector<PnDevice> devices;
    uint32_t transaction = 0;
    bool send_failed = false;

    bool finding = false;
    int64_t find_ms = 0;
    int asked = 0;

    PnChange change;
    int64_t step_ms = 0;      // when the change's step began
    int64_t next_send_ms = 0; // of ARP, or of reading back
    int tries = 0;
    uint32_t set_transaction = 0;
    uint32_t get_transaction = 0;
    bool taken = false; // somebody else has the name or the address
    std::string taken_by;
    bool no_answer = false; // to the Set

    SOCKET udp = INVALID_SOCKET;
    std::vector<MacAddress> to_read;
    int record = 0; // which of the first one in to_read
    int record_tries = 0;
    int64_t record_ms = 0;
    bool record_waiting = false;
    std::string record_error; // the first one
    PnReadRequest request;
};

static int64_t now_ms();
static void send_frame(Profinet* pn, const uint8_t* frame, int len);
static void send_identify(Profinet* pn);
static void send_get(Profinet* pn);
static void send_set(Profinet* pn);
static void receive(Profinet* pn);
static void take_identify(Profinet* pn, const uint8_t* frame, int len);
static void take_get_set(Profinet* pn, const uint8_t* frame, const uint8_t* dcp, int len);
static void take_set_answer(Profinet* pn, const uint8_t* dcp, int len);
static void step_find(Profinet* pn);
static void step_change(Profinet* pn);
static void read_back(Profinet* pn, const DcpDevice& now);
static void end_change(Profinet* pn, PnChangeState state, const std::string& text);
static bool begin_change(Profinet* pn, const MacAddress& mac, PnChangeKind kind,
                         std::string& error);
static void step_details(Profinet* pn);
static void send_record_request(Profinet* pn, const PnDevice& device);
static bool take_record(Profinet* pn, PnDevice& device, const PnReadAnswer& answer);
static void next_record(Profinet* pn, PnDevice& device, bool refused);
static void end_details(Profinet* pn, PnDevice& device);
static std::string set_error_text(uint8_t error);
static std::string device_text(const DcpDevice& device);
static PnDevice* find_device(Profinet* pn, const MacAddress& mac);
static bool same_text(const std::string& a, const std::string& b);
static std::string lower(const std::string& text);
static void put16(uint8_t* at, uint16_t value);
static void put32(uint8_t* at, uint32_t value);
static uint16_t get16(const uint8_t* at);
static uint32_t get32(const uint8_t* at);

Profinet* profinet_open(const RawAdapter& adapter, std::string& error)
{
    RawEthernet* raw = raw_ethernet_create(adapter.guid, FILTER, error);
    if (raw == nullptr)
    {
        return nullptr;
    }
    Profinet* pn = new Profinet;
    pn->raw = raw;
    pn->adapter = adapter;
    pn->transaction = (uint32_t)GetTickCount64() << 8; // answers to an earlier run are not ours
    return pn;
}

void profinet_close(Profinet* pn)
{
    if (pn == nullptr)
    {
        return;
    }
    if (pn->udp != INVALID_SOCKET)
    {
        closesocket(pn->udp);
    }
    raw_ethernet_destroy(pn->raw);
    delete pn;
}

void profinet_set_trace(Profinet* pn, PnTrace trace)
{
    pn->trace = trace;
}

void profinet_tick(Profinet* pn)
{
    receive(pn);
    step_find(pn);
    step_change(pn);
    step_details(pn);
}

const std::vector<PnDevice>& profinet_devices(const Profinet* pn)
{
    return pn->devices;
}

// ---------------------------------------------------------------------------
//  Finding.
// ---------------------------------------------------------------------------

void profinet_find(Profinet* pn)
{
    for (PnDevice& device : pn->devices)
    {
        device.answered = false;
    }
    pn->finding = true;
    pn->find_ms = now_ms();
    pn->asked = 0;
    step_find(pn);
}

bool profinet_finding(const Profinet* pn)
{
    return pn->finding;
}

bool profinet_send_failed(const Profinet* pn)
{
    return pn->send_failed;
}

static void step_find(Profinet* pn)
{
    if (!pn->finding)
    {
        return;
    }
    int64_t gone_ms = now_ms() - pn->find_ms;
    if (pn->asked < (int)std::size(ASK_AT_MS) && gone_ms >= ASK_AT_MS[pn->asked])
    {
        send_identify(pn);
        pn->asked++;
    }
    pn->finding = gone_ms < FIND_MS;
}

static void send_identify(Profinet* pn)
{
    uint8_t frame[FRAME_MIN_LEN];
    frame_build_dcp_identify(frame, pn->adapter.mac, ++pn->transaction);
    send_frame(pn, frame, FRAME_MIN_LEN);
}

static void send_frame(Profinet* pn, const uint8_t* frame, int len)
{
    if (pn->trace != nullptr)
    {
        pn->trace(true, frame, len);
    }
    pn->send_failed = !raw_ethernet_send(pn->raw, frame, len);
}

static void receive(Profinet* pn)
{
    uint8_t frame[2048];
    for (int i = 0; i < FRAMES_A_TICK; i++)
    {
        int len = raw_ethernet_receive(pn->raw, frame, sizeof(frame));
        if (len <= 0)
        {
            return;
        }
        MacAddress mac;
        uint32_t ip = 0;
        const PnChange& change = pn->change;
        if (frame_parse_arp_sender(frame, len, mac, ip))
        {
            bool other = mac != change.mac && mac != pn->adapter.mac;
            if (change.state == PnChangeState::CHECKING && change.kind == PnChangeKind::IP &&
                ip == change.ip && other)
            {
                pn->taken = true;
                pn->taken_by = frame_mac_text(mac);
            }
            continue;
        }
        int dcp_len = 0;
        const uint8_t* dcp = frame_payload(frame, len, TYPE_PROFINET, dcp_len);
        if (dcp == nullptr || dcp_len < DCP_HEADER || get16(dcp) < FRAME_GET_SET - 1)
        {
            continue;
        }
        if (std::equal(pn->adapter.mac.begin(), pn->adapter.mac.end(), frame + 6))
        {
            continue; // our own, which Npcap hands back
        }
        if (pn->trace != nullptr)
        {
            pn->trace(false, frame, len);
        }
        if (get16(dcp) == FRAME_IDENTIFY_ANSWER)
        {
            take_identify(pn, frame, len);
        }
        else if (get16(dcp) == FRAME_GET_SET)
        {
            take_get_set(pn, frame, dcp, dcp_len);
        }
    }
}

// Also those to another computer's question: they are just as true.
static void take_identify(Profinet* pn, const uint8_t* frame, int len)
{
    DcpDevice found;
    if (!frame_parse_dcp_response(frame, len, found))
    {
        return;
    }
    PnDevice* device = find_device(pn, found.mac);
    if (device == nullptr)
    {
        pn->devices.push_back(PnDevice());
        device = &pn->devices.back();
    }
    device->dcp = found;
    device->answered = true;

    const PnChange& change = pn->change;
    if (change.state != PnChangeState::CHECKING || found.mac == change.mac)
    {
        return;
    }
    bool same_name =
        change.kind == PnChangeKind::NAME && same_text(found.station_name, change.name);
    bool same_ip = change.kind == PnChangeKind::IP && found.ip == change.ip;
    if (same_name || same_ip)
    {
        pn->taken = true;
        pn->taken_by = device_text(found);
    }
}

// ---------------------------------------------------------------------------
//  Changing one device.
// ---------------------------------------------------------------------------

bool profinet_set_name(Profinet* pn, const MacAddress& mac, const std::string& name,
                       std::string& error)
{
    std::string advice;
    error = pn_name_problem(name, advice);
    if (!error.empty() || !begin_change(pn, mac, PnChangeKind::NAME, error))
    {
        return false;
    }
    pn->change.name = name;
    send_identify(pn);
    return true;
}

bool profinet_set_ip(Profinet* pn, const MacAddress& mac, uint32_t ip, uint32_t mask,
                     uint32_t gateway, bool permanent, std::string& error)
{
    error = pn_ip_problem(ip, mask, gateway);
    if (error.empty() && ip == pn->adapter.ip)
    {
        error = "that is this PC's own address";
    }
    if (!error.empty() || !begin_change(pn, mac, PnChangeKind::IP, error))
    {
        return false;
    }
    pn->change.ip = ip;
    pn->change.mask = mask;
    pn->change.gateway = gateway;
    pn->change.permanent = permanent;
    send_identify(pn);
    return true;
}

bool profinet_blink(Profinet* pn, const MacAddress& mac, std::string& error)
{
    if (!begin_change(pn, mac, PnChangeKind::BLINK, error))
    {
        return false;
    }
    send_set(pn);
    return true;
}

const PnChange& profinet_change(const Profinet* pn)
{
    return pn->change;
}

bool profinet_changing(const Profinet* pn)
{
    PnChangeState state = pn->change.state;
    return state == PnChangeState::CHECKING || state == PnChangeState::SETTING ||
           state == PnChangeState::READING;
}

static bool begin_change(Profinet* pn, const MacAddress& mac, PnChangeKind kind,
                         std::string& error)
{
    if (profinet_changing(pn))
    {
        error = "another change is not done yet";
        return false;
    }
    if (find_device(pn, mac) == nullptr)
    {
        error = "no such device was found";
        return false;
    }
    error.clear();
    pn->change = PnChange();
    pn->change.kind = kind;
    pn->change.mac = mac;
    pn->change.state = PnChangeState::CHECKING;
    pn->step_ms = now_ms();
    pn->next_send_ms = 0;
    pn->tries = 0;
    pn->taken = false;
    pn->no_answer = false;
    return true;
}

static void step_change(Profinet* pn)
{
    PnChange& change = pn->change;
    int64_t now = now_ms();
    if (change.state == PnChangeState::CHECKING)
    {
        if (pn->taken)
        {
            end_change(pn, PnChangeState::FAILED,
                       pn->taken_by + " has it already. Nothing was sent to the device.");
            return;
        }
        if (change.kind == PnChangeKind::IP && now >= pn->next_send_ms)
        {
            uint8_t frame[FRAME_MIN_LEN];
            frame_build_arp_request(frame, pn->adapter.mac, 0, change.ip);
            send_frame(pn, frame, FRAME_MIN_LEN);
            pn->next_send_ms = now + ARP_EVERY_MS;
        }
        if (now - pn->step_ms >= CHECK_MS)
        {
            send_set(pn);
        }
    }
    else if (change.state == PnChangeState::SETTING && now - pn->step_ms >= ANSWER_MS)
    {
        if (change.kind == PnChangeKind::BLINK)
        {
            end_change(pn, PnChangeState::FAILED, "The device didn't answer.");
            return;
        }
        pn->no_answer = true; // it may have done it all the same
        change.state = PnChangeState::READING;
        pn->next_send_ms = 0;
    }
    if (change.state == PnChangeState::READING && now >= pn->next_send_ms)
    {
        if (pn->tries == READ_TRIES)
        {
            std::string text = change.text.empty()
                                   ? "The device doesn't say what it has now. Search again to see."
                                   : change.text;
            end_change(pn, PnChangeState::FAILED,
                       (pn->no_answer ? "The device didn't answer. " : "The device said yes. ") +
                           text);
            return;
        }
        pn->tries++;
        pn->next_send_ms = now + READ_EVERY_MS;
        send_get(pn);
    }
}

static void end_change(Profinet* pn, PnChangeState state, const std::string& text)
{
    pn->change.state = state;
    pn->change.text = text;
}

// Header and one block, for this device alone.
static void send_set(Profinet* pn)
{
    PnChange& change = pn->change;
    uint8_t frame[FRAME_MAX_LEN] = {};
    std::copy(change.mac.begin(), change.mac.end(), frame);
    std::copy(pn->adapter.mac.begin(), pn->adapter.mac.end(), frame + 6);
    put16(frame + 12, TYPE_PROFINET);
    uint8_t* dcp = frame + ETHERNET_HEADER;
    pn->set_transaction = ++pn->transaction;
    put16(dcp, FRAME_GET_SET);
    dcp[2] = SERVICE_SET;
    dcp[3] = TYPE_REQUEST;
    put32(dcp + 4, pn->set_transaction);

    uint8_t* block = dcp + DCP_HEADER;
    uint8_t* value = block + 6;
    int value_len = 0;
    uint16_t qualifier = change.permanent ? QUALIFIER_PERMANENT : QUALIFIER_TEMPORARY;
    switch (change.kind)
    {
        case PnChangeKind::NAME:
            block[0] = OPTION_DEVICE;
            block[1] = SUBOPTION_NAME;
            value_len = (int)change.name.size();
            memcpy(value, change.name.data(), change.name.size());
            break;

        case PnChangeKind::IP:
            block[0] = OPTION_IP;
            block[1] = SUBOPTION_IP_PARAMETER;
            value_len = 12;
            put32(value, change.ip);
            put32(value + 4, change.mask);
            put32(value + 8, change.gateway);
            break;

        case PnChangeKind::BLINK:
            block[0] = OPTION_CONTROL;
            block[1] = SUBOPTION_SIGNAL;
            value_len = 2;
            put16(value, SIGNAL_FLASH_ONCE);
            qualifier = 0;
            break;
    }
    put16(block + 2, (uint16_t)(value_len + 2));
    put16(block + 4, qualifier);
    int blocks_len = 6 + value_len + (value_len & 1);
    put16(dcp + 10, (uint16_t)blocks_len);

    change.state = PnChangeState::SETTING;
    change.sent = true;
    pn->step_ms = now_ms();
    send_frame(pn, frame, std::max(ETHERNET_HEADER + DCP_HEADER + blocks_len, FRAME_MIN_LEN));
}

// What is your name, and your address?
static void send_get(Profinet* pn)
{
    uint8_t frame[FRAME_MIN_LEN] = {};
    std::copy(pn->change.mac.begin(), pn->change.mac.end(), frame);
    std::copy(pn->adapter.mac.begin(), pn->adapter.mac.end(), frame + 6);
    put16(frame + 12, TYPE_PROFINET);
    uint8_t* dcp = frame + ETHERNET_HEADER;
    pn->get_transaction = ++pn->transaction;
    put16(dcp, FRAME_GET_SET);
    dcp[2] = SERVICE_GET;
    dcp[3] = TYPE_REQUEST;
    put32(dcp + 4, pn->get_transaction);
    put16(dcp + 10, 4);
    dcp[12] = OPTION_DEVICE;
    dcp[13] = SUBOPTION_NAME;
    dcp[14] = OPTION_IP;
    dcp[15] = SUBOPTION_IP_PARAMETER;
    send_frame(pn, frame, FRAME_MIN_LEN);
}

// Only the device that was asked can answer, and only the question that was last asked.
static void take_get_set(Profinet* pn, const uint8_t* frame, const uint8_t* dcp, int len)
{
    PnChange& change = pn->change;
    if (!std::equal(change.mac.begin(), change.mac.end(), frame + 6) || dcp[3] == TYPE_REQUEST)
    {
        return;
    }
    uint32_t transaction = get32(dcp + 4);
    int blocks_len = get16(dcp + 10);
    if (blocks_len > len - DCP_HEADER)
    {
        return;
    }
    if (dcp[2] == SERVICE_SET && change.state == PnChangeState::SETTING &&
        transaction == pn->set_transaction)
    {
        if (dcp[3] == TYPE_UNSUPPORTED)
        {
            end_change(
                pn, PnChangeState::FAILED,
                "The device can't do that: it doesn't know the command (DCP service type 5).");
        }
        else if (dcp[3] == TYPE_ANSWER)
        {
            take_set_answer(pn, dcp + DCP_HEADER, blocks_len);
        }
    }
    else if (dcp[2] == SERVICE_GET && change.state == PnChangeState::READING &&
             transaction == pn->get_transaction && dcp[3] == TYPE_ANSWER)
    {
        DcpDevice now;
        if (frame_read_dcp_blocks(dcp + DCP_HEADER, blocks_len, now))
        {
            read_back(pn, now);
        }
    }
}

// One block for each that was set: which one, and an error number.
static void take_set_answer(Profinet* pn, const uint8_t* blocks, int len)
{
    int at = 0;
    while (at + 4 <= len)
    {
        int block_len = get16(blocks + at + 2);
        if (at + 4 + block_len > len)
        {
            return; // damaged; the time runs out, and it is read back
        }
        if (blocks[at] == OPTION_CONTROL && blocks[at + 1] == SUBOPTION_RESPONSE && block_len >= 3)
        {
            uint8_t error = blocks[at + 6];
            if (error != 0)
            {
                end_change(pn, PnChangeState::FAILED, set_error_text(error));
                return;
            }
            if (pn->change.kind == PnChangeKind::BLINK)
            {
                end_change(pn, PnChangeState::DONE, "Its light blinks for a few seconds.");
                return;
            }
            pn->change.state = PnChangeState::READING;
            pn->next_send_ms = 0;
            return;
        }
        at += 4 + block_len + (block_len & 1);
    }
}

static void read_back(Profinet* pn, const DcpDevice& now)
{
    PnChange& change = pn->change;
    PnDevice* device = find_device(pn, change.mac);
    bool is_name = change.kind == PnChangeKind::NAME;
    if (is_name ? !now.has_name : !now.has_ip)
    {
        return; // it left that out
    }
    if (device != nullptr && now.has_name)
    {
        device->dcp.station_name = now.station_name;
    }
    if (device != nullptr && now.has_ip)
    {
        device->dcp.ip = now.ip;
        device->dcp.mask = now.mask;
        device->dcp.gateway = now.gateway;
        device->dcp.ip_info = now.ip_info;
        device->dcp.ip_conflict = now.ip_conflict;
    }
    std::string has = is_name ? "'" + now.station_name + "'" : frame_ip_text(now.ip);
    bool right =
        is_name ? now.station_name == change.name : now.ip == change.ip && now.mask == change.mask;
    if (right)
    {
        end_change(pn, PnChangeState::DONE,
                   (is_name ? "The device says its name is now " : "The device says it now has ") +
                       has + ".");
        return;
    }
    // Some take a moment. Said when the tries run out.
    change.text = is_name
                      ? "But its name is still " + (now.station_name.empty() ? "empty" : has) + "."
                      : "But it still has " + has + ".";
}

// [Wireshark's list of DCP block errors]
static std::string set_error_text(uint8_t error)
{
    const char* TEXTS[] = {
        "",
        "it doesn't know this setting",
        "it doesn't know this setting, or has nothing to set here",
        "the setting was not set",
        "it has no room or no memory for it",
        "something on the device itself stops it, such as a name set by switches",
        "it is in use by a controller: stop that first, or unplug it",
        "it is protected by security settings",
    };
    const char* text = error < std::size(TEXTS) ? TEXTS[error]
                                                : "for a reason this program "
                                                  "doesn't know";
    return std::string("The device refused: ") + text + " (DCP error " + std::to_string(error) +
           ").";
}

// ---------------------------------------------------------------------------
//  Reading the details, over UDP.
// ---------------------------------------------------------------------------

bool profinet_read_details(Profinet* pn, const MacAddress& mac)
{
    PnDevice* device = find_device(pn, mac);
    if (device == nullptr || device->dcp.ip == 0)
    {
        return false;
    }
    if (std::find(pn->to_read.begin(), pn->to_read.end(), mac) != pn->to_read.end())
    {
        return true;
    }
    device->details = PnDetails();
    const RawAdapter& adapter = pn->adapter;
    if (adapter.ip == 0 || (device->dcp.ip & adapter.mask) != (adapter.ip & adapter.mask))
    {
        // It would go out through whatever network Windows thinks is the way there.
        device->details.state = PnDetailsState::FAILED;
        device->details.error = "not asked: it isn't in this PC's subnet";
        return false;
    }
    device->details.state = PnDetailsState::READING;
    pn->to_read.push_back(mac);
    return true;
}

int profinet_details_left(const Profinet* pn)
{
    return (int)pn->to_read.size();
}

void profinet_stop_details(Profinet* pn)
{
    for (const MacAddress& mac : pn->to_read)
    {
        find_device(pn, mac)->details = PnDetails();
    }
    pn->to_read.clear();
    pn->record = 0;
    pn->record_waiting = false;
}

static void step_details(Profinet* pn)
{
    if (pn->to_read.empty())
    {
        return;
    }
    PnDevice& device = *find_device(pn, pn->to_read.front()); // devices never leave the list
    if (device.dcp.ip == 0)
    {
        device.details.error = "it has no address any more";
        end_details(pn, device);
        return;
    }
    if (pn->udp == INVALID_SOCKET)
    {
        // From this adapter's address, in case another one has the same subnet.
        pn->udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in local = {};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(pn->adapter.ip);
        u_long nonblocking = 1;
        if (pn->udp == INVALID_SOCKET || ioctlsocket(pn->udp, FIONBIO, &nonblocking) != 0 ||
            bind(pn->udp, (const sockaddr*)&local, sizeof(local)) != 0)
        {
            closesocket(pn->udp);
            pn->udp = INVALID_SOCKET;
            device.details.error = "can't open a socket on this adapter";
            end_details(pn, device);
            return;
        }
    }

    uint8_t packet[2048];
    for (int i = 0; pn->record_waiting && i < PACKETS_A_TICK; i++)
    {
        // From its address, but maybe from another port: some answer from a new one.
        sockaddr_in from = {};
        int from_len = sizeof(from);
        int got = recvfrom(pn->udp, (char*)packet, sizeof(packet), 0, (sockaddr*)&from, &from_len);
        if (got < 0 && WSAGetLastError() == WSAECONNRESET)
        {
            continue; // nobody at that port; the time runs out
        }
        if (got < 0)
        {
            break;
        }
        PnReadAnswer answer;
        std::string error;
        int result = ntohl(from.sin_addr.s_addr) == device.dcp.ip
                         ? pn_rpc_parse(packet, got, pn->request, answer, error)
                         : 0;
        if (result != 0)
        {
            bool good = result > 0 && answer.status == 0 && take_record(pn, device, answer);
            if (!good && pn->record_error.empty())
            {
                pn->record_error = result < 0           ? error
                                   : answer.status != 0 ? pn_status_text(answer.status)
                                                        : "the answer is damaged";
            }
            next_record(pn, device, !good);
            return;
        }
    }

    if (pn->record_waiting && now_ms() - pn->record_ms < RECORD_ANSWER_MS)
    {
        return;
    }
    if (pn->record_waiting && pn->record_tries == RECORD_TRIES)
    {
        // Nothing more is asked of one that is silent.
        device.details.error =
            pn->record == 0 ? "no answer at " + frame_ip_text(device.dcp.ip) +
                                  ". It may not offer this, or this PC is on another subnet."
                            : std::string("it stopped answering");
        end_details(pn, device);
        return;
    }
    send_record_request(pn, device);
}

static void send_record_request(Profinet* pn, const PnDevice& device)
{
    PnReadRequest& request = pn->request;
    if (!pn->record_waiting) // otherwise the same once more, with the same number
    {
        if (pn->record == 0)
        {
            uint64_t time = GetTickCount64();
            memcpy(request.activity.data(), &time, sizeof(time));
            std::copy(pn->adapter.mac.begin(), pn->adapter.mac.end(),
                      request.activity.begin() + 10);
            pn->record_error.clear();
        }
        int port = pn->record - RECORD_COUNT;
        request.sequence++;
        request.vendor_id = device.dcp.vendor_id;
        request.device_id = device.dcp.device_id;
        request.instance = device.dcp.instance;
        request.subslot = port < 0 ? RECORDS[pn->record].subslot
                                   : (uint16_t)(PN_SUBSLOT_INTERFACE + 1 + port / 2);
        request.index = port < 0        ? RECORDS[pn->record].index
                        : port % 2 == 0 ? PN_RECORD_PORT
                                        : PN_RECORD_COUNTERS;
        pn->record_tries = 0;
        pn->record_waiting = true;
    }
    uint8_t packet[PN_RPC_MAX];
    int len = pn_rpc_build_read(packet, request);
    sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_port = htons(PN_RPC_PORT);
    to.sin_addr.s_addr = htonl(device.dcp.ip);
    sendto(pn->udp, (const char*)packet, len, 0, (const sockaddr*)&to, sizeof(to));
    pn->record_tries++;
    pn->record_ms = now_ms();
}

static bool take_record(Profinet* pn, PnDevice& device, const PnReadAnswer& answer)
{
    PnDetails& details = device.details;
    const uint8_t* record = answer.record;
    int len = answer.record_len;
    switch (pn->request.index)
    {
        case PN_RECORD_IM0:
            return pn_record_identity(record, len, details);

        case PN_RECORD_IM1:
            return pn_record_function(record, len, details);

        case PN_RECORD_IM3:
            return pn_record_description(record, len, details);

        case PN_RECORD_INTERFACE:
            return pn_record_interface(record, len, details);

        case PN_RECORD_PORT:
        {
            PnPort port;
            port.number = pn->request.subslot - PN_SUBSLOT_INTERFACE;
            bool good = pn_record_port(record, len, port);
            if (good)
            {
                details.ports.push_back(port);
            }
            return good;
        }

        case PN_RECORD_COUNTERS:
            return !details.ports.empty() && pn_record_counters(record, len, details.ports.back());

        default:
            return false;
    }
}

// The first port that isn't there is the end.
static void next_record(Profinet* pn, PnDevice& device, bool refused)
{
    int port = pn->record - RECORD_COUNT;
    pn->record_waiting = false;
    pn->record++;
    if ((port >= 0 && port % 2 == 0 && refused) || port == 2 * MAX_PORTS - 1)
    {
        end_details(pn, device);
    }
}

static void end_details(Profinet* pn, PnDevice& device)
{
    PnDetails& details = device.details;
    bool something = details.has_identity || details.has_interface || !details.ports.empty();
    details.state = something ? PnDetailsState::DONE : PnDetailsState::FAILED;
    if (details.error.empty() && !something)
    {
        details.error = pn->record_error;
    }
    if (details.has_interface && details.interface_mac != device.dcp.mac)
    {
        details.error =
            "maybe another device answered: this one is " + frame_mac_text(details.interface_mac);
    }
    pn->to_read.erase(pn->to_read.begin());
    pn->record = 0;
    pn->record_waiting = false;
}

// ---------------------------------------------------------------------------
//  Names and addresses.
// ---------------------------------------------------------------------------

// docs/protocol-profinet.md section 3.
std::string pn_name_problem(const std::string& name, std::string& advice)
{
    advice.clear();
    if (name.empty())
    {
        return "a name is needed";
    }
    if (name.size() > MAX_NAME_LEN)
    {
        return "it is longer than 240 characters";
    }
    bool numbers_only = true;
    int dots = 0;
    size_t label = 0;
    for (size_t i = 0; i <= name.size(); i++)
    {
        char c = i < name.size() ? name[i] : '.';
        if (c == '.')
        {
            size_t len = i - label;
            if (len == 0)
            {
                return "a dot needs something on both sides";
            }
            if (len > MAX_LABEL_LEN)
            {
                return "a part between dots is longer than 63 characters";
            }
            if (name[label] == '-' || name[i - 1] == '-')
            {
                return "a part can't begin or end with a hyphen";
            }
            dots += i < name.size() ? 1 : 0;
            label = i + 1;
            continue;
        }
        bool digit = c >= '0' && c <= '9';
        if (c >= 'A' && c <= 'Z')
        {
            return "only lowercase letters: devices keep them as lowercase, and controllers look "
                   "for "
                   "the exact name";
        }
        if (!digit && c != '-' && (c < 'a' || c > 'z'))
        {
            return std::string("only a to z, 0 to 9, hyphens and dots, so not ") +
                   (c == ' '              ? "a space"
                    : c > ' ' && c < 0x7F ? "'" + std::string(1, c) + "'"
                                          : "that letter");
        }
        numbers_only = numbers_only && digit;
    }
    if (numbers_only && dots == 3)
    {
        return "it looks like an IP address";
    }
    // "port-001", and "port-001-00001".
    bool port = name.compare(0, 5, "port-") == 0 && name.size() >= 8 && isdigit(name[5]) &&
                isdigit(name[6]) && isdigit(name[7]) &&
                (name.size() == 8 || name[8] == '-' || name[8] == '.');
    if (port)
    {
        return "names of ports begin like that: port-001";
    }
    if (isdigit(name[0]))
    {
        advice = "Siemens advises against a name that begins with a number.";
    }
    return "";
}

std::string pn_ip_problem(uint32_t ip, uint32_t mask, uint32_t gateway)
{
    uint32_t host = ~mask;
    if (ip == 0 || ip >> 28 >= 0xE)
    {
        return "that can't be a device's address";
    }
    if (mask == 0 || (host & (host + 1)) != 0 || host < 3)
    {
        return "the subnet mask is not one, such as 255.255.255.0";
    }
    if ((ip & host) == 0 || (ip & host) == host)
    {
        return "the first and the last address of a subnet can't be a device's";
    }
    if (gateway != 0 && (gateway & mask) != (ip & mask))
    {
        return "the gateway is in another subnet; use 0.0.0.0 for none";
    }
    return "";
}

bool pn_ip_parse(const std::string& text, uint32_t& ip)
{
    in_addr address = {};
    if (inet_pton(AF_INET, text.c_str(), &address) != 1)
    {
        return false;
    }
    ip = ntohl(address.s_addr);
    return true;
}

// From PI's public table of manufacturer IDs, those one meets most.
const char* pn_vendor_text(uint16_t vendor_id)
{
    const struct
    {
        uint16_t id;
        const char* name;
    } VENDORS[] = {
        { 2, "Rockwell Automation" },
        { 17, "Endress+Hauser" },
        { 26, "ABB" },
        { 42, "Siemens" },
        { 93, "Pepperl+Fuchs" },
        { 128, "Danfoss" },
        { 131, "SMC" },
        { 176, "Phoenix Contact" },
        { 257, "SICK" },
        { 259, "Bosch Rexroth" },
        { 261, "Kollmorgen" },
        { 262, "Lenze" },
        { 266, "SEW-Eurodrive" },
        { 268, "HMS (Anybus)" },
        { 271, "Parker Hannifin" },
        { 273, "Yaskawa" },
        { 279, "Softing" },
        { 285, "WAGO" },
        { 286, "Hilscher" },
        { 287, "Bosch Rexroth" },
        { 288, "Beckhoff" },
        { 289, "Bihl+Wiedemann" },
        { 297, "Schneider Electric" },
        { 303, "Murrelektronik" },
        { 304, "Hirschmann" },
        { 308, "Weidm\xC3\xBCller" },
        { 309, "Euchner" },
        { 310, "ifm electronic" },
        { 311, "Cognex" },
        { 328, "Omron" },
        { 333, "Festo" },
        { 338, "Leuze electronic" },
        { 370, "Banner Engineering" },
        { 403, "HARTING" },
        { 411, "KUKA" },
        { 412, "Datalogic" },
        { 421, "Norgren" },
        { 439, "FANUC" },
        { 509, "Keyence" },
        { 539, "Helmholz" },
        { 553, "Moxa" },
        { 865, "Universal Robots" },
        { 888, "Balluff" },
        { 2351, "Pilz" },
    };
    for (const auto& vendor : VENDORS)
    {
        if (vendor.id == vendor_id)
        {
            return vendor.name;
        }
    }
    return "";
}

// ---------------------------------------------------------------------------
//  Looking at what was found.
// ---------------------------------------------------------------------------

std::vector<PnProblem> pn_problems(const std::vector<PnDevice>& devices, size_t index,
                                   const RawAdapter& adapter)
{
    std::vector<PnProblem> problems;
    const PnDevice& device = devices[index];
    const DcpDevice& dcp = device.dcp;
    std::string advice;
    std::string bad_name =
        dcp.station_name.empty() ? "" : pn_name_problem(dcp.station_name, advice);
    if (dcp.station_name.empty())
    {
        problems.push_back({ PnLevel::FAULT, "No name: a controller can't find it." });
    }
    else if (!bad_name.empty())
    {
        problems.push_back({ PnLevel::WARNING, "Its name isn't allowed: " + bad_name + "." });
    }
    for (size_t i = 0; i < devices.size(); i++)
    {
        const DcpDevice& other = devices[i].dcp;
        if (i == index)
        {
            continue;
        }
        if (!dcp.station_name.empty() && same_text(dcp.station_name, other.station_name))
        {
            problems.push_back(
                { PnLevel::FAULT, frame_mac_text(other.mac) + " has the same name." });
        }
        if (dcp.ip != 0 && dcp.ip == other.ip)
        {
            problems.push_back({ PnLevel::FAULT, device_text(other) + " has the same IP." });
        }
    }
    if (dcp.ip != 0 && dcp.ip == adapter.ip)
    {
        problems.push_back({ PnLevel::FAULT, "It has this PC's IP." });
    }
    if (dcp.ip_conflict)
    {
        problems.push_back({ PnLevel::FAULT, "It says that somebody else uses its IP." });
    }
    if (!device.answered)
    {
        problems.push_back({ PnLevel::WARNING, "It didn't answer the last search." });
    }
    if (dcp.ip == 0)
    {
        problems.push_back({ PnLevel::NOTE, "No IP yet. Its controller gives it one." });
    }
    else if (adapter.ip == 0 || (dcp.ip & adapter.mask) != (adapter.ip & adapter.mask))
    {
        problems.push_back({ PnLevel::NOTE, "Not in this PC's subnet: its ports can't be read." });
    }
    return problems;
}

std::vector<PnCable> pn_cables(const std::vector<PnDevice>& devices)
{
    struct End
    {
        size_t device;
        std::string port;
        bool known; // the other end is a device that was found
        size_t to;
        std::string to_name;
        std::string to_port;
    };
    std::vector<End> ends;
    for (size_t i = 0; i < devices.size(); i++)
    {
        for (const PnPort& port : devices[i].details.ports)
        {
            for (const PnPeer& peer : port.peers)
            {
                // Some say "port-001" and the name apart, others "port-001.name" in one.
                size_t dot = peer.port.find('.');
                End end;
                end.device = i;
                end.port = port.name.substr(0, port.name.find('.'));
                end.to_port = peer.port.substr(0, dot);
                end.to_name = dot != std::string::npos ? peer.port.substr(dot + 1) : peer.station;
                end.to = devices.size();
                for (size_t j = 0; j < devices.size(); j++)
                {
                    bool same_name = !end.to_name.empty() &&
                                     same_text(devices[j].dcp.station_name, end.to_name);
                    if (j != i && (devices[j].dcp.mac == peer.mac ||
                                   (same_name && end.to == devices.size())))
                    {
                        end.to = j;
                    }
                }
                end.known = end.to < devices.size();
                ends.push_back(end);
            }
        }
    }

    std::vector<PnCable> cables;
    std::vector<bool> done(ends.size(), false);
    for (size_t i = 0; i < ends.size(); i++)
    {
        if (done[i])
        {
            continue;
        }
        const End& end = ends[i];
        PnCable cable;
        cable.from = device_text(devices[end.device].dcp);
        cable.from_port = end.port;
        cable.to = end.known ? device_text(devices[end.to].dcp) : end.to_name;
        cable.to_port = end.to_port;
        std::string other_says;
        for (size_t j = 0; end.known && j < ends.size(); j++)
        {
            if (j == i || ends[j].device != end.to)
            {
                continue;
            }
            bool back = ends[j].known && ends[j].to == end.device;
            bool same_ports =
                same_text(ends[j].port, end.to_port) && same_text(ends[j].to_port, end.port);
            if (back && same_ports)
            {
                cable.both = true;
                done[j] = true;
            }
            else if (same_text(ends[j].port, end.to_port))
            {
                other_says =
                    (ends[j].known ? device_text(devices[ends[j].to].dcp) : ends[j].to_name) +
                    " " + ends[j].to_port;
            }
        }
        bool other_was_read = end.known && !devices[end.to].details.ports.empty();
        if (!cable.both && !other_says.empty())
        {
            cable.problem = "the other end says it goes to " + other_says;
        }
        else if (!cable.both && other_was_read)
        {
            cable.problem = "the other end doesn't see it";
        }
        cables.push_back(cable);
    }
    return cables;
}

// ---------------------------------------------------------------------------
//  The list of what should be there.
// ---------------------------------------------------------------------------

bool pn_expected_parse(const std::string& text, std::vector<PnExpected>& out, std::string& error)
{
    out.clear();
    size_t at = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    int line_number = 0;
    bool first = true;
    if (text.find('\0') != std::string::npos)
    {
        error = "this isn't a plain text file. From Excel, save it as CSV UTF-8.";
        return false;
    }
    while (at < text.size())
    {
        size_t end = std::min(text.find('\n', at), text.size());
        std::string line = text.substr(at, end - at);
        at = end + 1;
        line_number++;
        line = line.substr(0, line.find('#'));
        std::vector<std::string> fields;
        size_t from = 0;
        while (from <= line.size())
        {
            size_t to = std::min(line.find_first_of(",;\t", from), line.size());
            std::string field = line.substr(from, to - from);
            size_t begin = field.find_first_not_of(" \r\"");
            size_t last = field.find_last_not_of(" \r\"");
            fields.push_back(begin == std::string::npos ? ""
                                                        : field.substr(begin, last - begin + 1));
            from = to + 1;
        }
        if (fields[0].empty())
        {
            continue;
        }
        bool heading =
            first && (same_text(fields[0], "name") || same_text(fields[0], "device name"));
        first = false;
        if (heading)
        {
            continue;
        }
        std::string advice;
        std::string problem = pn_name_problem(lower(fields[0]), advice);
        if (!problem.empty())
        {
            error = "line " + std::to_string(line_number) + ", '" + fields[0] + "': " + problem;
            return false;
        }
        out.push_back({ fields[0], fields.size() > 1 ? fields[1] : "" });
    }
    if (out.empty())
    {
        error = "there is no name in it";
        return false;
    }
    return true;
}

std::vector<PnExpectedRow> pn_expected_compare(const std::vector<PnExpected>& expected,
                                               const std::vector<PnDevice>& devices)
{
    std::vector<PnExpectedRow> rows;
    std::vector<bool> listed(devices.size(), false);
    for (const PnExpected& item : expected)
    {
        PnExpectedRow row;
        row.match = PnMatch::MISSING;
        row.name = item.name;
        row.expected_type = item.type;
        for (size_t i = 0; i < devices.size(); i++)
        {
            const DcpDevice& dcp = devices[i].dcp;
            if (!devices[i].answered || !same_text(dcp.station_name, item.name))
            {
                continue;
            }
            listed[i] = true;
            if (row.match != PnMatch::MISSING)
            {
                row.match = PnMatch::TWICE;
                continue;
            }
            bool type_fits =
                item.type.empty() || lower(dcp.type).find(lower(item.type)) != std::string::npos;
            row.match = type_fits ? PnMatch::FOUND : PnMatch::OTHER_TYPE;
            row.found_type = dcp.type;
            row.mac = dcp.mac;
        }
        rows.push_back(row);
    }
    for (size_t i = 0; i < devices.size(); i++)
    {
        if (devices[i].answered && !listed[i])
        {
            const DcpDevice& dcp = devices[i].dcp;
            rows.push_back({ PnMatch::NOT_LISTED, dcp.station_name, "", dcp.type, dcp.mac });
        }
    }
    return rows;
}

// ---------------------------------------------------------------------------
//  Small things.
// ---------------------------------------------------------------------------

static int64_t now_ms()
{
    return (int64_t)GetTickCount64();
}

static std::string device_text(const DcpDevice& device)
{
    return device.station_name.empty() ? frame_mac_text(device.mac) : device.station_name;
}

static PnDevice* find_device(Profinet* pn, const MacAddress& mac)
{
    for (PnDevice& device : pn->devices)
    {
        if (device.dcp.mac == mac)
        {
            return &device;
        }
    }
    return nullptr;
}

static bool same_text(const std::string& a, const std::string& b)
{
    return lower(a) == lower(b);
}

static std::string lower(const std::string& text)
{
    std::string out = text;
    for (char& c : out)
    {
        c = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    return out;
}

static void put16(uint8_t* at, uint16_t value)
{
    at[0] = (uint8_t)(value >> 8);
    at[1] = (uint8_t)value;
}

static void put32(uint8_t* at, uint32_t value)
{
    put16(at, (uint16_t)(value >> 16));
    put16(at + 2, (uint16_t)value);
}

static uint16_t get16(const uint8_t* at)
{
    return (uint16_t)((at[0] << 8) | at[1]);
}

static uint32_t get32(const uint8_t* at)
{
    return ((uint32_t)get16(at) << 16) | get16(at + 2);
}
