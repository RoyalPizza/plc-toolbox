#pragma once

// A virtual Logix processor. It speaks real EtherNet/IP on TCP 44818, so an app connects to it as
// to a PLC. What the PLC does with its tags is the program's own code, run between ticks as a
// processor runs its ladder:
//
//     Vplc* plc = vplc_create();
//     int run = vplc_add_tag(plc, "Line.Run", TAG_BOOL, 1);
//     vplc_listen(plc, "127.0.0.1");
//     while (running)
//     {
//         vplc_tick(plc);
//         ... look at tags with vplc_get, change them with vplc_set ...
//         net_sleep(1);
//     }
//
// A program may have several, each on an address of its own, such as 127.0.0.1 and 127.0.0.2. They
// share nothing. It sits in slot 0. Written from docs/protocol-ethernet-ip.md.

#include "plc.hpp"

#include <string>

struct Vplc;

// What a tag or a member can be: TAG_BOOL, TAG_INT, TAG_DINT, TAG_REAL, one of these, or a type
// made with vplc_add_type.
enum
{
    VPLC_SINT = 16,
    VPLC_LINT,
    VPLC_USINT,
    VPLC_UINT,
    VPLC_UDINT,
    VPLC_ULINT,
    VPLC_LREAL,
    VPLC_DWORD,  // what an array of BOOL really is: 32 of them each
    VPLC_STRING, // the predefined structure: LEN, and 82 characters of DATA
};

Vplc* vplc_create();
void vplc_destroy(Vplc* vplc); // closes every connection

// Adds a tag of count elements, all zero; count 1 is a plain tag. The name may be a member's
// ("Station.Clear") or a program's ("Program:Main.Run"). Returns the tag's index, or -1 for a name
// that is taken or can't be one. An array of BOOL is refused: on a real processor it is DWORDs.
int vplc_add_tag(Vplc* vplc, const char* name, int type, int count);

// Makes an array one of two or three dimensions, third 0 for two: 12 elements as [3,4]. 0, or -1
// when they do not multiply to its count.
int vplc_set_dimensions(Vplc* vplc, int tag, int first, int second, int third);

// A UDT, laid out as a real processor does it: members on their own boundaries, and BOOLs in
// hidden SINT members. Add its members, then tags of it. A member's type is any of the above, or a
// UDT that was made before this one. For an array of BOOL use VPLC_DWORD. Returns the type, or -1.
int vplc_add_type(Vplc* vplc, const char* name);
// A name with a colon ("AB:Embedded:I") makes a module's type, and TIMER, COUNTER and CONTROL are
// predefined ones: clients must read those, and anything with one inside, member by member.
// The same for a UDT with a member that allows no access from outside.
void vplc_set_secret_member(Vplc* vplc, int type);
// 0, or -1: a name that is taken, or a type that a tag or another type already uses.
int vplc_add_member(Vplc* vplc, int type, const char* name, int member_type, int count);

// Members by path, for the program's own code: "Pump1.Motor.Speed", "Line[2].Name". An element of
// a VPLC_DWORD is one BOOL, as in Studio: "Flags[37]". Text is a string's. Setting returns 0, or
// -1 when there is no such thing; reading gives zero or nothing then.
int64_t vplc_get_integer(const Vplc* vplc, const char* path);
double vplc_get_real(const Vplc* vplc, const char* path);
std::string vplc_get_text(const Vplc* vplc, const char* path);
int vplc_set_integer(Vplc* vplc, const char* path, int64_t value);
int vplc_set_real(Vplc* vplc, const char* path, double value);
int vplc_set_text(Vplc* vplc, const char* path, const char* text); // cut to what fits

// Takes a tag away, as deleting it online does. Its index is never used again; its instance number
// is, by the next tag added.
void vplc_remove_tag(Vplc* vplc, int tag);

// A new program. From begin to end, requests for tags are answered "path unknown" (05). In
// between, tags and types may be added, removed and changed: vplc_clear_type empties a type, in
// use or not, to be given members again. At the end the instance numbers are dealt out anew, so
// that an old number reads another tag, and the tags of a type that changed are back at zero.
void vplc_download_begin(Vplc* vplc);
int vplc_clear_type(Vplc* vplc, int type);
void vplc_download_end(Vplc* vplc);

// What the processor says of itself.
enum class VplcMode
{
    RUN,
    PROGRAM,
    FAULTED,
};
void vplc_set_mode(Vplc* vplc, VplcMode mode);

// Clients that write it are refused, as with External Access set to Read Only.
void vplc_set_read_only(Vplc* vplc, int tag, bool read_only);

// Clients that read it are refused, though it is in the list. What a real processor does with
// External Access None is not known.
void vplc_set_secret_tag(Vplc* vplc, int tag, bool secret);

// Starts answering on one address of this computer. 0, or -1 with the reason in plc_last_error().
int vplc_listen(Vplc* vplc, const char* ip);

// Takes new clients and answers what has arrived. Never waits.
void vplc_tick(Vplc* vplc);

// A plain tag's value, by index. A tag or element that does not exist reads as a bad value, and
// setting it does nothing. The value takes the tag's own type; other whole numbers come as a DINT
// and LREAL as a REAL. A structure has none: use the paths above.
Value vplc_get(const Vplc* vplc, int tag, int element);
void vplc_set(Vplc* vplc, int tag, int element, Value value);

int vplc_client_count(const Vplc* vplc);      // programs connected over TCP
int vplc_connection_count(const Vplc* vplc);  // CIP connections held, abandoned ones included
int64_t vplc_request_count(const Vplc* vplc); // requests arrived since the start

// Faults, for tests.
void vplc_set_silent(Vplc* vplc, bool silent);    // accepts clients, then never answers
void vplc_set_quiet_after(Vplc* vplc, int count); // goes silent this many requests into each
                                                  // client's stay; 0 for never
void vplc_set_refuse_large_open(Vplc* vplc, bool refuse);
void vplc_set_connection_limit(Vplc* vplc, int limit);
void vplc_set_old_firmware(Vplc* vplc, bool old);       // version 20: tags by name only
void vplc_set_no_change_markers(Vplc* vplc, bool none); // refuses class 0xAC
void vplc_set_odd_marker_count(Vplc* vplc, bool odd);   // class 0xAC says it has 2 attributes and
                                                        // sends all 5, as printed in PM020 p. 55
void vplc_set_locked(Vplc* vplc, bool locked);          // CPU Lock: class 0xAC answers 10
void vplc_set_stuck_markers(Vplc* vplc, bool stuck); // class 0xAC says the same whatever changes
void vplc_set_status_word(Vplc* vplc,
                          unsigned word); // the Identity's, whatever the mode; 0 for none

// Two tags of one type, each read under the other's number: what a client sees that did not notice
// a download. By name they are right. -1 and -1 for none.
void vplc_set_crossed_tags(Vplc* vplc, int tag, int other);

// Clients that ask for the type's definition are refused.
void vplc_set_no_definition(Vplc* vplc, int type, bool none);

// The type's definition gives its first two plain members of one size each other's place.
void vplc_set_wrong_definition(Vplc* vplc, int type, bool wrong);
void vplc_drop_clients(Vplc* vplc); // a pulled cable: closes every socket
