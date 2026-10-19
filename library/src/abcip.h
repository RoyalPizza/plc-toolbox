#ifndef ABCIP_H
#define ABCIP_H

// Allen-Bradley EtherNet/IP, for CompactLogix and ControlLogix. Built to
// docs/library-design.md section 12; docs/protocol-ethernet-ip.md is the wire reference
// and is cited from the .cpp as [proto section n].
//
// Reached through g_protocols[PROTO_ABCIP]; nothing calls these directly.

#include "plc.h"

int  abcip_connect   (Plc *plc);
void abcip_disconnect(Plc *plc);
int  abcip_browse    (Plc *plc, char names[][MAX_NAME], unsigned char *types, int max);
int  abcip_poll_begin(Plc *plc, Tag *tags, int count);
int  abcip_poll_read (Plc *plc, Tag *tags, int count, Value *out);
int  abcip_write     (Plc *plc, Tag *tag, Value value);
int  abcip_idle      (Plc *plc);

// ---------------------------------------------------------------------------
//  The pure functions, exposed for the byte-level harness (section 12.13).
//  Nothing in the library calls them from outside abcip.cpp. With no hardware
//  to point at, these are what can actually be checked, so they are reachable
//  rather than static.
// ---------------------------------------------------------------------------

// "192.168.1.10/1/0" -> the IP, and the route path bytes [proto section 6].
// A bare IP means /1/0. Returns the route length in bytes, or -1.
int abcip_parse_address(const char *addr, char *ip, int ip_size,
                        unsigned char *route, int route_max);

// "Program:Main.Motor.Speed[3]" -> symbolic and member segments
// [proto section 5]. Returns the path length in bytes, always even, or -1.
int abcip_build_tag_path(const char *name, unsigned char *out, int max);

// Section 12.8: a lossless widening is fine, anything else is a mismatch.
int abcip_type_ok(unsigned cip_type, unsigned char tag_type);

// Decodes one atomic value. Sets out->good = 0 and leaves the reason in
// plc_last_error() on a mismatch or a short read.
int abcip_decode_value(unsigned cip_type, const unsigned char *data, int avail,
                       unsigned char tag_type, Value *out);

unsigned    abcip_cip_type_for (unsigned char tag_type);   // for writes
const char *abcip_cip_type_name(unsigned cip_type);

#endif
