#include "net/net_scan.hpp"

#include "log.hpp"
#include "net/raw_ethernet.hpp"
#include "utf8.hpp"

#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cctype>
#include <cstring>

constexpr const char* CAPTURE_FILTER =
    "ether proto 0x8892 or arp or (vlan and (ether proto 0x8892 or arp))";
constexpr int FRAME_BUFFER = 1600;
constexpr uint32_t FACTORY_SUBNETS[] = { 0xC0A80000,
                                         0xC0A80100 }; // 192.168.0.x (ETH1), .1.x (ETH2)
constexpr uint32_t SMALL_SUBNET = 0xFFFFFF00;
constexpr uint32_t LARGEST_SCAN = 1024; // addresses; bigger subnets: only the PC's own 256
constexpr int ARP_BATCH = 4;            // requests between looks for answers
constexpr DWORD POLL_MS = 5;
constexpr DWORD DCP_REPEAT_MS = 5000;
constexpr DWORD FIRST_LISTEN_MS = 3000;
constexpr DWORD LISTEN_LIMIT_MS = 5 * 60 * 1000;
constexpr DWORD CONNECT_WAIT_MS = 1500;
constexpr size_t CONNECT_BATCH = 256;
constexpr uint32_t DCP_TRANSACTION = 0x41433530; // any number; answers repeat it

// Ports from the AC500 V3 manual (3ADR010583 p. 4994-4996).
constexpr NetPort PORTS[] = {
    { 11740, "programming" }, { 1217, "gateway" }, { 502, "Modbus" }, { 80, "web" },
    { 443, "secure web" },    { 4840, "OPC UA" },  { 21, "FTP" },
};

// One connection attempt.
struct Probe
{
    SOCKET socket = INVALID_SOCKET;
    uint32_t ip = 0;
    uint16_t port = 0;
};

static DWORD WINAPI scan_thread(LPVOID parameter);
static void discover(NetScan& scan, RawEthernet* raw);
static void send_arp_range(NetScan& scan, RawEthernet* raw, uint32_t first, uint32_t count);
static void listen_for(NetScan& scan, RawEthernet* raw, DWORD duration_ms);
static void receive_waiting(NetScan& scan, RawEthernet* raw);
static void scan_ports(NetScan& scan);
static void own_range(const NetAdapter& adapter, uint32_t& first, uint32_t& count);
static bool is_own_subnet(const NetAdapter& adapter, uint32_t ip);
static void connect_all(NetScan& scan, const std::vector<Probe>& wanted);
static void finish_batch(NetScan& scan, std::vector<Probe>& batch);
static void add_neighbors(NetScan& scan);
static NetDevice& device_for(NetScan& scan, const MacAddress* mac, uint32_t ip);
static void set_status(NetScan& scan, const std::string& text);
static void notify(NetScan& scan);
static bool stopping(const NetScan& scan);
static bool likely_first(const NetDevice& a, const NetDevice& b);
static bool real_first(const NetAdapter& a, const NetAdapter& b);

void net_scan_list_adapters(std::vector<NetAdapter>& out)
{
    out.clear();
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; attempt++)
    {
        buffer.resize(size);
        result = GetAdaptersAddresses(AF_INET, flags, nullptr,
                                      (IP_ADAPTER_ADDRESSES*)buffer.data(), &size);
    }
    if (result != NO_ERROR)
    {
        log_error("can't list network adapters (%lu)", result);
        return;
    }

    for (const IP_ADAPTER_ADDRESSES* item = (IP_ADAPTER_ADDRESSES*)buffer.data(); item != nullptr;
         item = item->Next)
    {
        bool ethernet = item->IfType == IF_TYPE_ETHERNET_CSMACD;
        bool wireless = item->IfType == IF_TYPE_IEEE80211;
        if (item->OperStatus != IfOperStatusUp || (!ethernet && !wireless) ||
            item->PhysicalAddressLength != 6)
        {
            continue;
        }
        NetAdapter adapter;
        utf8_from_wide(item->FriendlyName, adapter.name);
        adapter.guid = item->AdapterName;
        adapter.wireless = wireless;
        MIB_IF_ROW2 row = {};
        row.InterfaceLuid = item->Luid;
        adapter.hardware =
            GetIfEntry2(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface;
        std::copy(item->PhysicalAddress, item->PhysicalAddress + 6, adapter.mac.begin());
        const IP_ADAPTER_UNICAST_ADDRESS* address = item->FirstUnicastAddress;
        if (address != nullptr)
        {
            const sockaddr_in* ipv4 = (const sockaddr_in*)address->Address.lpSockaddr;
            adapter.ip = ntohl(ipv4->sin_addr.s_addr);
            int prefix = address->OnLinkPrefixLength;
            adapter.mask = prefix == 0 ? 0 : 0xFFFFFFFF << (32 - std::min(prefix, 32));
        }
        out.push_back(adapter);
    }
    std::stable_sort(out.begin(), out.end(), real_first);
}

NetAdapter net_scan_simulator_adapter()
{
    NetAdapter adapter;
    adapter.name = "Simulator";
    adapter.guid = RAW_SIMULATOR_GUID;
    adapter.mac = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
    adapter.ip = 0x7F000001;
    adapter.mask = SMALL_SUBNET;
    return adapter;
}

bool net_scan_start(NetScan& scan, const NetAdapter& adapter, HWND hwnd, UINT message)
{
    AcquireSRWLockExclusive(&scan.lock);
    bool busy = scan.running;
    ReleaseSRWLockExclusive(&scan.lock);
    if (busy)
    {
        return false;
    }
    net_scan_shutdown(scan); // the last scan's handles

    scan.hwnd = hwnd;
    scan.message = message;
    scan.adapter = adapter;
    scan.devices.clear();
    scan.status = "Starting...";
    scan.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (scan.stop == nullptr)
    {
        return false;
    }
    scan.running = true;
    scan.thread = CreateThread(nullptr, 0, scan_thread, &scan, 0, nullptr);
    if (scan.thread == nullptr)
    {
        scan.running = false;
        log_error("can't start the scan thread");
        return false;
    }
    return true;
}

void net_scan_stop(NetScan& scan)
{
    if (scan.stop != nullptr)
    {
        SetEvent(scan.stop);
    }
}

void net_scan_shutdown(NetScan& scan)
{
    net_scan_stop(scan);
    if (scan.thread != nullptr)
    {
        WaitForSingleObject(scan.thread, INFINITE);
        CloseHandle(scan.thread);
        scan.thread = nullptr;
    }
    if (scan.stop != nullptr)
    {
        CloseHandle(scan.stop);
        scan.stop = nullptr;
    }
}

bool net_scan_read(NetScan& scan, std::vector<NetDevice>& devices, std::string& status)
{
    AcquireSRWLockShared(&scan.lock);
    devices = scan.devices;
    status = scan.status;
    bool running = scan.running;
    ReleaseSRWLockShared(&scan.lock);
    std::stable_sort(devices.begin(), devices.end(), likely_first);
    return running;
}

std::string net_scan_guess(const NetDevice& device)
{
    std::string text = device.profinet.station_name + " " + device.profinet.type;
    for (char& c : text)
    {
        c = (char)tolower((unsigned char)c);
    }
    if (text.find("cm589") != std::string::npos)
    {
        return "CM589 PROFINET module";
    }
    bool abb = device.has_mac && frame_is_abb_plc_mac(device.mac);
    bool programming = std::find(device.open_ports.begin(), device.open_ports.end(),
                                 PORTS[0].port) != device.open_ports.end();
    if (abb && device.is_profinet)
    {
        return "ABB PROFINET module";
    }
    if (abb && programming)
    {
        return "AC500 CPU";
    }
    if (abb)
    {
        return "ABB, maybe the AC500 CPU";
    }
    // CODESYS PLCs of other makers use the same port.
    return programming ? "A PLC, maybe the AC500 CPU" : "";
}

std::string net_scan_ports_text(const NetDevice& device)
{
    std::string text;
    for (const NetPort& port : PORTS)
    {
        if (std::find(device.open_ports.begin(), device.open_ports.end(), port.port) !=
            device.open_ports.end())
        {
            text += text.empty() ? "" : ", ";
            text += std::to_string(port.port) + " " + port.name;
        }
    }
    return text;
}

std::string net_scan_switch_setting(const std::string& station_name)
{
    constexpr const char* DEFAULT_NAME = "cm589-pnio-"; // 3ADR010583 p. 1710
    size_t len = strlen(DEFAULT_NAME);
    if (station_name.compare(0, len, DEFAULT_NAME) != 0 || station_name.size() < len + 2)
    {
        return "";
    }
    return station_name.substr(station_name.size() - 2);
}

static DWORD WINAPI scan_thread(LPVOID parameter)
{
    NetScan& scan = *(NetScan*)parameter;
    bool can_send = raw_ethernet_available(scan.adapter.guid);
    log_info("scan started on %s, whole frames %s", scan.adapter.name.c_str(),
             can_send ? "possible" : "not possible: no Npcap");

    RawEthernet* raw = nullptr;
    if (can_send)
    {
        std::string error;
        raw = raw_ethernet_create(scan.adapter.guid, CAPTURE_FILTER, error);
        if (raw == nullptr)
        {
            log_error("can't open the adapter with Npcap: %s", error.c_str());
        }
    }
    if (raw != nullptr)
    {
        discover(scan, raw);
    }
    scan_ports(scan);
    if (raw != nullptr && !stopping(scan))
    {
        set_status(scan, "Listening. Power-cycle the PLC now if it isn't in the list: it "
                         "announces its address when it starts.");
        listen_for(scan, raw, LISTEN_LIMIT_MS);
    }
    raw_ethernet_destroy(raw);

    AcquireSRWLockExclusive(&scan.lock);
    scan.running = false;
    scan.status = "Scan finished. " + std::to_string(scan.devices.size()) + " found.";
    ReleaseSRWLockExclusive(&scan.lock);
    log_info("scan finished, %d devices", (int)scan.devices.size());
    notify(scan);
    return 0;
}

static void discover(NetScan& scan, RawEthernet* raw)
{
    set_status(scan, "Asking for PROFINET devices...");
    listen_for(scan, raw, FIRST_LISTEN_MS);

    set_status(scan, "Looking for the PLC at its factory addresses and on this PC's subnet...");
    for (uint32_t subnet : FACTORY_SUBNETS)
    {
        send_arp_range(scan, raw, subnet + 1, 254);
    }
    uint32_t first = 0;
    uint32_t count = 0;
    own_range(scan.adapter, first, count);
    send_arp_range(scan, raw, first, count);
    listen_for(scan, raw, FIRST_LISTEN_MS);
}

static void send_arp_range(NetScan& scan, RawEthernet* raw, uint32_t first, uint32_t count)
{
    uint8_t frame[FRAME_MIN_LEN];
    for (uint32_t i = 0; i < count && !stopping(scan); i++)
    {
        uint32_t target = first + i;
        if (target == scan.adapter.ip)
        {
            continue;
        }
        uint32_t source = is_own_subnet(scan.adapter, target) ? scan.adapter.ip : 0;
        frame_build_arp_request(frame, scan.adapter.mac, source, target);
        if (!raw_ethernet_send(raw, frame, FRAME_MIN_LEN))
        {
            log_warning("can't send on this adapter");
            return;
        }
        if (i % ARP_BATCH == 0)
        {
            receive_waiting(scan, raw);
            Sleep(1);
        }
    }
}

// Collects answers, asking again for PROFINET devices now and then.
static void listen_for(NetScan& scan, RawEthernet* raw, DWORD duration_ms)
{
    ULONGLONG start = GetTickCount64();
    ULONGLONG next_question = start;
    while (GetTickCount64() - start < duration_ms && !stopping(scan))
    {
        if (GetTickCount64() >= next_question)
        {
            uint8_t frame[FRAME_MIN_LEN];
            frame_build_dcp_identify(frame, scan.adapter.mac, DCP_TRANSACTION);
            raw_ethernet_send(raw, frame, FRAME_MIN_LEN);
            next_question += DCP_REPEAT_MS;
        }
        receive_waiting(scan, raw);
        WaitForSingleObject(scan.stop, POLL_MS);
    }
}

static void receive_waiting(NetScan& scan, RawEthernet* raw)
{
    uint8_t frame[FRAME_BUFFER];
    bool changed = false;
    int len = raw_ethernet_receive(raw, frame, sizeof(frame));
    while (len > 0)
    {
        DcpDevice profinet;
        MacAddress mac;
        uint32_t ip = 0;
        if (frame_parse_dcp_response(frame, len, profinet))
        {
            AcquireSRWLockExclusive(&scan.lock);
            NetDevice& device = device_for(scan, &profinet.mac, profinet.ip);
            device.is_profinet = true;
            device.profinet = profinet;
            ReleaseSRWLockExclusive(&scan.lock);
            changed = true;
        }
        else if (frame_parse_arp_sender(frame, len, mac, ip) && mac != scan.adapter.mac)
        {
            AcquireSRWLockExclusive(&scan.lock);
            size_t before = scan.devices.size();
            device_for(scan, &mac, ip);
            changed = changed || scan.devices.size() != before;
            ReleaseSRWLockExclusive(&scan.lock);
        }
        len = raw_ethernet_receive(raw, frame, sizeof(frame));
    }
    if (changed)
    {
        notify(scan);
    }
}

// Tries the programming port on every address of the PC's subnet, then the other ports on
// whatever is there. Windows' own ARP finds the devices that don't have it.
static void scan_ports(NetScan& scan)
{
    if (scan.adapter.ip == 0 || stopping(scan))
    {
        return;
    }
    set_status(scan, "Trying the AC500's ports on " + scan.adapter.name + "'s subnet...");
    uint32_t first = 0;
    uint32_t count = 0;
    own_range(scan.adapter, first, count);
    std::vector<Probe> wanted;
    for (uint32_t i = 0; i < count; i++)
    {
        if (first + i != scan.adapter.ip)
        {
            wanted.push_back({ INVALID_SOCKET, first + i, PORTS[0].port });
        }
    }
    connect_all(scan, wanted);
    add_neighbors(scan);

    wanted.clear();
    AcquireSRWLockShared(&scan.lock);
    for (const NetDevice& device : scan.devices)
    {
        for (const NetPort& port : PORTS)
        {
            if (is_own_subnet(scan.adapter, device.ip) && port.port != PORTS[0].port)
            {
                wanted.push_back({ INVALID_SOCKET, device.ip, port.port });
            }
        }
    }
    ReleaseSRWLockShared(&scan.lock);
    connect_all(scan, wanted);
}

static void own_range(const NetAdapter& adapter, uint32_t& first, uint32_t& count)
{
    count = 0;
    if (adapter.ip == 0)
    {
        return;
    }
    uint32_t mask = adapter.mask;
    if (~mask >= LARGEST_SCAN)
    {
        mask = SMALL_SUBNET;
    }
    first = (adapter.ip & mask) + 1;
    count = ~mask >= 2 ? ~mask - 1 : 0; // without the network and broadcast addresses
}

static bool is_own_subnet(const NetAdapter& adapter, uint32_t ip)
{
    return adapter.ip != 0 && ip != 0 && (ip & adapter.mask) == (adapter.ip & adapter.mask);
}

static void connect_all(NetScan& scan, const std::vector<Probe>& wanted)
{
    std::vector<Probe> batch;
    for (const Probe& item : wanted)
    {
        if (stopping(scan))
        {
            break;
        }
        Probe probe = item;
        probe.socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (probe.socket == INVALID_SOCKET)
        {
            continue;
        }
        u_long nonblocking = 1;
        ioctlsocket(probe.socket, FIONBIO, &nonblocking);
        // From this adapter, in case another one has the same subnet.
        sockaddr_in local = {};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(scan.adapter.ip);
        bind(probe.socket, (const sockaddr*)&local, sizeof(local));
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_port = htons(probe.port);
        address.sin_addr.s_addr = htonl(probe.ip);
        connect(probe.socket, (const sockaddr*)&address, sizeof(address));
        batch.push_back(probe);
        if (batch.size() == CONNECT_BATCH)
        {
            finish_batch(scan, batch);
        }
    }
    finish_batch(scan, batch);
}

// Waits for the attempts, notes the ones that connected, closes them all. Sends no data.
static void finish_batch(NetScan& scan, std::vector<Probe>& batch)
{
    std::vector<WSAPOLLFD> waiting;
    for (const Probe& probe : batch)
    {
        waiting.push_back({ probe.socket, POLLOUT, 0 });
    }
    ULONGLONG end = GetTickCount64() + CONNECT_WAIT_MS;
    bool changed = false;
    while (!waiting.empty() && GetTickCount64() < end && !stopping(scan))
    {
        if (WSAPoll(waiting.data(), (ULONG)waiting.size(), 100) <= 0)
        {
            continue;
        }
        for (size_t i = 0; i < waiting.size(); i++)
        {
            if (waiting[i].revents == 0)
            {
                continue;
            }
            if ((waiting[i].revents & POLLOUT) != 0 && (waiting[i].revents & POLLERR) == 0)
            {
                AcquireSRWLockExclusive(&scan.lock);
                device_for(scan, nullptr, batch[i].ip).open_ports.push_back(batch[i].port);
                ReleaseSRWLockExclusive(&scan.lock);
                changed = true;
            }
            waiting[i].fd = INVALID_SOCKET; // WSAPoll skips it from now on
            waiting[i].revents = 0;
        }
    }
    for (const Probe& probe : batch)
    {
        closesocket(probe.socket);
    }
    batch.clear();
    if (changed)
    {
        notify(scan);
    }
}

// The addresses Windows resolved on this adapter while we tried to connect.
static void add_neighbors(NetScan& scan)
{
    MIB_IPNET_TABLE2* table = nullptr;
    if (GetIpNetTable2(AF_INET, &table) != NO_ERROR)
    {
        return;
    }
    AcquireSRWLockExclusive(&scan.lock);
    for (ULONG i = 0; i < table->NumEntries; i++)
    {
        const MIB_IPNET_ROW2& row = table->Table[i];
        uint32_t ip = ntohl(row.Address.Ipv4.sin_addr.s_addr);
        bool resolved = row.State == NlnsReachable || row.State == NlnsStale ||
                        row.State == NlnsDelay || row.State == NlnsProbe;
        if (!resolved || row.PhysicalAddressLength != 6 || !is_own_subnet(scan.adapter, ip))
        {
            continue;
        }
        MacAddress mac;
        std::copy(row.PhysicalAddress, row.PhysicalAddress + 6, mac.begin());
        device_for(scan, &mac, ip);
    }
    ReleaseSRWLockExclusive(&scan.lock);
    FreeMibTable(table);
    notify(scan);
}

// The entry for this device, added if it's new. Call with the lock held. One MAC can have
// several addresses (a router): each address is its own entry.
static NetDevice& device_for(NetScan& scan, const MacAddress* mac, uint32_t ip)
{
    for (NetDevice& device : scan.devices)
    {
        bool same_ip = ip != 0 && device.ip == ip;
        bool same_mac = mac != nullptr && device.has_mac && device.mac == *mac;
        bool compatible = mac == nullptr || !device.has_mac || same_mac;
        if ((same_ip && compatible) || (same_mac && (ip == 0 || device.ip == 0)))
        {
            device.ip = ip != 0 ? ip : device.ip;
            if (mac != nullptr)
            {
                device.mac = *mac;
                device.has_mac = true;
            }
            return device;
        }
    }
    NetDevice device;
    device.ip = ip;
    if (mac != nullptr)
    {
        device.mac = *mac;
        device.has_mac = true;
    }
    scan.devices.push_back(device);
    return scan.devices.back();
}

static void set_status(NetScan& scan, const std::string& text)
{
    AcquireSRWLockExclusive(&scan.lock);
    scan.status = text;
    ReleaseSRWLockExclusive(&scan.lock);
    notify(scan);
}

static void notify(NetScan& scan)
{
    if (scan.hwnd != nullptr)
    {
        PostMessageW(scan.hwnd, scan.message, 0, 0);
    }
}

static bool stopping(const NetScan& scan)
{
    return WaitForSingleObject(scan.stop, 0) == WAIT_OBJECT_0;
}

static bool likely_first(const NetDevice& a, const NetDevice& b)
{
    bool a_likely = !net_scan_guess(a).empty();
    bool b_likely = !net_scan_guess(b).empty();
    if (a_likely != b_likely)
    {
        return a_likely;
    }
    if (a.is_profinet != b.is_profinet)
    {
        return a.is_profinet;
    }
    return a.ip < b.ip;
}

static bool real_first(const NetAdapter& a, const NetAdapter& b)
{
    if (a.hardware != b.hardware)
    {
        return a.hardware;
    }
    return !a.wireless && b.wireless;
}
