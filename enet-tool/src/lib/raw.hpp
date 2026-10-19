// PLC Enet Tool - raw Ethernet frames through Npcap
//
// Npcap is optional. raw_init() loads it at runtime; if it isn't installed, raw_init() fails and
// the ARP features are unavailable. Everything else works without it.
// Reference: docs/downloaded/npcap/ (SDK headers and docs).

#ifndef RAW_HPP
#define RAW_HPP

#include <stdint.h>

typedef void *RawHandle;

// Loads Npcap's wpcap.dll. Safe to call more than once. False if Npcap isn't installed.
bool raw_init(void);

// Npcap / libpcap version text. Only valid after raw_init() succeeds.
const char *raw_version(void);

// Opens an adapter by its GUID ("{...}", NetAdapter.guid) with a BPF capture filter (e.g. "arp").
// Non-blocking, not promiscuous. Returns NULL on error.
RawHandle raw_open(const char *adapter_guid, const char *filter);

// Non-blocking. Returns the frame length (truncated to cap), 0 if nothing is waiting, -1 on error.
int raw_recv(RawHandle h, uint8_t *buf, int cap);

// Sends one complete Ethernet frame (no FCS).
bool raw_send(RawHandle h, const uint8_t *frame, int len);

void raw_close(RawHandle h);

const char *raw_last_error(void);

#endif
