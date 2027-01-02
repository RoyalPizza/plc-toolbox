#pragma once

#include "profinet_frames.hpp"
#include "profinet_rpc.hpp"
#include "raw_ethernet.hpp"

#include <cstdint>
#include <string>
#include <vector>

// PROFINET devices: finding them, giving one its name or address, blinking its light, and reading
// its ports and cables. Not a controller and not a device. docs/protocol-profinet.md.
//
// No thread, and nothing here waits: call profinet_tick every 10 ms or so.
//
//     Profinet* pn = profinet_open(adapter, error);
//     profinet_find(pn);
//     each pass: profinet_tick(pn), then look at profinet_devices(pn)
//
// profinet_set_name, profinet_set_ip and profinet_blink are the only calls that send a device
// anything but a question.

struct PnDevice
{
    DcpDevice dcp;
    bool answered = false; // the last search
    PnDetails details;
};

enum class PnChangeKind
{
    NAME,
    IP,
    BLINK,
};

enum class PnChangeState
{
    NONE,
    CHECKING, // that nobody else has this name or address. Nothing was sent to the device yet
    SETTING,  // sent, its answer is waited for
    READING,  // the value is asked for again
    DONE,     // and it has it
    FAILED,
};

struct PnChange
{
    PnChangeKind kind = PnChangeKind::NAME;
    PnChangeState state = PnChangeState::NONE;
    MacAddress mac = {};
    std::string name;
    uint32_t ip = 0;
    uint32_t mask = 0;
    uint32_t gateway = 0;
    bool permanent = true;
    bool sent = false; // whether the device may have been changed
    std::string text;  // what happened, for a person
};

struct Profinet;

// Returns nullptr with the reason in error, such as no Npcap.
Profinet* profinet_open(const RawAdapter& adapter, std::string& error);
void profinet_close(Profinet* pn);

// Diagnostic: sees every DCP and ARP frame just before it is sent, and every DCP frame that came.
typedef void (*PnTrace)(bool sending, const uint8_t* frame, int len);
void profinet_set_trace(Profinet* pn, PnTrace trace);

void profinet_tick(Profinet* pn);

// Asks everybody, three times over about three seconds. Devices that don't answer stay in the list
// with answered off.
void profinet_find(Profinet* pn);
bool profinet_finding(const Profinet* pn);

// The adapter took nothing at the last try: its cable is out, or it was unplugged.
bool profinet_send_failed(const Profinet* pn);

// Everything found since it was opened, in the order found.
const std::vector<PnDevice>& profinet_devices(const Profinet* pn);

// One change at a time, of one device that was found. False with the reason in error when it can't
// begin; then nothing was sent. What becomes of it is in profinet_change.
//
// Before a name or an address is set, the network is asked who has it; afterwards the device is
// asked what it has.
bool profinet_set_name(Profinet* pn, const MacAddress& mac, const std::string& name,
                       std::string& error);
bool profinet_set_ip(Profinet* pn, const MacAddress& mac, uint32_t ip, uint32_t mask,
                     uint32_t gateway, bool permanent, std::string& error);

// Its light blinks for about three seconds.
bool profinet_blink(Profinet* pn, const MacAddress& mac, std::string& error);

const PnChange& profinet_change(const Profinet* pn);
bool profinet_changing(const Profinet* pn);

// Reads the device's details by its IP address: one after the other, in the order asked for. False
// if it has none, or one in another subnet than this PC's.
bool profinet_read_details(Profinet* pn, const MacAddress& mac);
int profinet_details_left(const Profinet* pn);
void profinet_stop_details(Profinet* pn);

// ---------------------------------------------------------------------------
//  Looking at what was found. These send nothing.
// ---------------------------------------------------------------------------

enum class PnLevel
{
    FAULT,
    WARNING,
    NOTE,
};

struct PnProblem
{
    PnLevel level = PnLevel::NOTE;
    std::string text;
};

// What is wrong with this device beside the others.
std::vector<PnProblem> pn_problems(const std::vector<PnDevice>& devices, size_t index,
                                   const RawAdapter& adapter);

// Why this can't be a device's name, or "". advice: it can, but some tools will not take it.
std::string pn_name_problem(const std::string& name, std::string& advice);

// Why this can't be a device's address, or "".
std::string pn_ip_problem(uint32_t ip, uint32_t mask, uint32_t gateway);

// "192.168.0.10" and nothing else. False if it isn't one.
bool pn_ip_parse(const std::string& text, uint32_t& ip);

// The maker by its PROFINET number: the common ones, or "" for others.
const char* pn_vendor_text(uint16_t vendor_id);

// One cable, as the ports at its ends tell it.
struct PnCable
{
    std::string from; // a device's name, or its MAC
    std::string from_port;
    std::string to;
    std::string to_port;
    bool both = false;   // both ends say the same
    std::string problem; // they don't
};
std::vector<PnCable> pn_cables(const std::vector<PnDevice>& devices);

// A list of what should be there, one device to a line: "name" or "name,type". Commas, semicolons
// and tabs part them; '#' begins a comment; a first line that says "name" is a heading. False with
// the line in error.
struct PnExpected
{
    std::string name;
    std::string type; // or ""
};
bool pn_expected_parse(const std::string& text, std::vector<PnExpected>& out, std::string& error);

enum class PnMatch
{
    FOUND,
    MISSING,
    OTHER_TYPE, // the name is there, on another kind of device
    TWICE,      // on more than one
    NOT_LISTED, // found, and not on the list
};
struct PnExpectedRow
{
    PnMatch match = PnMatch::FOUND;
    std::string name;
    std::string expected_type;
    std::string found_type;
    MacAddress mac = {}; // all zero when missing
};
std::vector<PnExpectedRow> pn_expected_compare(const std::vector<PnExpected>& expected,
                                               const std::vector<PnDevice>& devices);
