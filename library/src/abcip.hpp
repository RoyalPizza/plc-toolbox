#pragma once

// Allen-Bradley EtherNet/IP, for CompactLogix and ControlLogix. Built to
// docs/library-design.md section 12; docs/protocol-ethernet-ip.md is the wire reference
// and is cited from the .cpp as [proto section n].
//
// Reached through protocol.cpp; only test tools call these directly.

#include "plc.hpp"

// Starts connecting without waiting; poll until it says 1 connected or -1 failed. 0 is still
// trying.
int abcip_connect_begin(Plc* plc);
int abcip_connect_poll(Plc* plc);

// Both of the above, waiting for the answer. For test/abprobe.
int abcip_connect(Plc* plc);
void abcip_disconnect(Plc* plc); // can wait half a second for the PLC's answer
void abcip_drop(Plc* plc);       // the same without waiting
int abcip_browse(Plc* plc, char names[][MAX_NAME], unsigned char* types, int max);
int abcip_poll_begin(Plc* plc, Tag* tags, int count);
int abcip_poll_read(Plc* plc, Tag* tags, int count, Value* out);
int abcip_write_begin(Plc* plc, Tag* tag, Value value);
int abcip_write_poll(Plc* plc, Tag* tag);
int abcip_idle(Plc* plc);

// ---------------------------------------------------------------------------
//  One CIP message at a time without waiting, for bulk.cpp.
// ---------------------------------------------------------------------------

// The longest message, in either direction, that this connection carries.
int abcip_max_message(const Plc* plc);

// Sends a message. 0, or -1 if one is still in flight or the connection is no good.
int abcip_request_begin(Plc* plc, const unsigned char* cip, int len);

// 0 no answer yet, 1 answered (however late: the caller knows when it asked), -1 the connection is
// no good. On 1, *data points into the receive
// buffer and is good until the next request.
int abcip_request_poll(Plc* plc, int* general_status, unsigned* ext, const unsigned char** data,
                       int* data_len);

void abcip_status_text(int general_status, unsigned ext, char* buf, int size);

// ---------------------------------------------------------------------------
//  The pure functions, exposed for the byte-level harness (section 12.13).
//  Nothing in the library calls them from outside abcip.cpp. With no hardware
//  to point at, these are what can actually be checked, so they are reachable
//  rather than static.
// ---------------------------------------------------------------------------

// "192.168.1.10/1/0" -> the IP, and the route path bytes [proto section 6].
// A bare IP means /1/0. Returns the route length in bytes, or -1.
int abcip_parse_address(const char* addr, char* ip, int ip_size, unsigned char* route,
                        int route_max);

// "Program:Main.Motor.Speed[3]", or Studio's "\Main.Motor.Speed[3]" -> symbolic and member
// segments [proto section 5]. Returns the path length in bytes, always even, or -1.
int abcip_build_tag_path(const char* name, unsigned char* out, int max);

// Section 12.8: a lossless widening is fine, anything else is a mismatch.
int abcip_type_ok(unsigned cip_type, unsigned char tag_type);

// Decodes one atomic value. Sets out->good = 0 and leaves the reason in
// plc_last_error() on a mismatch or a short read.
int abcip_decode_value(unsigned cip_type, const unsigned char* data, int avail,
                       unsigned char tag_type, Value* out);

unsigned abcip_cip_type_for(unsigned char tag_type); // for writes
int abcip_tag_type_for(unsigned cip_type);           // or -1, when no tag type can hold it
const char* abcip_cip_type_name(unsigned cip_type);

// One connected CIP request and its reply, blocking. Not on the protocol table:
// test/abprobe uses it to ask what the table's entries do not -- the processor's
// identity, the whole symbol list, a tag's real type. Returns the general status,
// or -1 on a transport failure. *data points into the device's receive buffer and
// is good until the next request on that device.
int abcip_request(Plc* plc, const unsigned char* cip, int len, unsigned* ext,
                  const unsigned char** data, int* data_len);
