# PROFINET — what the library uses

Finding devices, giving one a name or an address, blinking its light, and reading its ports. Not being a
controller or a device. Code: `library/src/profinet*.cpp`, `raw_ethernet.cpp`. Tool: `tools/profinet-tool`.

The standard (IEC 61158-5-10, -6-10) is sold and was not read. Each fact says where it is from:

- **[W]** Wireshark's dissectors, `docs/downloaded/wireshark/packet-pn-dcp.c` and `packet-dcerpc-pn-io.c`. They are
  GPL: read for facts, nothing copied.
- **[S]** Siemens' manuals, `docs/downloaded/siemens/`. **[C706]** The Open Group's DCE RPC.
- **[?]** Our understanding, not found in a source we could read. Look at these first when a device is odd.

**Nothing here has been tried on a real device yet.** The tests and the simulator were written from this page, so they
can't show a mistake in it.

## 1. Frames

PROFINET's discovery is straight on Ethernet, type `0x8892`, without IP: it reaches every device on the same
network whatever address it has, and never passes a router. Windows can't send such frames, so Npcap does. All
numbers are big-endian. A frame may have a VLAN tag in front of its type [W].

## 2. DCP

| Bytes | What |
| --- | --- |
| 2 | Frame id: `FEFE` identify, `FEFF` the answer to it, `FEFD` get and set, `FEFC` hello [W] |
| 1 | Service: 3 get, 4 set, 5 identify, 6 hello [W] |
| 1 | 0 question, 1 answer, 5 the service is not supported [W] |
| 4 | A number of ours; the answer has the same |
| 2 | In an identify: how far the answers may be spread, in 10 ms [?]. Otherwise 0 |
| 2 | Length of the blocks |

A block: option, suboption, length (2), then the value; a byte of 0 after it when the length is odd, which the
block's length doesn't count but the frame's does. In an answer the value begins with 2 bytes of **block info**, in a
Set with 2 bytes of **qualifier**: 0 until the power goes off, 1 for good [W].

| Option | | Value |
| --- | --- | --- |
| 1/2 | IP | address, mask, gateway. Block info: 0 not set, 1 set, 2 by DHCP; bit 7, somebody else has it [W] |
| 2/1 | Type | text of the maker |
| 2/2 | Name | 1 to 240 characters |
| 2/3 | IDs | vendor (2), device (2) |
| 2/4 | Role | bit 0 IO device, 1 controller, 2 multidevice, 3 supervisor |
| 2/7 | Instance | which one, in a box that is several |
| 5/3 | Signal | `0100`: blink once, about three seconds [W; how long: ?] |
| 5/4 | Answer to a Set | option and suboption that were set, and an error number |
| FF/FF | Everything | only in an identify |

- **Identify** goes to `01-0E-CF-00-00-00`, get and set to the device's own MAC.
- We ask three times, a second apart, as frames get lost, and wait 1.6 s after the last one.
- Errors: 1 option unknown, 2 suboption unknown or nothing to set, 3 not set, 4 no resources, 5 not possible for a
  reason in the device, 6 in operation, 7 security [W].

**Setting a name or an address**, as the library does it:

1. Everybody is asked once more. Somebody else with that name or address: stop, nothing was sent. For an address
   ARP asks too, as it may belong to something without PROFINET.
2. Set, permanent, to the one device. Up to 5 s for its answer [?].
3. Get, until it says what it was told, up to 8 times in 8 s. Only then it is done. Also after a Set that wasn't
   answered: it may have been obeyed.

Never sent: reset to factory (5/5, 5/6), and DHCP settings.

## 3. Names

Small letters a to z, digits, hyphens; parts with dots between them, up to 63 characters each, 240 in all. A part
doesn't begin with a hyphen [S, *Communication* 109767623 p. 155], nor end with one [?]. Not like an IP address [?].
Not `port-` and three digits at the beginning [S]: those are names of ports.

Capitals: a device keeps small letters [S]. We refuse them rather than change what somebody typed.

Siemens also wants a letter first [S]; others don't, so that is only said.

## 4. Records

What a device knows about its ports is read over UDP, port 34964 [S], with DCE RPC [C706] operation 5, *read
implicit* [W]: no connection, one packet each way. The PC must be in the device's subnet.

- 80 bytes of RPC header. Interface `DEA00001-6C97-11D1-8271-00A02442DF7D` [W]; object
  `DEA00000-6C97-11D1-8271-` and then instance, device id and vendor id, which DCP told [?].
- We send numbers big-endian, and read either, as the header says.
- 20 bytes of lengths, then a block of 64 (`0009`): slot, subslot, index, and how much we take. We ask for no more
  than fits one packet, since we don't put fragments together.
- Only devices in this PC's subnet are asked, so that nothing leaves through another network. Three tries, a second
  apart; then the device is left alone.
- The device's own MAC (`8080`) is compared with the one DCP told: with an address used twice, another device answers.
- The answer has a status first: 0, or `DE 80 B0 00` for "no such record". The answer may come from another port [?]; the
  number in the header says what it belongs to.

| Index | Of | What |
| --- | --- | --- |
| `AFF0`, `AFF1`, `AFF3` | slot 0, subslot 1 [?] | order and serial number, versions; function and location; description |
| `8080` | slot 0, subslot `8000` | its own MAC and address |
| `802A` | subslot `8001` and on, a port each | link, and who is at the other end: port, device name, MAC |
| `8072` | the same | octets, discards and errors since it started |

Blocks inside have padding to 4 bytes, counted from the block's beginning [W].
