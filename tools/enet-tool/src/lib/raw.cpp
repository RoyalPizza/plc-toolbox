// PLC Enet Tool - raw Ethernet frames through Npcap (loaded at runtime)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "raw.hpp"
#include "trace.hpp"

// The few libpcap types and functions we use, declared here so the build needs no SDK.
// They match docs/downloaded/npcap/Include/pcap/pcap.h and bpf.h.

struct pcap;
typedef struct pcap pcap_t;

struct pcap_timeval                    // struct timeval on Windows: two 32-bit longs
{
    long tv_sec;
    long tv_usec;
};

struct pcap_pkthdr
{
    pcap_timeval ts;
    uint32_t     caplen;
    uint32_t     len;
};

struct bpf_program
{
    unsigned int bf_len;
    void        *bf_insns;
};

#define PCAP_ERRBUF_SIZE      256
#define PCAP_NETMASK_UNKNOWN  0xffffffff
#define DLT_EN10MB            1

typedef pcap_t     *(*pcap_open_live_fn)(const char *device, int snaplen, int promisc, int to_ms, char *errbuf);
typedef int         (*pcap_setnonblock_fn)(pcap_t *p, int nonblock, char *errbuf);
typedef int         (*pcap_compile_fn)(pcap_t *p, bpf_program *fp, const char *str, int optimize, uint32_t netmask);
typedef int         (*pcap_setfilter_fn)(pcap_t *p, bpf_program *fp);
typedef void        (*pcap_freecode_fn)(bpf_program *fp);
typedef int         (*pcap_datalink_fn)(pcap_t *p);
typedef int         (*pcap_next_ex_fn)(pcap_t *p, pcap_pkthdr **header, const uint8_t **data);
typedef int         (*pcap_sendpacket_fn)(pcap_t *p, const uint8_t *buf, int size);
typedef char       *(*pcap_geterr_fn)(pcap_t *p);
typedef void        (*pcap_close_fn)(pcap_t *p);
typedef const char *(*pcap_lib_version_fn)(void);

static HMODULE             g_wpcap;
static pcap_open_live_fn   p_open_live;
static pcap_setnonblock_fn p_setnonblock;
static pcap_compile_fn     p_compile;
static pcap_setfilter_fn   p_setfilter;
static pcap_freecode_fn    p_freecode;
static pcap_datalink_fn    p_datalink;
static pcap_next_ex_fn     p_next_ex;
static pcap_sendpacket_fn  p_sendpacket;
static pcap_geterr_fn      p_geterr;
static pcap_close_fn       p_close;
static pcap_lib_version_fn p_lib_version;

static char g_error[PCAP_ERRBUF_SIZE + 64];

const char *raw_last_error(void)
{
    return g_error;
}

bool raw_init(void)
{
    if (g_wpcap)
        return true;

    // Npcap installs to System32\Npcap. Loading by full path with LOAD_WITH_ALTERED_SEARCH_PATH
    // makes wpcap.dll find Packet.dll next to it without changing the process DLL search path.
    char path[MAX_PATH];
    UINT len = GetSystemDirectoryA(path, MAX_PATH);
    if (len == 0 || len > MAX_PATH - 32)
    {
        snprintf(g_error, sizeof(g_error), "GetSystemDirectory failed");
        trace("raw", "ERROR %s", g_error);
        return false;
    }
    strcat_s(path, sizeof(path), "\\Npcap\\wpcap.dll");

    HMODULE dll = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll)
    {
        snprintf(g_error, sizeof(g_error), "Npcap is not installed (%s not found). Get it from https://npcap.com", path);
        trace("raw", "ERROR %s", g_error);
        return false;
    }

    p_open_live   = (pcap_open_live_fn)GetProcAddress(dll, "pcap_open_live");
    p_setnonblock = (pcap_setnonblock_fn)GetProcAddress(dll, "pcap_setnonblock");
    p_compile     = (pcap_compile_fn)GetProcAddress(dll, "pcap_compile");
    p_setfilter   = (pcap_setfilter_fn)GetProcAddress(dll, "pcap_setfilter");
    p_freecode    = (pcap_freecode_fn)GetProcAddress(dll, "pcap_freecode");
    p_datalink    = (pcap_datalink_fn)GetProcAddress(dll, "pcap_datalink");
    p_next_ex     = (pcap_next_ex_fn)GetProcAddress(dll, "pcap_next_ex");
    p_sendpacket  = (pcap_sendpacket_fn)GetProcAddress(dll, "pcap_sendpacket");
    p_geterr      = (pcap_geterr_fn)GetProcAddress(dll, "pcap_geterr");
    p_close       = (pcap_close_fn)GetProcAddress(dll, "pcap_close");
    p_lib_version = (pcap_lib_version_fn)GetProcAddress(dll, "pcap_lib_version");

    if (!p_open_live || !p_setnonblock || !p_compile || !p_setfilter || !p_freecode || !p_datalink ||
        !p_next_ex || !p_sendpacket || !p_geterr || !p_close || !p_lib_version)
    {
        snprintf(g_error, sizeof(g_error), "wpcap.dll is missing expected functions (Npcap too old?)");
        trace("raw", "ERROR %s", g_error);
        FreeLibrary(dll);
        return false;
    }

    g_wpcap = dll;
    trace("raw", "loaded %s: %s", path, p_lib_version());
    return true;
}

const char *raw_version(void)
{
    return g_wpcap ? p_lib_version() : "";
}

RawHandle raw_open(const char *adapter_guid, const char *filter)
{
    if (!g_wpcap)
    {
        snprintf(g_error, sizeof(g_error), "Npcap is not loaded");
        trace("raw", "ERROR %s", g_error);
        return NULL;
    }

    char device[128];
    char errbuf[PCAP_ERRBUF_SIZE] = "";
    snprintf(device, sizeof(device), "\\Device\\NPF_%s", adapter_guid);

    // 256-byte snapshot is plenty for ARP; not promiscuous; 1 ms read timeout
    pcap_t *p = p_open_live(device, 256, 0, 1, errbuf);
    if (!p)
    {
        snprintf(g_error, sizeof(g_error), "pcap_open_live %s: %s", device, errbuf);
        trace("raw", "ERROR %s", g_error);
        return NULL;
    }

    if (p_datalink(p) != DLT_EN10MB)
    {
        snprintf(g_error, sizeof(g_error), "adapter is not Ethernet (link type %d)", p_datalink(p));
        trace("raw", "ERROR %s", g_error);
        p_close(p);
        return NULL;
    }

    if (p_setnonblock(p, 1, errbuf) != 0)
    {
        snprintf(g_error, sizeof(g_error), "pcap_setnonblock: %s", errbuf);
        trace("raw", "ERROR %s", g_error);
        p_close(p);
        return NULL;
    }

    if (filter)
    {
        bpf_program program;
        if (p_compile(p, &program, filter, 1, PCAP_NETMASK_UNKNOWN) != 0)
        {
            snprintf(g_error, sizeof(g_error), "pcap_compile \"%s\": %s", filter, p_geterr(p));
            trace("raw", "ERROR %s", g_error);
            p_close(p);
            return NULL;
        }
        int result = p_setfilter(p, &program);
        p_freecode(&program);
        if (result != 0)
        {
            snprintf(g_error, sizeof(g_error), "pcap_setfilter: %s", p_geterr(p));
            trace("raw", "ERROR %s", g_error);
            p_close(p);
            return NULL;
        }
    }

    trace("raw", "opened %s, filter \"%s\"", device, filter ? filter : "");
    return (RawHandle)p;
}

int raw_recv(RawHandle h, uint8_t *buf, int cap)
{
    pcap_t        *p = (pcap_t *)h;
    pcap_pkthdr   *header = NULL;
    const uint8_t *data = NULL;

    int result = p_next_ex(p, &header, &data);
    if (result == 0)
        return 0;
    if (result != 1)
    {
        snprintf(g_error, sizeof(g_error), "pcap_next_ex: %s", p_geterr(p));
        trace("raw", "ERROR %s", g_error);
        return -1;
    }

    int len = ((int)header->caplen < cap) ? (int)header->caplen : cap;
    memcpy(buf, data, len);
    trace_hex("raw", "frame received", buf, len);
    return len;
}

bool raw_send(RawHandle h, const uint8_t *frame, int len)
{
    pcap_t *p = (pcap_t *)h;

    if (p_sendpacket(p, frame, len) != 0)
    {
        snprintf(g_error, sizeof(g_error), "pcap_sendpacket: %s", p_geterr(p));
        trace("raw", "ERROR %s", g_error);
        return false;
    }
    trace_hex("raw", "frame sent", frame, len);
    return true;
}

void raw_close(RawHandle h)
{
    if (h)
    {
        trace("raw", "closed");
        p_close((pcap_t *)h);
    }
}
