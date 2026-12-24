#include "table_columns.hpp"

#include "enip.hpp"

#include <algorithm>
#include <cstring>
#include <string>

constexpr double FAULTED_FIRST = 65536.0; // above any status word, so faulted devices group
constexpr double REVISION_MINOR_SCALE = 1000.0;
constexpr double LINK_SPEED_SCALE = 2.0; // speed x 2, plus 1 for full duplex

struct ColumnText
{
    const char* name;
    const char* help;
};

// Shared by all three tables.
constexpr ColumnText NAME_TEXT = {
    "Name",
    "Your name for the device, from its name = line in devices.ini (\"-\" until you add one). "
    "Use the same name as the module in the Studio 5000 I/O tree so a row here leads straight to "
    "it there. It is also written to every CSV file.",
};
constexpr ColumnText IP_TEXT = {
    "IP",
    "The device's IPv4 address, from devices.ini. The program opens an EtherNet/IP session to "
    "TCP port 44818 at this address and asks the device about itself. Sorts as numbers, so "
    "10.0.0.9 comes before 10.0.0.10.",
};

constexpr ColumnText DEVICE_TEXT[] = {
    NAME_TEXT,
    IP_TEXT,
    { "Result",
      "How the read went. OK: the device answered every request. Partial: it answered, but some "
      "requests failed or timed out (First Error says which). No Answer: no EtherNet/IP session "
      "could be opened at all, so the device is off, unreachable from this PC, or not at this "
      "address." },
    { "Product",
      "The product name the device reports about itself (its CIP Identity), for example "
      "1734-AENTR/C. If it isn't what the I/O tree in Studio 5000 expects, the controller's "
      "electronic keying can refuse its connections." },
    { "Revision",
      "The firmware revision the device reports, major.minor. Compare it with the revision set "
      "for the module in Studio 5000: with keying set to Exact Match or Compatible Module, a "
      "different revision can make the controller's connections fail." },
    { "Status",
      "The device's own status word, decoded. Owned: a controller holds an I/O connection to it. "
      "Configured: it has been given a configuration. A faulted I/O connection: at least one "
      "connection to it has timed out or been refused (for an adapter, often a module in its "
      "rack). Minor or major fault: the device reports a fault of its own." },
    { "Ring Topology",
      "What the device's DLR (Device Level Ring) object says about the network it is on. Ring: "
      "it hears a ring supervisor's beacons, so it is part of a running ring. Linear: it doesn't, "
      "because it is cabled on one port only or the ring isn't running. Blank: the device has no "
      "DLR support." },
    { "Ring Status",
      "The ring's state as this device sees it right now. Normal: the ring is closed. Ring Fault: "
      "the ring is open somewhere (a cable, a connector or a device off) and traffic goes the "
      "other way round. Unexpected Loop: a loop the supervisor didn't make. Partial Network "
      "Fault: beacons get through in one direction only. Rapid Fault/Restore: the ring keeps "
      "breaking and healing, typically a loose connector." },
    { "Ring Supervisor (IP, MAC)",
      "The ring supervisor this device hears beacons from: the device (often a switch) that "
      "manages the ring. Every device in one ring shows the same supervisor. A switch may report "
      "IP 0.0.0.0. Different supervisors mean different rings; all zeros means no supervisor is "
      "heard." },
    { "I/O Connections (Open / Limit)",
      "I/O connections the adapter has open, out of how many it can hold, from its web page. "
      "Filled only by Read Web Pages, not by Refresh: the numbers are from the last time that "
      "ran. Red when every one is in use. A dash: not read, or not an adapter this works on." },
};

// Connection Manager counters, in probe.hpp's order.
constexpr const char* CONNECTION_COUNTER_HELP[CONNECTION_COUNTER_COUNT] = {
    "Requests to open a CIP connection this device has received since it started: the "
    "controller's I/O connections plus messaging connections (Studio 5000, HMIs, MSG "
    "instructions). Normally a small number that only grows when connections are made again. A "
    "large or climbing number means connections keep dropping or being refused and retried.",

    "Open requests refused because the request itself was malformed or had invalid parameters. "
    "Rare. It points at the controller's configuration for this device (for example a wrong "
    "connection size) rather than at the network.",

    "Open requests refused because the device had no room for another connection: out of "
    "connections (an AENTR takes 20 I/O connections), buffers or bandwidth. A climbing count "
    "means more connections are configured for this device than it can hold.",

    "Open requests refused for any other reason, for example a module in the rack that is "
    "missing, failed, or doesn't match its configuration (catalog number or firmware). The "
    "controller retries every few seconds, so one bad module makes this climb steadily: "
    "thousands here usually means one connection that never opens.",

    "Requests to close a connection, for example when the controller goes to Program mode, a "
    "module is inhibited, or a project is downloaded. Normal in small numbers.",

    "Close requests refused because the request itself was malformed. Should be 0; anything "
    "here points at whatever sent the close (usually the controller), not at the network.",

    "Close requests refused for other reasons, usually a close for a connection the device no "
    "longer has because it had already timed out. Should be 0 or small.",

    "Connections that were open and then timed out because packets stopped arriving in time "
    "(RPI times the timeout multiplier). Each one was an I/O connection fault somewhere. "
    "Climbing timeouts with clean port counters point at network delays or a ring fault; "
    "together with port errors, at cabling.",
};

constexpr ColumnText DEVICE_TAIL_TEXT[] = {
    { "Port Errors",
      "Every error counter of every Ethernet port of this device added together: FCS, "
      "alignment, collisions, MAC errors, errors and discards. Anything above 0 is worth a look "
      "on the Ports tab, which shows which port and which kind. Counts since the device started "
      "or since its counters were last reset." },
    { "Standard Modules",
      "Modules in this adapter's rack that aren't safety modules: digital, analog, specialty. Only "
      "modules that answered are counted; a slot that didn't is in Bad Mod. A dash: no rack was "
      "read." },
    { "Safety Modules",
      "POINT Guard safety modules in this adapter's rack (1734-IB8S, OB8S, OBV2S, IE4S). Each can "
      "use up to 2 of the adapter's 20 connections (1734-UM013). Only modules that answered are "
      "counted; a slot that didn't is in Bad Mod. A dash: no rack was read." },
    { "Modules Not Answering or Faulted",
      "Rack slots that didn't answer when asked through the adapter's backplane, or that report "
      "a fault. An empty, failed, unpowered or wrong module shows here. The Modules tab shows "
      "which slot and the error." },
    { "Serial",
      "The serial number the device reports, in hexadecimal as RSLinx and Studio 5000 show it. "
      "Useful to tell whether a device has been swapped since the last snapshot." },
    { "First Error",
      "The first thing that went wrong reading this device, with the CIP status code: for "
      "example no reply in time, or a request the device refused. Blank when everything was "
      "read." },
};

constexpr ColumnText PORT_TEXT[] = {
    NAME_TEXT,
    IP_TEXT,
    { "Port",
      "The Ethernet port: its number (the CIP Ethernet Link instance) and the label the device "
      "gives it. On an AENTR, ports 1 and 2 are the two RJ45 jacks. Some devices also list an "
      "internal port." },
    { "Link",
      "Link state, speed and duplex. 100M full is normal for POINT adapters. Link down: nothing "
      "is plugged in, or the cable or the device at the other end is dead; in a ring, the two "
      "ports either side of a break show link down. HALF (half duplex): the two ends disagree on "
      "duplex, which causes collisions and lost packets." },
    { "Error Total",
      "Every error counter of this port added together (all the error columns to the right). 0 "
      "is what you want. Counts since the device started or since its counters were last "
      "reset." },
};

// Interface counters, in probe.hpp's order.
constexpr const char* INTERFACE_COUNTER_HELP[INTERFACE_COUNTER_COUNT] = {
    "Bytes received on this port, errors included: how much traffic reaches the device. Much "
    "more than its own I/O needs means it is seeing traffic meant for others (flooding).",

    "Packets received that were addressed to this device alone (unicast): messages to it, and "
    "I/O data sent to it directly.",

    "Packets received that were sent to many devices at once: multicast (often I/O data a "
    "controller sends to several devices) and broadcast. A very high count compared with "
    "unicast can mean a broadcast storm or a loop.",

    "Received packets the device dropped even though they had no errors, because it had no room "
    "to take them (buffers full). Climbing discards mean the device is flooded with more "
    "traffic than it can handle.",

    "Received packets that had errors and couldn't be delivered. The media counters (FCS, "
    "alignment, frame too long, MAC receive errors) show which kind of error.",

    "Received packets for a protocol the device doesn't use, for example another vendor's "
    "broadcasts, LLDP or IPv6. Usually harmless: it only shows what else is on the network.",

    "Bytes sent on this port: how much traffic the device puts out. An adapter normally sends "
    "and receives similar amounts; a big difference shows which way most of the traffic goes.",

    "Packets sent to a single device (unicast): replies to messages, and I/O data.",

    "Packets sent to many devices at once (multicast and broadcast).",

    "Packets the device had to send but dropped because its send queue was full. The port "
    "couldn't keep up with what the device wanted to send.",

    "Packets the device couldn't send because of errors. The media counters (collisions, MAC "
    "transmit errors, carrier sense) show which kind.",
};

// Media counters, in probe.hpp's order.
constexpr const char* MEDIA_COUNTER_HELP[MEDIA_COUNTER_COUNT] = {
    "Received frames that weren't a whole number of bytes long and also failed the checksum. "
    "Caused by electrical noise, a bad cable or connector, or a duplex mismatch. Usually seen "
    "together with FCS errors.",

    "Received frames whose checksum (the Frame Check Sequence at the end of every Ethernet "
    "frame) was wrong: the frame was damaged on the way. The most common sign of a bad cable, a "
    "bad connector, noise (for example a cable run next to drive output wiring) or a failing "
    "port at the other end. Errors on one port point at that link.",

    "Frames that collided with another frame once and were sent again. Collisions only happen "
    "on half-duplex links: on a full-duplex link any count here means the two ends disagree on "
    "duplex.",

    "Frames that collided more than once before they got through. Same causes as single "
    "collisions, but more traffic or a worse duplex mismatch.",

    "SQE (Signal Quality Error) test failures: an old 10 Mbit/s transceiver self-test. Should "
    "be 0 and means nothing on 100 Mbit/s links.",

    "Frames that had to wait because the line was busy before they could be sent. Only happens "
    "on half-duplex links and isn't an error by itself (not counted in the error totals); on a "
    "full-duplex link it should be 0.",

    "Collisions noticed after the first 64 bytes of a frame were already sent, so the frame is "
    "lost. The classic sign of a duplex mismatch (one end full, the other half), or of a cable "
    "longer than Ethernet allows.",

    "Frames given up after 16 collisions in a row: dropped. A bad duplex mismatch or a "
    "half-duplex link that is badly overloaded.",

    "Frames the port's own Ethernet hardware (the MAC, media access controller) failed to send "
    "for internal reasons, not collisions. Transmit means sending. Points at the device itself "
    "struggling: overloaded, or a hardware problem.",

    "Times the port lost the carrier (the signal on the line) while sending: the link "
    "flickered. A loose or damaged connector, a damaged cable, or the device at the other end "
    "resetting.",

    "Received frames longer than Ethernet allows (1518 bytes, or 1522 with a VLAN tag). Often a "
    "switch port sending tagged or jumbo frames the device doesn't expect, or frames damaged on "
    "the way.",

    "Frames the port's own Ethernet hardware (the MAC) failed to receive for internal reasons, "
    "for example its receive buffer overflowing, and that no other counter covers. Receive "
    "means taking in. The device couldn't keep up with what arrived.",
};

constexpr ColumnText PORT_MAC_TEXT = {
    "MAC",
    "The port's MAC (hardware) address, burned in at the factory. The first three bytes name "
    "the maker.",
};

constexpr ColumnText MODULE_TEXT[] = {
    NAME_TEXT,
    IP_TEXT,
    { "Slot",
      "The module's position in the POINT rack, counted from the adapter (slot 0). The program "
      "asks each slot who it is through the adapter's backplane (CIP routing over port 1)." },
    { "Product",
      "The catalog name the module reports, for example 1734-IB8S/B. No answer: the slot didn't "
      "reply, so it is empty, the module has failed, has no backplane power, or its terminal "
      "base is bad. Compare with the I/O tree in Studio 5000." },
    { "Revision",
      "The module's firmware revision, major.minor. A different revision from the one configured "
      "in Studio 5000 can make its connection fail when keying is strict." },
    { "Status",
      "The module's own status word, decoded: owned by a controller, configured, its I/O "
      "connection state, and any minor or major fault it reports." },
    { "Serial",
      "The serial number the module reports, in hexadecimal. Useful to tell whether a module "
      "has been swapped." },
    { "Error",
      "Why the slot didn't answer, as the CIP status from the adapter. 0x0204 Unconnected "
      "request timed out: the adapter got no reply from that slot. Blank when the module "
      "answered." },
};

// Troubleshooting, by column. Counters count since the device started or since its counters
// were last reset, so the usual test is: reset, refresh a while later, see what still climbs.
constexpr const char* PORT_CLIMB_TEST =
    "Port counters add up since the device started (or was last reset), so a big number can be "
    "old. Right-click the row, Reset Port Counters, then Refresh after 10 to 30 minutes: still "
    "climbing means it is happening now; staying at 0 means the old count was a one-off.";
constexpr const char* CONNECTION_CLIMB_TEST =
    "Connection counters add up since the device started (or was last reset), so a big number "
    "can be old. Refresh, wait a few minutes, Refresh again: if it grew, it is happening now. "
    "On Rockwell devices, right-click the row, Reset Connection Counters starts them at 0.";

constexpr Troubleshooting NO_TROUBLE = {};

// Devices columns before the counters, in DeviceColumn order.
constexpr Troubleshooting DEVICE_TROUBLE[COLUMN_COUNTERS] = {
    NO_TROUBLE, // Name
    NO_TROUBLE, // IP
    { "OK.",
      "No Answer: the device is off, unplugged, at another address, or this PC can't reach its "
      "network (another VLAN or subnet, a firewall). Partial: the device answered but was too "
      "busy for some requests, or refused one it doesn't support.",
      "No Answer: ping the address, open its web page, look at its link lights, and compare the "
      "IP in devices.ini with the I/O tree in Studio 5000. Partial: First Error and "
      "enip-scan.log say which request failed; refresh again to see if it was a one-off." },
    NO_TROUBLE, // Product
    NO_TROUBLE, // Revision
    { "Owned, configured, I/O connection in run. Drives here show not owned, which is normal "
      "for them.",
      "A faulted I/O connection: a connection to this device (for an adapter, usually to one "
      "module in its rack) timed out or is being refused. A minor or major fault: the device "
      "reports a problem of its own.",
      "Look at the Modules tab for a slot that doesn't answer, at Open Other Rejects and "
      "Connection Timeouts for this device, and at the yellow triangle in the Studio 5000 I/O "
      "tree, whose Connection tab gives the fault code." },
    { "Ring for every device that is wired into a ring.",
      "Linear on a device that should be in a ring: only one of its ports is connected or has "
      "link, or the ring has no supervisor running.",
      "Ports tab: a ring device needs link on both ports. If its neighbours say Ring and it "
      "says Linear, check its second port and that cable." },
    { "Normal on every device of every ring.",
      "Ring Fault: the ring is open somewhere: a cable unplugged or broken, a connector loose, "
      "a device in the ring powered off, or a switch ring port down. Traffic still flows the "
      "other way round, but there is no second path left. Partial Network Fault: a cable or "
      "port passing traffic in one direction only. Rapid Fault/Restore: a connector making and "
      "breaking contact. Unexpected Loop: a cable patched into a loop outside the ring.",
      "All devices of one ring show it together. One switch can supervise several rings under "
      "the same MAC, so it can be a group of devices with that supervisor, not all of them. "
      "The break is between the two ports that show link down on the Ports tab (sort the "
      "Link column). If the fault comes "
      "and goes between refreshes, suspect a connector; reset port counters and watch Carrier "
      "Sense and FCS errors on the two neighbours of the break." },
    { "The same supervisor on every device of one ring.",
      "All zeros: the device hears no ring supervisor (linear, or the ring isn't running). "
      "Two different supervisors where you expect one ring: two rings, or two supervisors "
      "configured on one ring.",
      "Sort by this column to see which devices hear which supervisor. On the switch acting as "
      "supervisor, its DLR status page lists the ring, its state and the last nodes on each "
      "side of a fault." },
    { "Some free: open below the limit.",
      "Full (open equals the limit): the next connection asking is refused. Usually many direct "
      "connections to modules, safety modules, or several controllers.",
      "Look at Open Resource Rejects on the same row: if it climbs, connections are being turned "
      "away." },
};

// Connection Manager counters, in probe.hpp's order.
constexpr Troubleshooting CONNECTION_COUNTER_TROUBLE[CONNECTION_COUNTER_COUNT] = {
    { "A small number (tens) that stays the same between refreshes. Each controller download, "
      "power cycle or Program-to-Run change adds some.",
      "Steadily climbing: some connection keeps failing and the controller keeps retrying it. "
      "The reason shows in the reject and timeout counters next to it.",
      "Refresh twice a few minutes apart. If it climbs, look at which of Open Other Rejects, "
      "Open Resource Rejects or Connection Timeouts climbs with it." },
    { "0.",
      "The controller asks for a connection the device can't accept as asked: wrong module "
      "definition, connection size or format in Studio 5000, often after a firmware change.",
      "Compare the module's definition (catalog, revision, connection type) in Studio 5000 "
      "with the Product and Revision columns. Not a network problem." },
    { "0.",
      "The device is out of room: more connections configured than it holds (a 1734-AENTR "
      "takes 20 I/O connections; safety and direct-connected modules use more of them), or "
      "too many HMIs and MSG instructions talking to it.",
      "The adapter's web page, I/O Connections page, shows how many are in use. Rack-optimized "
      "connections for standard digital modules, or a second adapter, frees room." },
    { "0, or a few after power cycles and downloads.",
      "Climbing: one connection is refused over and over, about every 2 seconds. Usually a "
      "module in the rack that is missing, failed, unpowered, in the wrong slot, or a "
      "different catalog or firmware from what Studio 5000 expects; or the adapter's chassis "
      "size is wrong.",
      "Modules tab: look for no answer or faulted in this rack. In Studio 5000 the faulted "
      "module shows a yellow triangle and a fault code. Fix it and this counter stops "
      "climbing (it clears on a restart or a connection counter reset)." },
    { "A small number, growing only with downloads, Program mode or inhibiting modules.",
      "Climbing on its own: connections are being closed and reopened, often together with "
      "timeouts.",
      "Look at Connection Timeouts and Open Requests on the same device." },
    { "0.",
      "Malformed close requests. Very unusual.",
      "Only worth a look if it climbs; it points at the controller, not the network." },
    { "0, or small.",
      "The controller closing a connection the device had already dropped: follows timeouts.",
      "Look at Connection Timeouts on the same device; fix those and this stops." },
    { "0. A few after a power outage, an unplugged cable or a ring break are expected.",
      "Climbing: packets stop arriving in time, now and then. A cable, connector or noise "
      "problem (port errors climb too); a ring that breaks and heals; a network or device too "
      "busy for the RPI (flooding multicast, too-fast RPIs); or a switch problem upstream.",
      "Reset port counters and refresh later. Timeouts with FCS or alignment errors: cabling "
      "or noise on that link. Timeouts with Ring Fault coming and going: the ring. Timeouts "
      "with clean ports everywhere: load (In Non-Unicast, In Discards) or the switch. In "
      "Studio 5000 these show as connection faults 16#0203." },
};

// Devices columns after the counters, in DeviceColumn order.
constexpr Troubleshooting DEVICE_TAIL_TROUBLE[] = {
    { "0. A few after cables were plugged or unplugged are nothing to worry about.",
      "Any of the port errors: see the Ports tab for which port and which kind.",
      "Ports tab, filter by this device, sort by Error Total." },
    NO_TROUBLE, // Standard Modules
    NO_TROUBLE, // Safety Modules
    { "0.",
      "A configured slot that is empty, a failed module, no backplane or field power for that "
      "section (check the 1734-EP24DC or FPD), a bad terminal base, or a chassis size on the "
      "adapter that doesn't match the modules fitted.",
      "Modules tab for the slot and its error, then the module's own lights. Reseat or swap "
      "it with a known good one: if the fault moves with the module, it's the module." },
    NO_TROUBLE, // Serial
    { "Blank.",
      "No reply in time: the device is busy or the link is dropping packets. Refused: the "
      "device doesn't have that object, which is harmless.",
      "enip-scan.log has every request and reply. Refresh again: a one-off timeout clears, a "
      "repeated one doesn't." },
};

// Ports columns before the counters, in PortColumn order.
constexpr Troubleshooting PORT_TROUBLE[PORT_COLUMN_COUNTERS] = {
    NO_TROUBLE, // Name
    NO_TROUBLE, // IP
    NO_TROUBLE, // Port
    { "100M full on every port in use; link down only on a port with nothing plugged in.",
      "Link down on a port that should be connected: cable unplugged or broken, the device at "
      "the other end off, or a bad port. HALF: the other end has its speed or duplex set by "
      "hand (forced) while this side auto-negotiates, or the reverse.",
      "Look at the port's link light and the device at the other end of the cable. In a ring, "
      "the two link-down ports either side of a break tell you which cable. For HALF, check "
      "the switch port's speed and duplex settings: both ends should be on auto." },
    { "0. A few after cables were plugged or unplugged are normal.",
      "Every error counter of the port added up; the columns to the right show which kind.",
      "Sort by this column to find the worst ports, then read across to see which counter it "
      "is." },
};

// Interface counters, in probe.hpp's order.
constexpr Troubleshooting INTERFACE_COUNTER_TROUBLE[INTERFACE_COUNTER_COUNT] = {
    NO_TROUBLE,
    NO_TROUBLE,
    { "Much lower than unicast, growing at a steady rate.",
      "Very high and growing fast compared with unicast, on many devices at once: multicast "
      "flooding (IGMP snooping off or no querier on the switches, so every device gets every "
      "multicast I/O packet) or a broadcast storm from a loop.",
      "Compare this column across devices: flooding raises it everywhere on the same network. "
      "Check IGMP snooping and the querier on the switches, and look for a loop (Ring Status "
      "Unexpected Loop)." },
    { "0.",
      "The device was handed more traffic than it could take in: multicast flooding, a "
      "broadcast storm, or a burst of messaging.",
      "If In Non-Unicast is high too, it is flooding (see that column). If only one device "
      "discards, look at what talks to it (HMIs, MSG instructions, too-fast RPIs)." },
    { "0.",
      "Damaged frames: the media counters (FCS, alignment, frame too long, MAC receive) say "
      "which kind and so what to fix.",
      "Read across to the media counters on the same port." },
    NO_TROUBLE,
    NO_TROUBLE,
    NO_TROUBLE,
    NO_TROUBLE,
    { "0.",
      "The port couldn't send everything the device wanted to: a link congested by too much "
      "traffic, or a half-duplex link losing time to collisions.",
      "Check the Link column for HALF and the collision counters. Otherwise look at load: "
      "too-fast RPIs, flooding." },
    { "0.",
      "Frames the device failed to send: collisions, MAC transmit errors or carrier loss.",
      "Read across to Late and Excessive Collisions, MAC Transmit Errors and Carrier Sense "
      "Errors on the same port." },
};

// Media counters, in probe.hpp's order.
constexpr Troubleshooting MEDIA_COUNTER_TROUBLE[MEDIA_COUNTER_COUNT] = {
    { "0. A few from plugging a cable in are normal.",
      "The same as FCS errors (cable, connector, noise), or a duplex mismatch.",
      "If collisions or HALF show on this port, it's duplex: set both ends to auto. "
      "Otherwise treat it like FCS errors." },
    { "0. A handful from plugging or unplugging a cable is normal and stays put.",
      "Climbing: a damaged cable, a badly made or loose connector, a cable run next to motor "
      "or drive output wiring (noise), a shield not grounded right, or a failing port at the "
      "other end of the cable.",
      "Errors on one port point at that one cable: check the neighbour at the other end too, "
      "its port on that cable usually counts as well. Errors on several devices near the same "
      "drives point at noise and routing. Swap the cable and see if the count stops." },
    { "0 on a full-duplex link (100M full).",
      "Any count on a full-duplex link means the two ends disagree on duplex.",
      "Look at Link (HALF) on this port and the device at the other end; set both to auto." },
    { "0 on a full-duplex link.",
      "A duplex mismatch, or a busy half-duplex link.",
      "Same as Single Collisions: check Link for HALF on both ends." },
    { "0. Ignore it on 100 Mbit/s links.",
      "An old 10 Mbit/s transceiver test; it means nothing on modern links.",
      "Nothing to check." },
    { "0 on a full-duplex link.",
      "The port is running half duplex, waiting for a quiet line before sending.",
      "Check Link for HALF; set both ends to auto." },
    { "0. Never normal.",
      "Almost always a duplex mismatch (one end full, the other half). Rarely a cable longer "
      "than 100 m or a faulty port.",
      "Check Link for HALF here and on the device at the other end. Fix the duplex and they "
      "stop." },
    { "0. Never normal.",
      "A bad duplex mismatch or a hopelessly overloaded half-duplex link: frames are lost.",
      "Check Link for HALF on both ends first." },
    { "0.",
      "The device's own Ethernet hardware struggling: overloaded, or failing.",
      "If it climbs while traffic is normal, suspect the device: power-cycle it, check its "
      "firmware, replace it if it keeps on." },
    { "0. A few from plugging or unplugging are normal.",
      "The link dropping out while sending: a loose or damaged connector, a cable flexing "
      "(moving machinery), or the device at the other end resetting.",
      "Often goes with Ring Fault coming and going. Check and reseat the connectors at both "
      "ends of that cable; look for cables that move with the machine." },
    { "0.",
      "A switch port sending VLAN-tagged or jumbo frames the device doesn't expect, or frames "
      "damaged on the way.",
      "Check the switch port's VLAN setting (the device's VLAN should be untagged on that "
      "port). If FCS errors climb as well, it's damage, not tagging." },
    { "0.",
      "The device couldn't take in what arrived: overloaded by traffic (flooding), or its "
      "hardware failing.",
      "Compare In Non-Unicast with other devices: if it's high everywhere, fix the flooding. "
      "If only this device counts, suspect the device." },
};

// Modules columns, in ModuleColumn order.
constexpr Troubleshooting MODULE_TROUBLE[MODULE_COLUMN_COUNT] = {
    NO_TROUBLE, // Name
    NO_TROUBLE, // IP
    NO_TROUBLE, // Slot
    { "The catalog number configured for that slot in Studio 5000.",
      "No answer: the slot is empty, the module failed, its section has no backplane power "
      "(1734-EP24DC or FPD), the terminal base is bad, or the adapter's chassis size stops "
      "before this slot.",
      "Look at the module's lights and that the module is seated. Swap it with a known good "
      "one: if the fault moves with it, it's the module; if it stays, it's the base or power. "
      "Compare the catalog with the I/O tree." },
    NO_TROUBLE, // Revision
    { "Owned, configured, I/O connection in run.",
      "A faulted connection or a fault the module reports itself (for safety modules, often "
      "a wiring or test-pulse fault on a channel).",
      "Studio 5000: the module's Connection tab shows the fault code; safety modules also "
      "report the faulted channel. Check the module's own status lights." },
    NO_TROUBLE, // Serial
    { "Blank.",
      "0x0204 Unconnected request timed out: the adapter got no reply from the slot (see "
      "Product). 0x0311 or 0x0312: the slot is past the end of the rack.",
      "Same checks as a Product of no answer." },
};

static const Troubleshooting* trouble_or_null(const Troubleshooting& trouble)
{
    return trouble.normal == nullptr ? nullptr : &trouble;
}

const Troubleshooting* table_device_column_troubleshooting(int column)
{
    if (column >= 0 && column < COLUMN_COUNTERS)
    {
        return trouble_or_null(DEVICE_TROUBLE[column]);
    }
    if (column >= COLUMN_COUNTERS && column < COLUMN_PORT_ERRORS)
    {
        return trouble_or_null(CONNECTION_COUNTER_TROUBLE[column - COLUMN_COUNTERS]);
    }
    if (column >= COLUMN_PORT_ERRORS && column < DEVICE_COLUMN_COUNT)
    {
        return trouble_or_null(DEVICE_TAIL_TROUBLE[column - COLUMN_PORT_ERRORS]);
    }
    return nullptr;
}

const Troubleshooting* table_port_column_troubleshooting(int column)
{
    if (column >= 0 && column < PORT_COLUMN_COUNTERS)
    {
        return trouble_or_null(PORT_TROUBLE[column]);
    }
    if (column >= PORT_COLUMN_COUNTERS && column < PORT_COLUMN_MAC)
    {
        const CounterColumn& counter = PORT_COUNTER_COLUMNS[column - PORT_COLUMN_COUNTERS];
        return trouble_or_null(counter.source == CounterSource::MEDIA
                                   ? MEDIA_COUNTER_TROUBLE[counter.index]
                                   : INTERFACE_COUNTER_TROUBLE[counter.index]);
    }
    return nullptr;
}

const Troubleshooting* table_module_column_troubleshooting(int column)
{
    if (column >= 0 && column < MODULE_COLUMN_COUNT)
    {
        return trouble_or_null(MODULE_TROUBLE[column]);
    }
    return nullptr;
}

const char* table_climb_test(bool port_counter)
{
    return port_counter ? PORT_CLIMB_TEST : CONNECTION_CLIMB_TEST;
}

// One column's value for sorting: a number or text.
struct SortKey
{
    bool valid = false;
    bool is_text = false;
    double number = 0.0;
    std::string text;
};

struct KeyedIndex
{
    SortKey key;
    size_t index = 0;
};

static SortKey device_key(const DeviceReport& report, int column);
static SortKey port_key(const PortRow& row, int column);
static SortKey module_key(const ModuleRow& row, int column);
static SortKey status_key(const Identity& identity);
static SortKey number_key(bool valid, double number);
static SortKey text_key(const std::string& text);
static void sort_keyed(std::vector<KeyedIndex>& keyed, bool descending);
static int compare_keys(const SortKey& a, const SortKey& b);
static bool keyed_ascending(const KeyedIndex& a, const KeyedIndex& b);
static bool keyed_descending(const KeyedIndex& a, const KeyedIndex& b);

const char* table_device_column_name(int column)
{
    if (column >= COLUMN_COUNTERS && column < COLUMN_PORT_ERRORS)
    {
        return probe_connection_counter_name(column - COLUMN_COUNTERS);
    }
    if (column >= 0 && column < COLUMN_COUNTERS)
    {
        return DEVICE_TEXT[column].name;
    }
    if (column >= COLUMN_PORT_ERRORS && column < DEVICE_COLUMN_COUNT)
    {
        return DEVICE_TAIL_TEXT[column - COLUMN_PORT_ERRORS].name;
    }
    return "";
}

// Short header labels (the full name shows on hover). Indexed by column.
constexpr const char* DEVICE_SHORT_NAMES[DEVICE_COLUMN_COUNT] = {
    "Name",          "IP",           "Result",       "Product",     "Rev",
    "Status",        "Ring",         "Ring Status",  "Supervisor",  "I/O Conns",
    "Opens",
    "Open Fmt Rej",  "Open Res Rej", "Open Oth Rej", "Closes",      "Close Fmt Rej",
    "Close Oth Rej", "Timeouts",     "Port Err",     "Std Mod",     "Safety Mod",
    "Bad Mod",       "Serial",
    "First Error",
};
constexpr const char* PORT_SHORT_NAMES[PORT_COLUMN_COUNT] = {
    "Name",        "IP",         "Port",      "Link",       "Err Total", "FCS",
    "Align",       "In Err",     "In Disc",   "Out Err",    "Out Disc",  "Late Coll",
    "Exc Coll",    "Single Coll", "Multi Coll", "MAC Tx Err", "MAC Rx Err", "Carrier",
    "Too Long",    "SQE",        "Deferred",  "In Ucast",   "In Non-Ucast", "In Unk Proto",
    "In Octets",   "Out Ucast",  "Out Non-Ucast", "Out Octets", "MAC",
};
constexpr const char* MODULE_SHORT_NAMES[MODULE_COLUMN_COUNT] = {
    "Name", "IP", "Slot", "Product", "Rev", "Status", "Serial", "Error",
};

const char* table_device_column_short_name(int column)
{
    return column >= 0 && column < DEVICE_COLUMN_COUNT ? DEVICE_SHORT_NAMES[column] : "";
}

const char* table_port_column_short_name(int column)
{
    return column >= 0 && column < PORT_COLUMN_COUNT ? PORT_SHORT_NAMES[column] : "";
}

const char* table_module_column_short_name(int column)
{
    return column >= 0 && column < MODULE_COLUMN_COUNT ? MODULE_SHORT_NAMES[column] : "";
}

const char* table_device_column_help(int column)
{
    if (column >= COLUMN_COUNTERS && column < COLUMN_PORT_ERRORS)
    {
        return CONNECTION_COUNTER_HELP[column - COLUMN_COUNTERS];
    }
    if (column >= 0 && column < COLUMN_COUNTERS)
    {
        return DEVICE_TEXT[column].help;
    }
    if (column >= COLUMN_PORT_ERRORS && column < DEVICE_COLUMN_COUNT)
    {
        return DEVICE_TAIL_TEXT[column - COLUMN_PORT_ERRORS].help;
    }
    return "";
}

const char* table_port_column_name(int column)
{
    if (column >= PORT_COLUMN_COUNTERS && column < PORT_COLUMN_MAC)
    {
        const CounterColumn& counter = PORT_COUNTER_COLUMNS[column - PORT_COLUMN_COUNTERS];
        return counter.source == CounterSource::MEDIA
                   ? probe_media_counter_name((MediaCounter)counter.index)
                   : probe_interface_counter_name((InterfaceCounter)counter.index);
    }
    if (column >= 0 && column < PORT_COLUMN_COUNTERS)
    {
        return PORT_TEXT[column].name;
    }
    return column == PORT_COLUMN_MAC ? PORT_MAC_TEXT.name : "";
}

const char* table_port_column_help(int column)
{
    if (column >= PORT_COLUMN_COUNTERS && column < PORT_COLUMN_MAC)
    {
        const CounterColumn& counter = PORT_COUNTER_COLUMNS[column - PORT_COLUMN_COUNTERS];
        return counter.source == CounterSource::MEDIA ? MEDIA_COUNTER_HELP[counter.index]
                                                      : INTERFACE_COUNTER_HELP[counter.index];
    }
    if (column >= 0 && column < PORT_COLUMN_COUNTERS)
    {
        return PORT_TEXT[column].help;
    }
    return column == PORT_COLUMN_MAC ? PORT_MAC_TEXT.help : "";
}

const char* table_module_column_name(int column)
{
    return column >= 0 && column < MODULE_COLUMN_COUNT ? MODULE_TEXT[column].name : "";
}

const char* table_module_column_help(int column)
{
    return column >= 0 && column < MODULE_COLUMN_COUNT ? MODULE_TEXT[column].help : "";
}

void table_sort_devices(std::vector<const DeviceReport*>& rows, int column, bool descending)
{
    if (column < 0 || column >= DEVICE_COLUMN_COUNT)
    {
        return;
    }
    std::vector<KeyedIndex> keyed(rows.size());
    for (size_t i = 0; i < rows.size(); i++)
    {
        keyed[i].key = device_key(*rows[i], column);
        keyed[i].index = i;
    }
    sort_keyed(keyed, descending);
    std::vector<const DeviceReport*> sorted(rows.size());
    for (size_t i = 0; i < keyed.size(); i++)
    {
        sorted[i] = rows[keyed[i].index];
    }
    rows = sorted;
}

void table_sort_ports(std::vector<PortRow>& rows, int column, bool descending)
{
    if (column < 0 || column >= PORT_COLUMN_COUNT)
    {
        return;
    }
    std::vector<KeyedIndex> keyed(rows.size());
    for (size_t i = 0; i < rows.size(); i++)
    {
        keyed[i].key = port_key(rows[i], column);
        keyed[i].index = i;
    }
    sort_keyed(keyed, descending);
    std::vector<PortRow> sorted(rows.size());
    for (size_t i = 0; i < keyed.size(); i++)
    {
        sorted[i] = rows[keyed[i].index];
    }
    rows = sorted;
}

void table_sort_modules(std::vector<ModuleRow>& rows, int column, bool descending)
{
    if (column < 0 || column >= MODULE_COLUMN_COUNT)
    {
        return;
    }
    std::vector<KeyedIndex> keyed(rows.size());
    for (size_t i = 0; i < rows.size(); i++)
    {
        keyed[i].key = module_key(rows[i], column);
        keyed[i].index = i;
    }
    sort_keyed(keyed, descending);
    std::vector<ModuleRow> sorted(rows.size());
    for (size_t i = 0; i < keyed.size(); i++)
    {
        sorted[i] = rows[keyed[i].index];
    }
    rows = sorted;
}

uint64_t table_device_port_errors(const DeviceReport& report)
{
    uint64_t total = 0;
    for (const EthernetPort& port : report.ports)
    {
        total += probe_port_error_total(port);
    }
    return total;
}

int table_device_modules(const DeviceReport& report, bool safety)
{
    int count = 0;
    for (const ModuleSlot& module : report.modules)
    {
        if (module.identity.valid && probe_is_safety_module(module.identity) == safety)
        {
            count++;
        }
    }
    return count;
}

int table_device_bad_modules(const DeviceReport& report)
{
    int count = 0;
    for (const ModuleSlot& module : report.modules)
    {
        if (!module.identity.valid || probe_identity_faulted(module.identity.status))
        {
            count++;
        }
    }
    return count;
}

ReadValue table_port_counter(const EthernetPort& port, int counter_column)
{
    ReadValue value;
    if (counter_column < 0 || counter_column >= PORT_COUNTER_COLUMN_COUNT)
    {
        return value;
    }
    const CounterColumn& counter = PORT_COUNTER_COLUMNS[counter_column];
    if (counter.source == CounterSource::MEDIA)
    {
        value.valid = port.has_media_counters;
        value.value = port.media_counters[counter.index];
    }
    else
    {
        value.valid = port.has_interface_counters;
        value.value = port.interface_counters[counter.index];
    }
    return value;
}

static SortKey device_key(const DeviceReport& report, int column)
{
    const Identity& identity = report.identity;
    const DlrState& dlr = report.dlr;
    if (column >= COLUMN_COUNTERS && column < COLUMN_PORT_ERRORS)
    {
        const ReadValue& counter = report.connections[column - COLUMN_COUNTERS];
        return number_key(counter.valid, (double)counter.value);
    }

    switch ((DeviceColumn)column)
    {
        case COLUMN_NAME:
            return text_key(report.name);
        case COLUMN_IP:
        {
            // Parsed before the key is built: as two arguments of one call, the order the
            // parse and the read of address happen in is up to the compiler.
            uint32_t address = 0;
            bool valid = enip_parse_ip(report.ip, address);
            return number_key(valid, (double)address);
        }
        case COLUMN_RESULT:
            return number_key(true, (double)report.result);
        case COLUMN_PRODUCT:
            return identity.valid ? text_key(identity.product_name) : SortKey();
        case COLUMN_REVISION:
            return number_key(identity.valid, identity.revision_major * REVISION_MINOR_SCALE +
                                                  identity.revision_minor);
        case COLUMN_STATUS:
            return status_key(identity);
        case COLUMN_RING:
            return number_key(dlr.topology.valid, (double)dlr.topology.value);
        case COLUMN_RING_STATUS:
            return number_key(dlr.network_status.valid, (double)dlr.network_status.value);
        case COLUMN_SUPERVISOR:
            return number_key(dlr.has_supervisor, (double)dlr.supervisor_ip);
        case COLUMN_WEB_CONNECTIONS:
            return number_key(report.web_io_connections.valid,
                              (double)report.web_io_connections.value);
        case COLUMN_PORT_ERRORS:
            return number_key(!report.ports.empty(), (double)table_device_port_errors(report));
        case COLUMN_STANDARD_MODULES:
        case COLUMN_SAFETY_MODULES:
            return number_key(!report.modules.empty(),
                              (double)table_device_modules(report,
                                                           column == COLUMN_SAFETY_MODULES));
        case COLUMN_BAD_MODULES:
            return number_key(!report.modules.empty(),
                              (double)table_device_bad_modules(report));
        case COLUMN_SERIAL:
            return number_key(identity.valid, (double)identity.serial);
        case COLUMN_FIRST_ERROR:
            return text_key(report.error);
        case COLUMN_COUNTERS:
        case DEVICE_COLUMN_COUNT:
            break;
    }
    return SortKey();
}

static SortKey port_key(const PortRow& row, int column)
{
    const EthernetPort& port = *row.port;
    if (column >= PORT_COLUMN_COUNTERS && column < PORT_COLUMN_MAC)
    {
        ReadValue counter = table_port_counter(port, column - PORT_COLUMN_COUNTERS);
        return number_key(counter.valid, (double)counter.value);
    }

    switch ((PortColumn)column)
    {
        case PORT_COLUMN_NAME:
            return device_key(*row.report, COLUMN_NAME);
        case PORT_COLUMN_IP:
            return device_key(*row.report, COLUMN_IP);
        case PORT_COLUMN_PORT:
            return number_key(true, (double)port.instance);
        case PORT_COLUMN_LINK:
        {
            // Link down first, then slowest to fastest, half duplex before full.
            if (!port.flags.valid)
            {
                return SortKey();
            }
            bool up = (port.flags.value & 0x01) != 0;
            bool full = (port.flags.value & 0x02) != 0;
            double speed = port.speed.valid ? (double)port.speed.value : 0.0;
            return number_key(true, up ? speed * LINK_SPEED_SCALE + (full ? 1.0 : 0.0) + 1.0
                                       : 0.0);
        }
        case PORT_COLUMN_ERROR_TOTAL:
            return number_key(port.has_interface_counters || port.has_media_counters,
                              (double)probe_port_error_total(port));
        case PORT_COLUMN_MAC:
        {
            double mac = 0.0;
            for (uint8_t byte : port.mac)
            {
                mac = mac * 256.0 + byte; // 48 bits: exact in a double
            }
            return number_key(port.has_mac, mac);
        }
        case PORT_COLUMN_COUNTERS:
        case PORT_COLUMN_COUNT:
            break;
    }
    return SortKey();
}

static SortKey module_key(const ModuleRow& row, int column)
{
    const Identity& identity = row.module->identity;
    switch ((ModuleColumn)column)
    {
        case MODULE_COLUMN_NAME:
            return device_key(*row.report, COLUMN_NAME);
        case MODULE_COLUMN_IP:
            return device_key(*row.report, COLUMN_IP);
        case MODULE_COLUMN_SLOT:
            return number_key(true, (double)row.module->slot);
        case MODULE_COLUMN_PRODUCT:
            return identity.valid ? text_key(identity.product_name) : SortKey();
        case MODULE_COLUMN_REVISION:
            return number_key(identity.valid, identity.revision_major * REVISION_MINOR_SCALE +
                                                  identity.revision_minor);
        case MODULE_COLUMN_STATUS:
            return status_key(identity);
        case MODULE_COLUMN_SERIAL:
            return number_key(identity.valid, (double)identity.serial);
        case MODULE_COLUMN_ERROR:
            return text_key(row.module->error);
        case MODULE_COLUMN_COUNT:
            break;
    }
    return SortKey();
}

// Faulted devices group together at the top when sorting descending.
static SortKey status_key(const Identity& identity)
{
    return number_key(identity.valid,
                      (probe_identity_faulted(identity.status) ? FAULTED_FIRST : 0.0) +
                          identity.status);
}

static SortKey number_key(bool valid, double number)
{
    SortKey key;
    key.valid = valid;
    key.number = number;
    return key;
}

// Empty text counts as no value.
static SortKey text_key(const std::string& text)
{
    SortKey key;
    key.valid = !text.empty();
    key.is_text = true;
    key.text = text;
    return key;
}

static void sort_keyed(std::vector<KeyedIndex>& keyed, bool descending)
{
    std::stable_sort(keyed.begin(), keyed.end(), descending ? keyed_descending : keyed_ascending);
}

static int compare_keys(const SortKey& a, const SortKey& b)
{
    if (a.is_text)
    {
        return _stricmp(a.text.c_str(), b.text.c_str());
    }
    return a.number < b.number ? -1 : (a.number > b.number ? 1 : 0);
}

static bool keyed_ascending(const KeyedIndex& a, const KeyedIndex& b)
{
    if (a.key.valid != b.key.valid)
    {
        return a.key.valid;
    }
    return a.key.valid && compare_keys(a.key, b.key) < 0;
}

static bool keyed_descending(const KeyedIndex& a, const KeyedIndex& b)
{
    if (a.key.valid != b.key.valid)
    {
        return a.key.valid;
    }
    return a.key.valid && compare_keys(a.key, b.key) > 0;
}
