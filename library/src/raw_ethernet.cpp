#include "raw_ethernet.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

// The few parts of Npcap's libpcap API used here (pcap.h, bpf.h), so the build needs no SDK.
struct PcapHeader
{
    long seconds; // struct timeval on Windows: two 32-bit longs
    long microseconds;
    uint32_t captured_len;
    uint32_t len;
};

struct BpfProgram
{
    unsigned int len;
    void* instructions;
};

typedef void* (*PcapOpenLive)(const char* device, int snapshot, int promiscuous, int timeout_ms,
                              char* error);
typedef int (*PcapSetNonblock)(void* pcap, int nonblock, char* error);
typedef int (*PcapCompile)(void* pcap, BpfProgram* program, const char* text, int optimize,
                           uint32_t netmask);
typedef int (*PcapSetFilter)(void* pcap, BpfProgram* program);
typedef void (*PcapFreeCode)(BpfProgram* program);
typedef int (*PcapDatalink)(void* pcap);
typedef int (*PcapNextEx)(void* pcap, PcapHeader** header, const uint8_t** data);
typedef int (*PcapSendPacket)(void* pcap, const uint8_t* data, int len);
typedef void (*PcapClose)(void* pcap);

struct RawEthernet
{
    void* pcap = nullptr;
    SOCKET simulator = INVALID_SOCKET; // in place of pcap
};

// Npcap's functions, once loaded. The DLL stays loaded until the program ends.
struct Pcap
{
    HMODULE dll = nullptr;
    PcapOpenLive open_live = nullptr;
    PcapSetNonblock set_nonblock = nullptr;
    PcapCompile compile = nullptr;
    PcapSetFilter set_filter = nullptr;
    PcapFreeCode free_code = nullptr;
    PcapDatalink datalink = nullptr;
    PcapNextEx next_ex = nullptr;
    PcapSendPacket send_packet = nullptr;
    PcapClose close = nullptr;
};

constexpr size_t PCAP_ERROR_SIZE = 256;
constexpr int SNAPSHOT_LEN = 1600; // a whole frame
constexpr int DATALINK_ETHERNET = 1;
constexpr uint32_t NETMASK_UNKNOWN = 0xFFFFFFFF;
constexpr const wchar_t* PCAP_DLL = L"\\Npcap\\wpcap.dll";

static Pcap pcap;

static bool load_pcap();
static bool is_simulator(const std::string& guid);
static RawEthernet* open_simulator(const std::string& guid, std::string& error);
static bool real_first(const RawAdapter& a, const RawAdapter& b);

bool raw_ethernet_available(const std::string& adapter_guid)
{
    return is_simulator(adapter_guid) || load_pcap();
}

static bool load_pcap()
{
    if (pcap.dll != nullptr)
    {
        return true;
    }

    // By full path, with the altered search path, so wpcap.dll finds the Packet.dll next to it.
    wchar_t path[MAX_PATH];
    UINT len = GetSystemDirectoryW(path, MAX_PATH);
    if (len == 0 || len + wcslen(PCAP_DLL) >= MAX_PATH)
    {
        return false;
    }
    wcscat_s(path, PCAP_DLL);
    HMODULE dll = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (dll == nullptr)
    {
        return false;
    }

    pcap.open_live = (PcapOpenLive)(void*)GetProcAddress(dll, "pcap_open_live");
    pcap.set_nonblock = (PcapSetNonblock)(void*)GetProcAddress(dll, "pcap_setnonblock");
    pcap.compile = (PcapCompile)(void*)GetProcAddress(dll, "pcap_compile");
    pcap.set_filter = (PcapSetFilter)(void*)GetProcAddress(dll, "pcap_setfilter");
    pcap.free_code = (PcapFreeCode)(void*)GetProcAddress(dll, "pcap_freecode");
    pcap.datalink = (PcapDatalink)(void*)GetProcAddress(dll, "pcap_datalink");
    pcap.next_ex = (PcapNextEx)(void*)GetProcAddress(dll, "pcap_next_ex");
    pcap.send_packet = (PcapSendPacket)(void*)GetProcAddress(dll, "pcap_sendpacket");
    pcap.close = (PcapClose)(void*)GetProcAddress(dll, "pcap_close");
    if (pcap.open_live == nullptr || pcap.set_nonblock == nullptr || pcap.compile == nullptr ||
        pcap.set_filter == nullptr || pcap.free_code == nullptr || pcap.datalink == nullptr ||
        pcap.next_ex == nullptr || pcap.send_packet == nullptr || pcap.close == nullptr)
    {
        FreeLibrary(dll);
        return false;
    }
    pcap.dll = dll;
    return true;
}

RawEthernet* raw_ethernet_create(const std::string& adapter_guid, const char* filter,
                                 std::string& error)
{
    if (is_simulator(adapter_guid))
    {
        return open_simulator(adapter_guid, error);
    }
    if (!load_pcap())
    {
        error = "Npcap is not installed";
        return nullptr;
    }

    char message[PCAP_ERROR_SIZE] = {};
    std::string device = "\\Device\\NPF_" + adapter_guid;
    void* handle = pcap.open_live(device.c_str(), SNAPSHOT_LEN, 1, 1, message);
    if (handle == nullptr)
    {
        error = message;
        return nullptr;
    }

    BpfProgram program = {};
    bool ok = pcap.datalink(handle) == DATALINK_ETHERNET &&
              pcap.set_nonblock(handle, 1, message) == 0 &&
              pcap.compile(handle, &program, filter, 1, NETMASK_UNKNOWN) == 0;
    if (ok)
    {
        ok = pcap.set_filter(handle, &program) == 0;
        pcap.free_code(&program);
    }
    if (!ok)
    {
        error = "this adapter can't capture Ethernet frames";
        pcap.close(handle);
        return nullptr;
    }

    RawEthernet* raw = new RawEthernet;
    raw->pcap = handle;
    return raw;
}

void raw_ethernet_destroy(RawEthernet* raw)
{
    if (raw == nullptr)
    {
        return;
    }
    if (raw->simulator != INVALID_SOCKET)
    {
        closesocket(raw->simulator);
    }
    else
    {
        pcap.close(raw->pcap);
    }
    delete raw;
}

int raw_ethernet_receive(RawEthernet* raw, uint8_t* buffer, int capacity)
{
    if (raw->simulator != INVALID_SOCKET)
    {
        int got = recv(raw->simulator, (char*)buffer, capacity, 0);
        return got > 0 ? got : 0; // nothing waiting, or no simulator running
    }
    PcapHeader* header = nullptr;
    const uint8_t* data = nullptr;
    int result = pcap.next_ex(raw->pcap, &header, &data);
    if (result <= 0)
    {
        return result == 0 ? 0 : -1;
    }
    int len = std::min((int)header->captured_len, capacity);
    memcpy(buffer, data, (size_t)len);
    return len;
}

bool raw_ethernet_send(RawEthernet* raw, const uint8_t* frame, int len)
{
    if (raw->simulator != INVALID_SOCKET)
    {
        // Fails once after each frame that no simulator took; that is an empty network.
        send(raw->simulator, (const char*)frame, len, 0);
        return true;
    }
    return pcap.send_packet(raw->pcap, frame, len) == 0;
}

static bool is_simulator(const std::string& guid)
{
    return guid.compare(0, strlen(RAW_SIMULATOR_GUID), RAW_SIMULATOR_GUID) == 0;
}

static RawEthernet* open_simulator(const std::string& guid, std::string& error)
{
    char ip[16] = "127.0.0.1";
    int port = RAW_SIMULATOR_PORT;
    sscanf_s(guid.c_str(), "simulator:%15[0-9.]:%d", ip, (unsigned)sizeof(ip), &port);
    SOCKET wire = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons((u_short)port);
    inet_pton(AF_INET, ip, &address.sin_addr);
    u_long nonblocking = 1;
    if (wire == INVALID_SOCKET || ioctlsocket(wire, FIONBIO, &nonblocking) != 0 ||
        connect(wire, (const sockaddr*)&address, sizeof(address)) != 0)
    {
        error = "can't open the simulator's socket";
        closesocket(wire);
        return nullptr;
    }
    RawEthernet* raw = new RawEthernet;
    raw->simulator = wire;
    return raw;
}

void raw_ethernet_list_adapters(std::vector<RawAdapter>& out)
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
        RawAdapter adapter;
        char name[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, item->FriendlyName, -1, name, (int)sizeof(name) - 1,
                            nullptr, nullptr);
        adapter.name = name;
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

static bool real_first(const RawAdapter& a, const RawAdapter& b)
{
    if (a.hardware != b.hardware)
    {
        return a.hardware;
    }
    return !a.wireless && b.wireless;
}
