# EtherNet/IP and CIP — Protocol Reference

A standalone description of how EtherNet/IP and the Common Industrial Protocol work on
the wire, with the detail needed to write an implementation from scratch. Scope is
explicit messaging against Rockwell Logix-family processors — CompactLogix and
ControlLogix — because that is the target, but the encapsulation and CIP layers below the
Logix-specific services are generic to every EtherNet/IP device.

This document describes the protocol only. It says nothing about this repository, its
types, or how any of this would be integrated.

Reference material and links are at the end (§17). §1.1 is a quick-answer index to what
the protocol makes possible; §16 collects the polling strategies it allows.

---

## 1. Layering and terminology

EtherNet/IP is not a protocol in its own right. It is CIP — the Common Industrial
Protocol — carried over TCP/IP and UDP/IP. The "IP" in the name is *Industrial Protocol*,
not Internet Protocol. The same CIP application layer rides on CAN as DeviceNet and on a
token-passing bus as ControlNet; EtherNet/IP is the Ethernet adaptation of it.

Four layers stack up, and it pays to keep them separate:

```
  +---------------------------------------------------+
  |  Logix object services                            |  Read Tag, Write Tag,
  |  (vendor services on vendor classes)              |  Symbol/Template browse
  +---------------------------------------------------+
  |  CIP                                              |  objects, services, EPATH,
  |  (CIP Volume 1)                                   |  connections, status codes
  +---------------------------------------------------+
  |  Encapsulation                                    |  24-byte header, sessions,
  |  (CIP Volume 2)                                   |  SendRRData / SendUnitData, CPF
  +---------------------------------------------------+
  |  TCP 44818  /  UDP 2222  /  UDP 44818             |
  +---------------------------------------------------+
```

Terms used throughout:

| Term | Meaning |
| ---- | ------- |
| Originator | The device that opens a connection or sends a request. The client. |
| Target | The device that answers. The PLC. |
| O to T | Originator to target direction. |
| T to O | Target to originator direction. |
| Explicit messaging | Request/response. A service is named in every message. Tag reads live here. |
| Implicit messaging | Cyclic I/O data with no service code, over UDP. Not used for tag access. |
| Session | An encapsulation-layer TCP association, identified by a session handle. |
| Connection | A CIP-layer association, identified by connection IDs, opened with Forward Open. |
| EPATH | A byte-encoded path naming an object, an attribute, a route, or a tag. |
| CPF | Common Packet Format — the item list every encapsulated CIP message sits inside. |

**Byte order is little-endian everywhere**, with exactly one exception: the socket address
structures inside `ListIdentity` and Sockaddr Info items are big-endian, because they are
literal BSD `sockaddr_in` structures. That exception catches everyone once.

Ports:

| Port | Transport | Use |
| ---- | --------- | --- |
| 44818 | TCP | Explicit messaging. Every session, every tag read and write. |
| 44818 | UDP | `ListIdentity` broadcast discovery only. |
| 2222 | UDP | Implicit (class 0/1) I/O connections. Not used for tag messaging. |

### 1.1 What the protocol makes possible — quick answers

The rest of this document is byte layouts. These are the capability questions a client
author actually needs answered, with pointers to where each one is worked out.

| Question | Answer |
| -------- | ------ |
| **Can a client retrieve every tag name in the controller, at runtime, over the wire?** | **Yes.** The Symbol Object enumerates every controller-scope tag; a program-prefixed enumeration reaches program-scope tags. Names, types, array dimensions, and element sizes all come back. Structure layouts come from the Template Object. No project file, no offline export, no vendor tooling. §10. |
| **Is there a way to poll a tag without sending its name in every packet?** | **Yes.** Symbol Instance Addressing replaces the name with a 6-byte numeric instance ID, from Logix firmware v21 onward. A 28-character tag name costs 30 bytes of path; the instance form costs 6, whatever the name. §5.6. |
| Can several tags be read in one request? | Yes. Multiple Service Packet carries many independent reads and returns many independent replies, each with its own status, in one round trip. §9. |
| Can a whole structure or array be read in one request? | Yes. A structure read returns its entire memory image; an array read takes an element count. §7.1, §8. |
| Can a tag be read without knowing its type beforehand? | Yes. The Read Tag reply carries the type code. §7.1. |
| Is there a subscription, or a change-of-state push, for named tags? | **No.** Explicit tag access is strictly request/response. Change-of-state and cyclic production exist only for implicit I/O connections, which carry fixed assembly buffers, not named tags. A tag client polls. §4. |
| Are tag descriptions and comments available? | Not through the Symbol Object. They live in the offline project file. There is no documented CIP service for them. §10.5. |
| Is CIP avoidable? | **No.** EtherNet/IP *is* CIP over TCP; every tag read and write is a CIP service on a CIP object. What a tag client skips is *implicit* messaging, which is a different thing. §4. |

---

## 2. The encapsulation layer

### 2.1 The header

Every message on TCP 44818 begins with the same 24-byte header, in both directions.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Command |
| 2 | 2 | UINT | Length — count of bytes following the header, header not included |
| 4 | 4 | UDINT | Session Handle |
| 8 | 4 | UDINT | Status |
| 12 | 8 | bytes | Sender Context |
| 20 | 4 | UDINT | Options |

- **Length** is the payload size only. A reply's total size is always `24 + Length`, which
  makes framing on a stream socket trivial: read 24 bytes, read `Length` more.
- **Session Handle** is zero on `RegisterSession`, and the target fills it in on the reply.
  Every later message on that TCP connection carries it. Sending the wrong one gets
  encapsulation status `0x0064`.
- **Status** is the *encapsulation* status, not the CIP status. It is zero on a request.
  A non-zero value here means the target did not get as far as CIP.
- **Sender Context** is eight bytes the originator chooses and the target echoes verbatim.
  It is the only correlation field in the protocol. On a session where requests are
  strictly serialized it can be zero; if requests are ever in flight concurrently it is
  the sequence number replies are matched against.
- **Options** is zero. It must be zero on requests, and targets are required to reject a
  non-zero value.

### 2.2 Commands

| Command | Value | Direction | Notes |
| ------- | ----- | --------- | ----- |
| NOP | `0x0000` | O to T | No reply. Payload ignored. Usable as a TCP-level keepalive. |
| ListServices | `0x0004` | both | Which encapsulation services the target supports. |
| ListIdentity | `0x0063` | both | Discovery. Works over UDP broadcast and over TCP. |
| ListInterfaces | `0x0064` | both | Non-CIP interfaces. Usually an empty list. |
| RegisterSession | `0x0065` | both | Opens the session. Must be first. |
| UnRegisterSession | `0x0066` | O to T | Closes the session. No reply. |
| SendRRData | `0x006F` | both | Unconnected (request/response) CIP message. |
| SendUnitData | `0x0070` | both | Connected CIP message. |
| IndicateStatus | `0x0072` | — | Obsolete. Do not implement. |
| Cancel | `0x0073` | — | Obsolete. Do not implement. |

Only `RegisterSession`, `UnRegisterSession`, `SendRRData` and `SendUnitData` are needed to
read and write tags. `ListIdentity` is worth having for discovery and as a cheap "is this
thing an EtherNet/IP device" probe.

### 2.3 Encapsulation status codes

| Value | Meaning |
| ----- | ------- |
| `0x0000` | Success |
| `0x0001` | Invalid or unsupported command |
| `0x0002` | Insufficient memory in the target |
| `0x0003` | Malformed or incorrect data in the request |
| `0x0064` | Invalid session handle |
| `0x0065` | Invalid length |
| `0x0069` | Unsupported encapsulation protocol revision |

`0x0064` after a period of quiet is the classic signature of a session the target timed
out and dropped underneath you.

### 2.4 RegisterSession

Request payload is four bytes:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Protocol Version — `0x0001` |
| 2 | 2 | UINT | Options Flags — `0x0000` |

The reply echoes the same four bytes, and the session handle appears in the reply header.
That handle is opaque; do not interpret it. It is valid only on the TCP connection that
produced it, and it dies with that connection.

A complete `RegisterSession` request on the wire is 28 bytes:

```
65 00  04 00  00 00 00 00  00 00 00 00
^^cmd  ^^len  ^^session=0  ^^status=0

00 00 00 00 00 00 00 00  00 00 00 00  01 00  00 00
^^ sender context = 0    ^^ options   ^^ver  ^^flags
```

### 2.5 UnRegisterSession

Header only, with the session handle filled in and `Length = 0`. The target does not
reply; it closes the TCP connection. Sending it is polite but not required — dropping TCP
achieves the same thing and the target cleans up.

### 2.6 SendRRData and SendUnitData

Both carry a CIP message inside a Common Packet Format item list. They differ only in
whether that message travels on a CIP connection.

`SendRRData` — unconnected, request/response:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 4 | UDINT | Interface Handle — `0x00000000` for CIP |
| 4 | 2 | UINT | Timeout, in **seconds** |
| 6 | n | — | Common Packet Format |

`SendUnitData` — connected:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 4 | UDINT | Interface Handle — `0x00000000` for CIP |
| 4 | 2 | UINT | Timeout — set to `0x0000`; the CIP connection carries its own timing |
| 6 | n | — | Common Packet Format |

The `Timeout` in `SendRRData` is the encapsulation-layer timeout and is coarse. It is not
the tick-based timeout inside `Unconnected_Send`, and it is not the connection watchdog.
A value of 0 means "no encapsulation timeout"; small integers such as 5 or 10 are typical.

### 2.7 Common Packet Format

CPF is a trivial item list.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Item Count |
| 2 | … | — | Items, back to back |

Each item:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Type ID |
| 2 | 2 | UINT | Length of the data that follows |
| 4 | n | — | Item data |

Item type IDs that matter:

| Type ID | Name | Data |
| ------- | ---- | ---- |
| `0x0000` | Null Address | Length 0. The address item of an unconnected message. |
| `0x000C` | ListIdentity Response | The identity payload (§13.2). |
| `0x00A1` | Connected Address | Length 4: the connection ID to send on. |
| `0x00B1` | Connected Data | 2-byte sequence count, then the CIP message. |
| `0x00B2` | Unconnected Data | The CIP message. |
| `0x0100` | ListServices Response | Service capability flags and a name. |
| `0x8000` | Sockaddr Info O to T | 16-byte big-endian `sockaddr_in`. |
| `0x8001` | Sockaddr Info T to O | 16-byte big-endian `sockaddr_in`. |
| `0x8002` | Sequenced Address | Implicit I/O only: connection ID plus sequence number. |

An **unconnected** message is always exactly two items:

```
item count = 2
  item 0:  type 0x0000  len 0
  item 1:  type 0x00B2  len N    <-- the CIP message request
```

A **connected** message is also two items, but both carry data:

```
item count = 2
  item 0:  type 0x00A1  len 4    <-- connection ID (the T-to-O ID the target handed back)
  item 1:  type 0x00B1  len N    <-- UINT sequence count, then the CIP message request
```

The connection sequence count is a 16-bit counter the originator increments on every
request. The target echoes it in the matching reply. It wraps at 65535 back to 0, and it
starts wherever you like — 1 is conventional. It is the correlation field for connected
traffic in the way the sender context is for the session as a whole.

---

## 3. CIP

### 3.1 The object model

A CIP device is a collection of **objects**. An object is an instance of a **class**.
Classes and instances are identified by number, not by name. Each instance holds
**attributes**, also numbered, and responds to **services**, also numbered.

- Class 0 does not exist. Instance 0 of a class is the *class itself* — its metadata
  (revision, instance count) rather than any particular object.
- Instances number from 1.
- Class IDs `0x0001`–`0x0063` are ODVA-defined and common to every CIP device.
  `0x0064`–`0x00C7` are vendor-specific. Logix's tag machinery lives up there.

Classes worth knowing:

| Class | Name | Use |
| ----- | ---- | --- |
| `0x01` | Identity | Vendor, product code, revision, serial, product name, status. |
| `0x02` | Message Router | The target of every explicit message. Hosts Multiple Service Packet. |
| `0x04` | Assembly | Implicit I/O data blocks. |
| `0x06` | Connection Manager | Forward Open, Forward Close, Unconnected Send. |
| `0xF5` | TCP/IP Interface | IP configuration. |
| `0xF6` | Ethernet Link | Port speed, duplex, counters. |
| `0x64` | Logix Controller (vendor) | Controller mode and status. |
| `0x68` | Program Name Object (vendor) | Logix: program-scoped tag enumeration. |
| `0x6B` | Symbol Object (vendor) | Logix: one instance per controller-scope tag. |
| `0x6C` | Template Object (vendor) | Logix: one instance per structure/UDT definition. |

### 3.2 Message Router request and reply

Every explicit CIP message, connected or not, has this shape.

Request:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 1 | USINT | Service code (bit 7 clear) |
| 1 | 1 | USINT | Request Path Size, **in 16-bit words** |
| 2 | 2×size | — | Request Path (EPATH) |
| … | n | — | Request Data — service specific |

Reply:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 1 | USINT | Service code with bit 7 set (request OR `0x80`) |
| 1 | 1 | USINT | Reserved — `0x00` |
| 2 | 1 | USINT | General Status |
| 3 | 1 | USINT | Size of Additional Status, in 16-bit words |
| 4 | 2×size | UINT[] | Additional Status (extended status) |
| … | n | — | Reply Data |

Two things follow from this and are worth internalizing:

1. The path size is in **words**, so a path is always an even number of bytes. Odd-length
   path components get a pad byte.
2. Reply data starts at a variable offset, because additional status is variable length.
   Parse the additional-status size before going looking for data. Most replies carry zero
   additional status words, which is exactly why implementations that assume zero fall
   over on the first error.

### 3.3 EPATH encoding

An EPATH is a sequence of segments. The top three bits of the first byte of a segment give
the segment type; the rest is type-specific.

| Bits 7–5 | Segment type |
| -------- | ------------ |
| `000` | Port segment — routing to another network or link |
| `001` | Logical segment — class, instance, attribute, member, connection point |
| `010` | Network segment — schedule, fixed tag, production inhibit |
| `011` | Symbolic segment |
| `100` | Data segment — includes the ANSI extended symbol used for tag names |
| `101` | Data type, constructed |
| `110` | Data type, elementary |
| `111` | Reserved |

**Logical segments.** Byte layout is `001` then three bits of logical type then two bits of
format.

| Logical type | 8-bit | 16-bit | 32-bit |
| ------------ | ----- | ------ | ------ |
| Class ID | `0x20` | `0x21` | — |
| Instance ID | `0x24` | `0x25` | `0x26` |
| Member ID | `0x28` | `0x29` | `0x2A` |
| Connection Point | `0x2C` | `0x2D` | `0x2E` |
| Attribute ID | `0x30` | `0x31` | — |

The 8-bit form is two bytes: the segment byte and the value. The 16-bit and 32-bit forms
insert a **pad byte** after the segment byte so the value lands on an even boundary:

```
20 06                  class 0x06         (8-bit)
21 00 6B 00            class 0x006B       (16-bit: seg, pad, UINT)
24 01                  instance 1         (8-bit)
25 00 34 12            instance 0x1234    (16-bit: seg, pad, UINT)
30 03                  attribute 3        (8-bit)
```

This padding is the "padded EPATH" convention, and it is what the message router request
path uses. A "packed EPATH" without the pad byte exists in the spec and appears inside
some connection paths and constructed data types; for explicit messaging to a Logix
processor everything is padded. Note that `25 00 00 00` is the standard way to say
"instance 0" when starting an enumeration — the 16-bit form with its pad byte.

**The canonical object path** is class then instance, optionally then attribute:

```
20 06 24 01            Connection Manager, instance 1
20 02 24 01            Message Router, instance 1
20 01 24 01 30 07      Identity, instance 1, attribute 7 (product name)
20 6B 25 00 00 00      Symbol Object class, instance 0
```

**Data segments.** The one that matters is the ANSI Extended Symbol, `0x91`:

| Offset | Size | Field |
| ------ | ---- | ----- |
| 0 | 1 | `0x91` |
| 1 | 1 | Length of the string in **bytes**, not words |
| 2 | n | The characters, ASCII, no terminator |
| — | 0 or 1 | Pad byte `0x00` if the length is odd |

This is how a Logix tag name goes in a path. `MyTag` becomes:

```
91 05 4D 79 54 61 67 00
   ^^ len=5
      M  y  T  a  g  ^^ pad, because 5 is odd
```

**Port segments** are covered under routing in §6.

### 3.4 Common services

| Code | Service | Notes |
| ---- | ------- | ----- |
| `0x01` | Get_Attributes_All | Every attribute of an instance, packed, in attribute order. |
| `0x02` | Set_Attributes_All | |
| `0x03` | Get_Attribute_List | Request: UINT count, then UINT attribute IDs. |
| `0x04` | Set_Attribute_List | |
| `0x05` | Reset | |
| `0x0A` | Multiple_Service_Packet | §9. |
| `0x0E` | Get_Attribute_Single | The workhorse. Path names the attribute; no request data. |
| `0x10` | Set_Attribute_Single | Request data is the raw attribute value. |
| `0x4E` | Forward_Close | On the Connection Manager. |
| `0x52` | Unconnected_Send | On the Connection Manager. **Also** Read Tag Fragmented on a tag. |
| `0x54` | Forward_Open | On the Connection Manager. |
| `0x5B` | Large_Forward_Open | On the Connection Manager. |

**Service codes are scoped to the class they are sent to.** `0x52` on the Connection
Manager is `Unconnected_Send`; `0x52` on a symbolic tag path is `Read Tag Fragmented`.
`0x4C` on a symbolic path is `Read Tag`; `0x4C` on the Template Object class is
`Read Template`. There is no global service registry, and reading service codes without
their class is how implementations get confused.

---

## 4. Connected versus unconnected messaging

CIP offers two ways to get an explicit message to a target.

**Unconnected.** Wrap the request in `Unconnected_Send` addressed to the Connection
Manager, put that in an encapsulation `SendRRData`, and send it. The target routes it,
executes it, and answers. Nothing is set up beforehand and nothing is torn down.

**Connected.** Establish a CIP connection with `Forward_Open`, which returns a pair of
connection IDs. Afterwards send bare message router requests in `SendUnitData`, addressed
by connection ID. Close with `Forward_Close`.

| | Unconnected | Connected (class 3) |
| --- | --- | --- |
| Setup cost | None | One Forward Open round trip |
| Per-message overhead | Route path on every message | Two bytes of sequence count |
| Payload limit on Logix | ~504 bytes of CIP data | Up to 511 bytes; ~4000 with Large Forward Open |
| Resource cost on the PLC | Unconnected message buffers — few, shared | One of a finite connection pool |
| Timeout behavior | Per-message ticks | Connection watchdog: RPI × multiplier |
| Failure detection | Only when a request times out | The connection itself times out |

For polling a Logix processor, connected class-3 messaging is the better choice for three
reasons: the payload ceiling is far higher with a Large Forward Open, per-message overhead
is two bytes instead of a repeated route path, and Rockwell processors have a small number
of unconnected message buffers that a poller can starve. Unconnected messaging is the
right choice for one-shot probes, for discovery, and for the Forward Open itself — a
Forward Open is always sent unconnected, since by definition no connection exists yet.

**Both of the above are *explicit* messaging, and both are CIP.** The distinction between
connected and unconnected is not the distinction between CIP and something else. There is
no non-CIP way to read a tag from a Logix processor: the wire protocol is the encapsulation
header, then CIP, then a CIP service on a CIP object, all the way down. Read Tag is service
`0x4C` on a CIP object addressed by a CIP path, and the browse in §10 is a pair of CIP
services on two vendor CIP classes.

*Implicit* messaging is the genuinely separate thing, and it is worth naming precisely so
it can be set aside:

| | Explicit (class 3, or unconnected) | Implicit (class 0/1) |
| --- | --- | --- |
| Transport | TCP 44818 | UDP 2222 |
| Carries | A service code and a path in every message | Raw bytes, no service code, no path |
| Addresses | Named tags, objects, attributes | A fixed Assembly instance agreed at Forward Open |
| Model | Request/response, client-driven | Cyclic production at the RPI, or change-of-state |
| Set up by | Forward Open with transport class 3 | Forward Open with transport class 0 or 1, plus Sockaddr Info items |
| Used for | HMI, SCADA, MSG instructions, programming software, this document | Controller to remote I/O, drives, and safety devices |

Implicit messaging is what a ControlLogix uses to scan an I/O rack. It moves a fixed,
pre-agreed block of bytes at a hard interval with no per-message overhead, which is why it
is fast — and it cannot name a tag, cannot browse, and cannot read something that was not
mapped into an Assembly instance when the connection was opened. It is not a faster way to
poll tags; it is a different service that does not do tag access at all. Every SCADA and
HMI client, and every Logix `MSG` instruction, uses explicit messaging. This document is
about explicit messaging from here on; implicit is mentioned only where the two share
machinery, which is the Forward Open and the CPF item list.

### 4.1 Unconnected_Send (service `0x52`, class `0x06` instance 1)

Request path: `20 06 24 01`.

Request data:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 1 | USINT | Priority / Time_tick |
| 1 | 1 | USINT | Timeout_ticks |
| 2 | 2 | UINT | Message Request Size, in bytes |
| 4 | n | — | The embedded message router request |
| — | 0 or 1 | — | Pad byte `0x00` if Message Request Size is odd |
| — | 1 | USINT | Route Path Size, in 16-bit words |
| — | 1 | USINT | Reserved — `0x00` |
| — | 2×size | — | Route Path (§6) |

The timeout is `2^(Priority/Time_tick AND 0x0F)` milliseconds per tick, multiplied by
`Timeout_ticks`. Bits 4–7 of the first byte are priority and are conventionally zero.
Common choices: tick `0x0A` (1024 ms) with 240 ticks is about four minutes and is
generously long; tick `0x06` (64 ms) with 157 ticks is about ten seconds and is a more
sensible poller value. What matters is that this timeout is enforced by the *routing
devices along the path*, not by the originator, and it is what turns a dead downstream
processor into a returned error rather than silence.

The embedded request is a complete message router request — service, path size, path,
data — and its path is relative to the *final* target, not to the router. The route path
in the outer request is what gets it there.

### 4.2 Forward_Open (`0x54`) and Large_Forward_Open (`0x5B`)

Request path: `20 06 24 01`. Sent unconnected, inside `SendRRData`.

Request data for the standard Forward Open:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 1 | USINT | Priority / Time_tick |
| 1 | 1 | USINT | Timeout_ticks |
| 2 | 4 | UDINT | O→T Network Connection ID — originator's choice, or 0 |
| 6 | 4 | UDINT | T→O Network Connection ID — originator's choice, or 0 |
| 10 | 2 | UINT | Connection Serial Number — unique per open connection |
| 12 | 2 | UINT | Originator Vendor ID |
| 14 | 4 | UDINT | Originator Serial Number |
| 18 | 1 | USINT | Connection Timeout Multiplier |
| 19 | 3 | — | Reserved, zero |
| 22 | 4 | UDINT | O→T RPI, in **microseconds** |
| 26 | 2 | UINT | O→T Network Connection Parameters |
| 28 | 4 | UDINT | T→O RPI, in microseconds |
| 32 | 2 | UINT | T→O Network Connection Parameters |
| 34 | 1 | USINT | Transport Type / Trigger |
| 35 | 1 | USINT | Connection Path Size, in 16-bit words |
| 36 | 2×size | — | Connection Path |

`Large_Forward_Open` (`0x5B`) is byte-identical except that the two Network Connection
Parameters fields are 4 bytes instead of 2, shifting everything after them:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 22 | 4 | UDINT | O→T RPI |
| 26 | 4 | UDINT | O→T Network Connection Parameters (32-bit form) |
| 30 | 4 | UDINT | T→O RPI |
| 34 | 4 | UDINT | T→O Network Connection Parameters (32-bit form) |
| 38 | 1 | USINT | Transport Type / Trigger |
| 39 | 1 | USINT | Connection Path Size |
| 40 | 2×size | — | Connection Path |

**Network Connection Parameters, 16-bit form:**

| Bits | Field | Values |
| ---- | ----- | ------ |
| 15 | Redundant Owner | 0 = exclusive owner, 1 = redundant |
| 14–13 | Connection Type | 0 = null, 1 = multicast, 2 = point-to-point, 3 = reserved |
| 12 | Reserved | 0 |
| 11–10 | Priority | 0 = low, 1 = high, 2 = scheduled, 3 = urgent |
| 9 | Connection Size Type | 0 = fixed, 1 = variable |
| 8–0 | Connection Size | Maximum bytes in one message on this connection |

A class-3 messaging connection is point-to-point, low priority, variable size, in both
directions: `0x4200 OR size`. For a 500-byte connection that is `0x43F4`.

**32-bit form** (Large Forward Open):

| Bits | Field |
| ---- | ----- |
| 31 | Redundant Owner |
| 30–29 | Connection Type |
| 28 | Reserved |
| 27–26 | Priority |
| 25 | Connection Size Type |
| 24–16 | Reserved, zero |
| 15–0 | Connection Size |

The equivalent for a 4000-byte connection is `0x42000FA0`.

**Transport Type / Trigger byte:**

| Bits | Field | Values |
| ---- | ----- | ------ |
| 7 | Direction | 0 = client, 1 = server |
| 6–4 | Production Trigger | 0 = cyclic, 1 = change of state, 2 = application object |
| 3–0 | Transport Class | 0–3; explicit messaging is class 3 |

For explicit messaging the value is `0xA3` — server, application-triggered, class 3.

**Connection Path** for a message connection to a Logix processor is the route path to the
processor (§6) followed by the Message Router object:

```
01 00                  port 1 (backplane), link address 0 (slot 0)
20 02 24 01            Message Router, instance 1
```

— six bytes, three words, so `Connection Path Size = 3`.

**Successful reply data:**

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 4 | UDINT | O→T Connection ID — assigned by the target; **this is the one you send on** |
| 4 | 4 | UDINT | T→O Connection ID — what the target sends on, normally echoing what was asked for |
| 8 | 2 | UINT | Connection Serial Number, echoed |
| 10 | 2 | UINT | Originator Vendor ID, echoed |
| 12 | 4 | UDINT | Originator Serial Number, echoed |
| 16 | 4 | UDINT | O→T API — Actual Packet Interval, microseconds |
| 20 | 4 | UDINT | T→O API |
| 24 | 1 | USINT | Application Reply Size, in words |
| 25 | 1 | USINT | Reserved |
| 26 | 2×size | — | Application Reply |

The target may return an API different from the RPI that was asked for — it grants what it
can.

**Which connection ID to send on.** A CIP connection ID names one direction of flow, and
the sender labels a packet with the ID of the direction it is sending in. The originator
sends originator-to-target, so every subsequent `SendUnitData` carries the **O→T** ID from
the reply in its connected address item (`0x00A1`). The T→O ID is what the target puts on
its replies. Since each side is the consumer of the direction it receives, each side names
that direction's ID: the originator picks the T→O ID in the request, and the target fills
in the O→T ID in the reply. Sending on the T→O ID is a natural misreading and produces a
connection that opens cleanly and then answers nothing.

The connection serial number, originator vendor ID, and originator serial number form the
triple that identifies the connection for `Forward_Close`. Pick a vendor ID and a serial
number and keep them stable for the life of the process; increment the connection serial
number per connection. Reusing a connection serial number while the old connection is
still open on the target is what produces extended status `0x0100`, "connection in use".

**Failure reply data** — when general status is non-zero, one additional status word
carries the extended status (§12.2), and the reply data is:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Connection Serial Number |
| 2 | 2 | UINT | Originator Vendor ID |
| 4 | 4 | UDINT | Originator Serial Number |
| 8 | 1 | USINT | Remaining Path Size — how far down the path the failure happened |
| 9 | 1 | USINT | Reserved |

`Remaining Path Size` is genuinely useful when diagnosing a routing failure: it says which
hop rejected the open.

### 4.3 Forward_Close (service `0x4E`)

Request path `20 06 24 01`, sent **unconnected**, like the open.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 1 | USINT | Priority / Time_tick |
| 1 | 1 | USINT | Timeout_ticks |
| 2 | 2 | UINT | Connection Serial Number |
| 4 | 2 | UINT | Originator Vendor ID |
| 6 | 4 | UDINT | Originator Serial Number |
| 10 | 1 | USINT | Connection Path Size, in words |
| 11 | 1 | USINT | Reserved |
| 12 | 2×size | — | Connection Path — the same path used to open |

The three identity fields must match the open exactly, and so must the path. A mismatch
returns extended status `0x0316`.

Closing matters. Logix processors have a bounded connection pool, and a connection that is
never closed sits there until its watchdog expires. Repeatedly opening without closing —
across, say, a restart loop — exhausts the pool and produces `0x0113` or `0x011A`.

---

## 5. Logix tag addressing

Logix processors are unusual among PLCs in that a tag is named, not addressed. There is no
"DB10.DBW4". A tag has a symbolic name, a type, and — if it is a structure — a template
that describes its layout. The name goes straight into the CIP request path as one or more
ANSI Extended Symbol segments (§3.3), and the path is the address.

### 5.1 A plain controller-scope tag

`Pump1_Speed`:

```
91 0B 50 75 6D 70 31 5F 53 70 65 65 64 00
   ^^ 11 chars
      P  u  m  p  1  _  S  p  e  e  d  ^^ pad
```

14 bytes, 7 words.

### 5.2 A structure member

Dots in the tag name become successive symbolic segments. `Motor.Speed`:

```
91 05 4D 6F 74 6F 72 00        "Motor" + pad
91 05 53 70 65 65 64 00        "Speed" + pad
```

Nesting continues the same way: `Line.Motor.Speed` is three segments.

### 5.3 An array element

An array index becomes a Member ID logical segment (`0x28` / `0x29` / `0x2A`) after the
name. `Temps[5]`:

```
91 05 54 65 6D 70 73 00        "Temps" + pad
28 05                          element 5
```

Indices above 255 use `29 00 <UINT>`; above 65535, `2A 00 <UDINT>`.

Multi-dimensional arrays get one member segment per dimension, in declaration order.
`Grid[2,3]`:

```
91 04 47 72 69 64             "Grid"  (4 chars, even, no pad)
28 02
28 03
```

Members and indices compose freely: `Line[2].Motor.Speed` is symbolic, member, symbolic,
symbolic.

### 5.4 Program-scoped tags

A program-scoped tag is reached by prefixing the program as its own symbolic segment,
using the literal text `Program:` plus the program name.
`Program:MainProgram.Conveyor_Run`:

```
91 13 50 72 6F 67 72 61 6D 3A 4D 61 69 6E 50 72 6F 67 72 61 6D 00
   ^^ 19 chars: "Program:MainProgram", odd, so a pad follows
91 0C 43 6F 6E 76 65 79 6F 72 5F 52 75 6E
   ^^ 12 chars: "Conveyor_Run", even, no pad
```

### 5.5 Bits inside an integer

Logix lets a program write `MyDint.3`, but that is a compiler convenience, not a wire
address. There is no path segment for "bit 3 of this DINT". Two options exist:

- **Read** the whole DINT and mask client-side.
- **Write** with the Read Modify Write service (§7.5), which applies an AND mask and an OR
  mask atomically inside the processor. This is the only correct way to set one bit
  without racing the program logic.

A `BOOL` array is different: it is stored as an array of 32-bit words ("implemented as a DWORD
array", 1756-PM020D). **Unsettled: what the index in a member segment picks.** PM020 reads as if it is
the word, so `Flags[37]` is bit 5 of element 1, masked by the client. An earlier version of this text
said it is the bit. Check it on a real processor before relying on either.

### 5.6 Symbol instance addressing

From Logix firmware v21 onward a tag can be addressed by its Symbol Object instance ID
instead of its name:

```
20 6B 25 00 4A 01              Symbol class, instance 0x014A
```

Six bytes regardless of how long the name is. This is the optimized addressing mode: the
controller already has an integer handle for every tag, the browse hands those handles out,
and from then on the name never has to go on the wire again.

**The size difference.** A Read Tag request is `service, path size, path, element count`.
Only the path changes:

| Tag | Symbolic path | Instance path |
| --- | ------------- | ------------- |
| `Speed` | 8 bytes | 6 bytes |
| `Pump1_Speed` | 14 bytes | 6 bytes |
| `Conveyor_Belt_Speed_Setpoint` | 30 bytes | 6 bytes |
| `Program:MainProgram.Conveyor_Belt_Speed_Setpoint` | 52 bytes | 6 bytes |

Rockwell tag names run to 40 characters and real ones are descriptive, so 20–40 bytes of
path per tag is normal. The saving compounds inside a Multiple Service Packet, where the
request budget is what limits how many tags fit in one round trip — see §16.2 for the
arithmetic, which works out to roughly 2.5× more tags per packet.

**Getting the instance IDs.** They come from the browse in §10.1, which returns a UDINT
instance ID beside every name. There is no way to compute or guess one, and no service that
maps a name to an ID on demand — a browse is the only source. So instance addressing is
strictly a second phase: browse once, then poll by ID.

**Structure members.** The instance segment addresses the *base tag* only. Members are
still appended as symbolic segments, and array indices as member segments, exactly as in
§5.2 and §5.3:

```
20 6B 25 00 4A 01              base tag, instance 0x014A
91 05 53 70 65 65 64 00        ".Speed"
```

The base tag is usually the long part of a name, so the saving survives. There is no
instance ID for a member; only whole tags get Symbol Object instances.

**Firmware.** Symbol Instance Addressing requires Logix firmware **v21 or later**. Earlier
firmware answers a symbolic path and rejects an instance path. The controller revision from
the Identity Object (§13.1, attribute 4) is the check — major revision ≥ 21 — and a client
that wants to work against older processors needs the symbolic path as a fallback anyway.

**Stability, and how it breaks.** Instance IDs are assigned by the controller and are
stable for as long as the program in it is. A program download can reassign them, and so can
creating or deleting tags. Nothing notifies a client that this happened; it has to ask, as below.
What a client that does not ask sees is that a previously good instance-addressed
read starts returning general status `0x04` or `0x05` — path segment error, or path
destination unknown — for a tag that certainly still exists, or, worse, quietly returns the
*wrong tag's* value if the ID was reused by something else during the download.

That last possibility is the reason instance IDs must never be persisted across a session.
**Asking whether anything changed.** Rockwell documents it in 1756-PM020, chapter 2, step 5 (read in
revision D, June 2016). `Get_Attribute_List` (`0x03`) of attributes 1, 2, 3, 4 and 10 on class
`0xAC`, instance 1:

```
03 03 20 AC 25 00 01 00  05 00  01 00 02 00 03 00 04 00 0A 00
```

Attributes 1 and 2 are 2 bytes each, 3, 4 and 10 are 4 bytes. What they mean does not matter: if any
differs from the last time, list the tags and templates again.

- The check can ride in the same Multiple Service Packet as the reads. If it changed, or answers
  `0x05` (a download is in progress), throw that packet's values away.
- Never put it in one packet with a write: the write would happen before the answer is seen. Check
  first, then write.
- A controller locked with CPU Lock answers `0x10`. Its tags cannot change while it is locked.
- Refresh after every reconnect as well.
- The manual's example reply (p. 55) says it holds 2 attributes and holds all 5. Perhaps a misprint; go by
  the attribute numbers, not by the count.

Not tried on a real processor yet.

The safe pattern is: browse on connect, hold the IDs in memory for the life of the
connection, discard them on any disconnect or reconnect, and treat `0x04`/`0x05` from an
instance-addressed read as "re-browse", not as "no such tag". A client that wants to be
certain can also re-read the name by symbolic path once and compare.

**Symbolic addressing is not deprecated.** It works on every firmware revision, it survives
downloads, and a tag name is a durable identity in a way an instance ID is not. Instance
addressing is a packing optimization layered on top of it, not a replacement for it.

---

## 6. Routing — port segments and the CIP route path

A CIP message can cross networks. The route path says which hops to take. It appears in
two places: the `Route Path` at the end of an `Unconnected_Send`, and the front of the
`Connection Path` in a `Forward_Open`.

### 6.1 Port segment encoding

| Bits | Field |
| ---- | ----- |
| 7–5 | `000` — port segment |
| 4 | Extended Link Address flag |
| 3–0 | Port number, 1–14; `15` means an extended port number follows |

**Simple form** — port 1–14, link address that fits in one byte:

```
<port>  <link address>
```

**Extended link address** — for anything that is not a single byte, such as an IP address
written as text:

```
<port | 0x10>  <link address length in bytes>  <link address bytes>  [pad if odd]
```

**Extended port number** — port > 14:

```
<0x0F or 0x1F>  <pad>  <UINT port number>  ...
```

On Rockwell hardware, **port 1 is the chassis backplane** and the link address is the slot
number. **Port 2 is the module's own network port** and the link address is the address on
that network — an IP address in ASCII for Ethernet, a node number for ControlNet or DH+.

### 6.2 Worked route paths

**A CompactLogix with a built-in Ethernet port**, processor at slot 0. Connect TCP to the
controller's IP, then hop the backplane to slot 0:

```
01 00                          port 1 (backplane), slot 0
```

Two bytes, one word.

**A ControlLogix chassis**, connecting to a 1756-EN2T's IP address, processor in slot 3:

```
01 03                          port 1 (backplane), slot 3
```

The slot in the path is the *processor's* slot, not the Ethernet module's. Getting this
wrong is the single most common EtherNet/IP setup mistake, and it shows up as extended
status `0x0204` (unconnected request timed out) or `0x0311` / `0x0312`.

**Two hops** — into a local chassis, out its Ethernet module in slot 2, across to a remote
chassis at 192.168.1.10, then to slot 0 there:

```
01 02                          backplane to slot 2
12 0C 31 39 32 2E 31 36 38 2E 31 2E 31 30
^^ port 2 with extended link address
   ^^ 12 bytes
      "192.168.1.10"           (12 chars, even, no pad)
01 00                          backplane to slot 0
```

18 bytes, 9 words.

**A connection path** is that route path with the target object appended:

```
01 03  20 02 24 01             slot 3, then Message Router instance 1
```

---

## 7. Read Tag and Write Tag

These are vendor services on the Logix tag objects. The request path is the tag path from
§5; the service code and request data are below. The type codes are in §11.

### 7.1 Read Tag — service `0x4C`

Request data:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Number of elements to read |

For a scalar, that is 1. For an array, it is the count starting at the element the path
names.

Reply data:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 or 4 | — | Type code |
| … | n | — | The packed value(s) |

The type code is **2 bytes for an atomic type** (`C4 00` for DINT, `CA 00` for REAL) and
**4 bytes for a structure**: the two bytes `A0 02`, then the 2-byte structure handle that
identifies the template.

```
Atomic:      C4 00  <4 bytes of DINT>
Structure:   A0 02  <handle lo> <handle hi>  <the packed structure image>
```

There is no element count in the reply. The caller knows how many it asked for; the
element size comes from the type.

### 7.2 Read Tag Fragmented — service `0x52`

For anything whose reply will not fit in one message.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Number of elements |
| 2 | 4 | UDINT | Byte offset into the tag's data |

The reply has the same shape as Read Tag — type code, then the fragment. General status
`0x06` (partial transfer) means there is more; reissue with the byte offset advanced by
the number of data bytes received. Status `0x00` on the last fragment.

The element count stays the *total* count across all fragments in most implementations;
what advances is the byte offset. The type code is repeated in every fragment.

Note the service code collision: `0x52` here, on a tag path, is Read Tag Fragmented.
`0x52` on the Connection Manager is `Unconnected_Send` (§4.1). Same byte, different class.

### 7.3 Write Tag — service `0x4D`

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 or 4 | — | Type code — must match the tag's actual type |
| … | 2 | UINT | Number of elements |
| … | n | — | The packed value(s) |

The reply carries no data; general status is the whole answer. A type code that does not
match the target tag returns `0xFF` with extended status `0x2107`.

### 7.4 Write Tag Fragmented — service `0x53`

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 or 4 | — | Type code |
| … | 2 | UINT | Number of elements — the total, not the count in this fragment |
| … | 4 | UDINT | Byte offset |
| … | n | — | This fragment's data |

### 7.5 Read Modify Write — service `0x4E`

Applies masks atomically, which is how a single bit is set without a read/modify/write
race against the running program.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Mask size in bytes — 1, 2, 4, 8, or 12 |
| 2 | n | — | OR mask — set bits are forced to 1 |
| … | n | — | AND mask — cleared bits are forced to 0 |

The processor computes `(value AND and_mask) OR or_mask`. To set bit 3 of a DINT: mask
size 4, OR mask `08 00 00 00`, AND mask `FF FF FF FF`. To clear it: OR mask `00 00 00 00`,
AND mask `F7 FF FF FF`.

`0x4E` on the Connection Manager is `Forward_Close`. Again: class scoping.

---

## 8. Arrays, structures, and UDTs

### 8.1 Arrays

Logix arrays are up to three dimensions and are stored **row-major** — the last index
varies fastest. A read of `Grid[0,0]` for `rows × cols` elements walks the whole array in
that order.

The element count in a Read Tag request may run past the element the path names, but not
past the end of the tag. Overrunning returns `0xFF` with extended status `0x2105`.

A `BOOL` array is packed into 32-bit words. Its declared length is in bits, and a read of
`n` elements starting at a bit index returns `n` bytes of `0x00`/`0xFF`, not packed bits —
the processor unpacks for you.

### 8.2 Structures

A structure read returns its **raw memory image**, exactly as the processor lays it out,
prefixed by the 4-byte structure type code. Nothing in that image says where the members
are. To interpret it, the template (§10.2) must be fetched and its member offsets applied.

Member alignment follows the obvious rules and should still not be assumed: 1-byte types
on any boundary, 2-byte on even, 4-byte on multiples of 4, `LINT`/`LREAL` on multiples of
8, `BOOL` members packed into bytes with the bit position carried in the member's type
word, and the structure as a whole padded out to the alignment of its largest member.
**Read the offsets out of the template rather than computing them.** Rockwell has changed
packing between firmware revisions, and a UDT that contains another UDT inherits the inner
one's alignment.

**Which structures may be read whole.** 1756-PM020D says only plain user-defined ones. Timers, Add-On
Instruction and module types are to be read member by member. Which error a processor gives for the
others is not known here yet.

### 8.3 The Logix STRING

`STRING` is a predefined structure, not an atomic type:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 4 | DINT | LEN — characters actually used |
| 4 | 82 | SINT[82] | DATA |
| 86 | 2 | — | Pad to 88 |

88 bytes on the wire whether the string holds 0 characters or 82. The bytes past `LEN` are
whatever was there before and must be ignored. User-defined string types exist with other
`DATA` lengths; their templates describe them the same way.

---

## 9. Multiple Service Packet — service `0x0A`

The batching mechanism. One request carries several complete message router requests; one
reply carries their several complete replies. This is what makes polling a group of tags
one round trip instead of twenty.

Request path: `20 02 24 01` — the Message Router.

Request data:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Number of services |
| 2 | 2×count | UINT[] | Offsets, each from the **start of this data block** to a request |
| … | n | — | The embedded requests, concatenated |

The first offset is therefore always `2 + 2 × count`. Each embedded request is a full
service/path-size/path/data structure, exactly as it would be if sent alone.

Reply data has the same shape:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Number of replies |
| 2 | 2×count | UINT[] | Offsets from the start of this data block |
| … | n | — | The embedded replies, concatenated |

Each embedded reply is a full CIP reply with its **own** general status and its own
additional status. Members succeed and fail independently: one bad tag name in a batch of
twenty does not fail the other nineteen.

The outer reply's general status is `0x00` when every member succeeded and `0x1E`
(embedded service error) when at least one did not — but firmware varies here, so parse
every member's status regardless of what the outer status says.

Constraints worth planning around:

- The whole packet, request and reply, must fit inside the connection size. The reply is
  the binding constraint, and its size is not known until it arrives; a batch sized off
  the requests can still overflow.
- A member whose individual reply would overflow returns `0x06` on that member. It then
  has to be re-issued on its own as a fragmented read — Read Tag Fragmented cannot
  usefully be continued from inside a batch.
- Multiple Service Packet cannot nest, and it cannot carry an `Unconnected_Send`.
- Rockwell processors have a practical limit on member count, typically a few hundred,
  well above the point where packet size binds first.

---

## 10. Browsing the tag database

**A full tag browse is supported, and it is a first-class part of the protocol.** A client
that knows only an IP address and a slot number can enumerate every tag in the controller
at runtime — no project file, no offline `.L5X` export, no Studio 5000, no vendor DLL. This
is how RSLinx's tag browser, every third-party OPC server, and every open-source driver
populate their tag lists.

Two objects carry the whole picture: the Symbol Object (`0x6B`) lists the tags, and the
Template Object (`0x6C`) describes any structure a tag has.

What a browse yields:

| Available | Where from |
| --------- | ---------- |
| Every controller-scope tag name | Symbol Object attribute 1 (§10.1) |
| Every program-scope tag name | Symbol Object, enumerated per program (§10.3) |
| Each tag's data type | Symbol Object attribute 2, the symbol type word (§10.2) |
| Whether it is atomic or a structure | Bit 15 of the type word |
| Array dimension count, and the dimensions | Bits 14–13 of the type word; attribute 8 |
| Element size in bytes | Symbol Object attribute 7 |
| A numeric instance ID for optimized addressing | The instance ID in every browse entry (§5.6) |
| The full layout of any UDT or predefined structure — member names, types, and byte offsets | Template Object (§10.4) |

What it does not yield is listed in §10.5.

The cost is several round trips. The Symbol Object enumeration is paged, returning as many
entries as fit in a reply and a `0x06` status meaning "call again from here", so a
controller with a few thousand tags takes a handful of exchanges; each distinct structure
type then costs two more exchanges to fetch its template. It is a start-up operation, not
something to repeat while polling.

### 10.1 Listing tags — Get Instance Attribute List, service `0x55`

Request path — the Symbol class, with the instance to start at:

```
20 6B 25 00 <start instance UINT>
```

Request data:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Number of attributes requested — 2 |
| 2 | 2 | UINT | `0x0001` — Symbol Name |
| 4 | 2 | UINT | `0x0002` — Symbol Type |

Reply data is a packed sequence, one entry per tag, in ascending instance order:

| Size | Type | Field |
| ---- | ---- | ----- |
| 4 | UDINT | Instance ID |
| 2 | UINT | Name length in bytes |
| n | chars | Name, ASCII, no terminator, **no pad** |
| 2 | UINT | Symbol Type |

There is no entry count. Walk to the end of the reply data.

General status `0x06` means the list was truncated. Reissue with the start instance set to
the last instance ID received **plus one**. Repeat until status `0x00`. On a controller
with a few thousand tags this takes several round trips.

Other Symbol Object attributes that are documented and useful:

| Attr | Type | Meaning |
| ---- | ---- | ------- |
| 1 | STRING | Symbol name |
| 2 | UINT | Symbol type (below) |
| 7 | UINT | Element size in bytes |
| 8 | UDINT[3] | Array dimensions; unused dimensions are 0 |

### 10.2 The symbol type word

The 16-bit type attribute is the key to everything else:

| Bits | Meaning |
| ---- | ------- |
| 15 | 1 = the tag is a structure, 0 = atomic |
| 14–13 | Number of array dimensions, 0–3 |
| 12 | Reserved; set on system/hidden tags in many firmware revisions |
| 11–0 | **If structure:** the Template Object instance ID |
| 10–8 | **If atomic:** bit position, when the tag is a BOOL packed into a byte or word |
| 7–0 | **If atomic:** the CIP elementary type code (§11) |

So `0x00C4` is a plain DINT; `0x60C4` is a two-dimensional DINT array; `0x8ADF` is a
structure whose template instance is `0x0ADF`.

Tags that should normally be filtered out of a browse:

- Names beginning with `__` — Rockwell internal.
- Bit 12 of the type word set.
- Names containing a `:` that are not the `Program:` prefix — module and routine
  bookkeeping entries.
- Type codes in the `0x01xx` range, which are internal map and control structures rather
  than user data.

### 10.3 Program-scoped tags

Instances whose name begins with `Program:` are programs, not tags. To enumerate the tags
inside one, prefix the symbolic program segment to the Symbol class path:

```
91 13 "Program:MainProgram" 00     the program, as a symbolic segment
20 6B 25 00 <start instance UINT>  then the Symbol class within it
```

Everything else about the enumeration — the two attributes, the packed reply, the `0x06`
continuation — is identical. Instance IDs restart per program and are only meaningful
together with the program prefix.

### 10.4 Reading a template — the Template Object, class `0x6C`

Given a template instance ID from a symbol type word, two exchanges describe the
structure.

**First, Get_Attribute_List (`0x03`)** on `20 6C 25 00 <template instance>`, asking for
four attributes:

| Attr | Type | Meaning |
| ---- | ---- | ------- |
| 1 | UINT | Structure handle — the CRC that appears in a struct read's type code |
| 2 | UINT | Member count |
| 4 | UDINT | Object definition size, in **32-bit words** |
| 5 | UDINT | Structure size in bytes — what a read of this structure returns |

Request data is `UINT count`, then the attribute IDs as UINTs. The reply is
`UINT count`, then per attribute `UINT id`, `UINT status`, then the value.

**Then Read Template — service `0x4C` on `20 6C 25 00 <template instance>`.** Note again
that this is `0x4C` on the *Template class*, not Read Tag.

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 4 | UDINT | Byte offset into the template definition |
| 4 | 2 | UINT | Number of bytes to read |

The total to read is `(attribute 4 × 4) − 23`. The constant is given in
1756-PM020D, chapter 2. Reading more returns an error, reading less truncates the names.

Status `0x06` means partial; continue with the offset advanced.

The reply data is the member array followed by a name blob.

**Member array** — `member count` entries of 8 bytes each:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Info — array element count for an array member; bit position for a BOOL member |
| 2 | 2 | UINT | Type — same encoding as the symbol type word (§10.2) |
| 4 | 4 | UDINT | Byte offset of this member within the structure |

**Name blob**, immediately after:

1. The template's own name, terminated by `;`. Vendor text follows the semicolon up to a
   `0x00` — discard it.
2. Then one NUL-terminated name per member, in member-array order.

A member whose type word has bit 15 set is a nested structure; its template instance is in
bits 11–0 and has to be fetched the same way. Templates form a tree, and browsing one
fully means walking it.

### 10.5 What a browse does not return

| Not available | Notes |
| ------------- | ----- |
| Tag descriptions and comments | They live in the offline project file. There is no documented CIP service that reads them. |
| Engineering units, scaling, min/max | Not protocol concepts. Logix has no such tag metadata to serve. |
| Alias resolution | An alias tag appears in the list, but which tag it points at is project-file information. |
| Ladder, routines, program structure | Only the tag database is exposed this way. |
| I/O module tag semantics | Module-defined tags appear as ordinary structures; what the bits mean comes from the module's documentation. |
| A change notification | Nothing tells a client the tag database changed. It has to ask: class `0xAC`, §5.6. |

Two more practical limits worth knowing before designing around a browse:

- **A browse is a snapshot.** It is accurate as of the moment it ran. A program download
  invalidates instance IDs and can change template layouts, and nothing announces it.
- **Not every listed instance is a user tag.** Rockwell internal entries, module
  bookkeeping structures, and the `Program:` entries themselves all come back in the same
  list and have to be filtered — see the filter list in §10.2.

---

## 11. CIP data types and on-the-wire encodings

All multi-byte values are little-endian. Floating point is IEEE 754.

### 11.1 Elementary types

| Code | Name | Size | Encoding |
| ---- | ---- | ---- | -------- |
| `0xC1` | BOOL | 1 | `0x00` false, `0xFF` true. Any non-zero should be read as true. The type word is `0x0nC1`: n is the bit's position in its byte, 0 to 7, for a BOOL in a UDT (PM020 p. 13). Mask it out. |
| `0xC2` | SINT | 1 | Signed 8-bit, two's complement |
| `0xC3` | INT | 2 | Signed 16-bit |
| `0xC4` | DINT | 4 | Signed 32-bit |
| `0xC5` | LINT | 8 | Signed 64-bit |
| `0xC6` | USINT | 1 | Unsigned 8-bit |
| `0xC7` | UINT | 2 | Unsigned 16-bit |
| `0xC8` | UDINT | 4 | Unsigned 32-bit |
| `0xC9` | ULINT | 8 | Unsigned 64-bit |
| `0xCA` | REAL | 4 | IEEE 754 single |
| `0xCB` | LREAL | 8 | IEEE 754 double |
| `0xCC` | STIME | 4 | Synchronous time, signed |
| `0xCD` | DATE | 2 | Days since 1972-01-01 |
| `0xCE` | TIME_OF_DAY | 4 | Milliseconds since midnight |
| `0xCF` | DATE_AND_TIME | 6 | DATE plus TIME_OF_DAY |
| `0xD0` | STRING | var | UINT character count, then that many 1-byte characters |
| `0xD1` | BYTE | 1 | Bit string, 8 bits |
| `0xD2` | WORD | 2 | Bit string, 16 bits |
| `0xD3` | DWORD | 4 | Bit string, 32 bits |
| `0xD4` | LWORD | 8 | Bit string, 64 bits |
| `0xD5` | STRING2 | var | UINT count, then 2-byte characters |
| `0xD6` | FTIME | 4 | Duration, microseconds |
| `0xD7` | LTIME | 8 | Duration, microseconds |
| `0xD8` | ITIME | 2 | Duration, milliseconds |
| `0xD9` | STRINGN | var | UINT char size, UINT count, then the characters |
| `0xDA` | SHORT_STRING | var | USINT count, then that many 1-byte characters |
| `0xDB` | TIME | 4 | Duration, milliseconds |
| `0xDC` | EPATH | var | A packed path |
| `0xDD` | ENGUNIT | 2 | Engineering units code |
| `0xDE` | STRINGI | var | Internationalized string |

Of these, a Logix processor realistically produces `0xC1`–`0xCB`, `0xD1`–`0xD3`, and
structures. `0xD0` STRING as an *elementary* type is not what a Logix `STRING` tag is —
that is a structure (§8.3), and the distinction trips people up.

### 11.2 Constructed types

| Code | Name | Notes |
| ---- | ---- | ----- |
| `0xA0` | STRUCT | Followed by a length byte and the structure handle. This is the `A0 02 hh hh` in a struct read reply. |
| `0xA1` | ARRAY | Followed by bounds and the element type |
| `0xA2` | ABBREV_STRUCT | Abbreviated form — CRC only |
| `0xA3` | ABBREV_ARRAY | Abbreviated form |

### 11.3 What a value actually looks like

```
DINT 1000            E8 03 00 00
INT -1               FF FF
REAL 3.14159         D0 0F 49 40
BOOL true            FF
DWORD 0x0000000C     0C 00 00 00
STRING "OK"          02 00 00 00 4F 4B 00 00 ... (LEN=2, then 82 DATA bytes, 88 total)
```

---

## 12. Status codes

### 12.1 CIP general status

| Code | Meaning |
| ---- | ------- |
| `0x00` | Success |
| `0x01` | Connection failure — see extended status |
| `0x02` | Resource unavailable |
| `0x03` | Invalid parameter value |
| `0x04` | Path segment error — a segment could not be parsed or the tag does not exist |
| `0x05` | Path destination unknown — the object named by the path is not there |
| `0x06` | Partial transfer — more data remains; continue with a fragmented request |
| `0x07` | Connection lost |
| `0x08` | Service not supported by this object |
| `0x09` | Invalid attribute value |
| `0x0A` | Attribute list error |
| `0x0B` | Already in the requested mode or state |
| `0x0C` | Object state conflict |
| `0x0D` | Object already exists |
| `0x0E` | Attribute not settable |
| `0x0F` | Privilege violation |
| `0x10` | Device state conflict — for example, the controller key switch |
| `0x11` | Reply data too large |
| `0x12` | Fragmentation of a primitive value |
| `0x13` | Not enough data supplied |
| `0x14` | Attribute not supported |
| `0x15` | Too much data supplied |
| `0x16` | Object does not exist |
| `0x17` | Service fragmentation sequence not in progress |
| `0x18` | No stored attribute data |
| `0x19` | Store operation failure |
| `0x1A` | Routing failure — request packet too large for some hop |
| `0x1B` | Routing failure — response packet too large for some hop |
| `0x1C` | Missing attribute list entry data |
| `0x1D` | Invalid attribute value list |
| `0x1E` | Embedded service error — a member of a Multiple Service Packet failed |
| `0x1F` | Vendor specific error — see extended status |
| `0x20` | Invalid parameter |
| `0x21` | Write-once value or medium already written |
| `0x22` | Invalid reply received |
| `0x23` | Buffer overflow |
| `0x24` | Message format error |
| `0x25` | Key failure in path — the electronic keying check failed |
| `0x26` | Path size invalid |
| `0x27` | Unexpected attribute in list |
| `0x28` | Invalid member ID |
| `0x29` | Member not settable |
| `0x2A` | Group 2 only server general failure |
| `0x2B` | Unknown Modbus error |
| `0x2C` | Attribute not gettable |
| `0xFF` | Vendor-specific general error — the extended status carries the real answer |

`0x04` with extended status `0x0000` is the everyday "no such tag". `0x05` usually means
the path reached a device but named an object it does not have.

### 12.2 Connection Manager extended status — Forward Open failures

Returned as one additional status word when a `Forward_Open` fails.

| Code | Meaning |
| ---- | ------- |
| `0x0100` | Connection in use, or duplicate Forward Open |
| `0x0103` | Transport class or trigger combination not supported |
| `0x0106` | Ownership conflict — something else owns that connection exclusively |
| `0x0107` | Target connection not found (also returned by Forward Close) |
| `0x0108` | Invalid network connection parameter |
| `0x0109` | Invalid connection size |
| `0x0110` | Target device not configured |
| `0x0111` | RPI not supported — the target may suggest one in the reply |
| `0x0113` | Out of connections |
| `0x0114` | Vendor ID or product code mismatch (electronic keying) |
| `0x0115` | Product type mismatch |
| `0x0116` | Revision mismatch |
| `0x0117` | Invalid connection point |
| `0x0118` | Invalid configuration format |
| `0x011A` | Connection request out of resources |
| `0x0203` | Connection timed out — the watchdog expired |
| `0x0204` | Unconnected request timed out — no answer from a downstream hop |
| `0x0205` | Parameter error in the Unconnected Send |
| `0x0206` | Message too large for the unconnected send service |
| `0x0207` | Unconnected acknowledge without reply |
| `0x0301` | No buffer memory available |
| `0x0302` | Network bandwidth not available |
| `0x0303` | No consumed connection ID filter available |
| `0x0311` | Invalid port ID in the route path |
| `0x0312` | Invalid link address in the route path |
| `0x0315` | Invalid segment type in the route path |
| `0x0316` | Forward Close identity did not match an open connection |
| `0x0317` | Connection scheduling not specified |
| `0x0318` | Link address to self is invalid |
| `0x0319` | Secondary resources unavailable |
| `0x031A` | Rack connection already established |
| `0x031C` | Miscellaneous |
| `0x031E` | No more user-configurable link consumer resources |
| `0x0800` | Network link in path is offline |
| `0x0810` | No target application data available |
| `0x0811` | No originator application data available |
| `0x0813` | Not configured to send scheduled priority data |

`0x0204` and `0x0311`/`0x0312` are almost always a wrong slot number or a wrong route
path. `0x0203` after a period of working is the watchdog: something stopped polling for
longer than `RPI × multiplier`.

### 12.3 Logix extended status under general status `0xFF`

| Code | Meaning |
| ---- | ------- |
| `0x2104` | Offset is beyond the end of the requested tag (PM020D lists it for fragmented writes; for reads it gives `0x2105` for this too) |
| `0x2105` | The number of elements extends beyond the end of the requested tag |
| `0x2106` | Insufficient packet space for the response |
| `0x2107` | The data type in the request does not match the tag's data type |

`0x2107` on a write is the type code being wrong. `0x2105` on a read is an element count
that overruns the array.

---

## 13. Identity and discovery

### 13.1 The Identity Object, class `0x01` instance 1

Readable with `Get_Attributes_All` (`0x01`) or one attribute at a time with
`Get_Attribute_Single` (`0x0E`) on `20 01 24 01 30 <attr>`.

| Attr | Type | Meaning |
| ---- | ---- | ------- |
| 1 | UINT | Vendor ID — 1 is Rockwell Automation / Allen-Bradley |
| 2 | UINT | Device Type — 14 is a programmable logic controller |
| 3 | UINT | Product Code |
| 4 | USINT×2 | Revision, major then minor |
| 5 | WORD | Status |
| 6 | UDINT | Serial Number |
| 7 | SHORT_STRING | Product Name — e.g. "1756-L83E/B" |

Attribute 5, the status word, is worth decoding: bit 0 is "owned", bit 2 "configured",
bits 4–7 the extended device status, bit 8 minor recoverable fault, bit 9 minor
unrecoverable fault, bit 10 major recoverable fault, bit 11 major unrecoverable fault.
A cheap read of the Identity object is the standard liveness probe — it exists on every
CIP device, takes no configuration, and does not touch user data.

### 13.2 ListIdentity

Encapsulation command `0x0063`, with no payload. Sent either over TCP on an established
connection or, more usefully, as a **UDP broadcast to port 44818**, which every
EtherNet/IP device on the subnet answers.

The reply is a CPF list with one `0x000C` item per device:

| Offset | Size | Type | Field |
| ------ | ---- | ---- | ----- |
| 0 | 2 | UINT | Encapsulation Protocol Version |
| 2 | 16 | — | Socket Address — **big-endian** `sockaddr_in` |
| 18 | 2 | UINT | Vendor ID |
| 20 | 2 | UINT | Device Type |
| 22 | 2 | UINT | Product Code |
| 24 | 2 | USINT×2 | Revision |
| 26 | 2 | WORD | Status |
| 28 | 4 | UDINT | Serial Number |
| 32 | 1+n | SHORT_STRING | Product Name |
| … | 1 | USINT | State |

The 16-byte socket address is `INT sin_family`, `UINT sin_port`, `UDINT sin_addr`, then 8
zero bytes — all big-endian, in the middle of an otherwise little-endian message.

---

## 14. Connection timing, keepalives, and reconnection

### 14.1 RPI and the watchdog

`Forward_Open` carries an RPI — Requested Packet Interval — in **microseconds**, for each
direction, plus a Connection Timeout Multiplier:

| Multiplier value | Factor |
| ---------------- | ------ |
| 0 | ×4 |
| 1 | ×8 |
| 2 | ×16 |
| 3 | ×32 |
| 4 | ×64 |
| 5 | ×128 |
| 6 | ×256 |
| 7 | ×512 |

The connection watchdog is `RPI × factor`. Any traffic on the connection resets it. If
nothing crosses the connection for that long, the target tears it down and the next
`SendUnitData` fails.

For class-3 explicit messaging the RPI is not a schedule — nothing is produced cyclically
— it is only the input to that watchdog. A typical setting is an RPI of 1,000,000 µs (one
second) with a multiplier of 4 (×64), giving a 64-second watchdog. A poller that reads
every 100 ms never comes near it.

### 14.2 Keepalives

Two independent timers can kill a working setup:

- **The CIP connection watchdog**, above. Reset by any connected traffic. If polling can
  legitimately pause for longer than the watchdog, send something cheap — a
  `Get_Attribute_Single` on the Identity object — before it expires.
- **The encapsulation session inactivity timeout.** Rockwell EtherNet/IP modules expose
  this as attribute 13 of the TCP/IP Interface object (class `0xF5`), in seconds, with 0
  meaning "never". Defaults vary by module and firmware; 120 seconds is common. An
  encapsulation `NOP` — which needs no reply — resets it, and so does any real request.

Ordinary polling resets both, so keepalives only matter for a connection that is
deliberately idle.

### 14.3 Connect, fail, reconnect

The full startup sequence:

1. TCP connect to port 44818.
2. `RegisterSession` → session handle.
3. `Forward_Open` (usually `Large_Forward_Open`) inside `SendRRData` → connection IDs.
4. Poll with `SendUnitData`.

Everything in that chain is nested. A session handle is meaningless on a different TCP
connection, and a connection ID is meaningless in a different session. So there is no
partial recovery: **any** failure at any layer means tearing down and rebuilding from the
TCP connect. Trying to reuse a connection ID after a TCP reconnect returns nothing useful.

Signals that the connection is gone:

| Signal | Meaning |
| ------ | ------- |
| TCP `RST` or `FIN` | The target closed, rebooted, or the path broke. |
| Read timeout on a connected request | Processor busy, gone, or the path broke. |
| Encapsulation status `0x0064` | The session was dropped; re-register. |
| General status `0x01`, extended `0x0203` | Connection watchdog expired at the target. |
| General status `0x01`, extended `0x0204` | A downstream hop stopped answering. |

Note that a Logix processor accepting a TCP connection and answering `RegisterSession`
proves only that the *Ethernet module* is alive. If the processor behind it is missing,
faulted, or in the wrong slot, that shows up at the `Forward_Open`, not before. A
connectivity check that stops at `RegisterSession` is not checking the PLC.

On reconnect, the tag database may have changed — a program download changes symbol
instance IDs and can change template layouts. Anything cached from a browse should be
treated as invalidated by a reconnect.

---

## 15. Sizes, limits, and a worked exchange

### 15.1 Limits

| Limit | Value |
| ----- | ----- |
| Encapsulation `Length` field | 16-bit, so 65535 bytes of payload |
| Unconnected CIP request data on Logix | About 504 bytes |
| Standard Forward Open connection size | 9-bit field, so 511 bytes maximum |
| Large Forward Open connection size | Field is 16-bit; ControlLogix and CompactLogix v20+ grant up to about 4000 bytes |
| Route path size | 8-bit word count, so 255 words |
| Request path size | 8-bit word count, so 255 words — 510 bytes of tag name |
| Symbol name length | 40 characters in Logix |

Intermediate modules matter: an older 1756-ENBT will refuse to forward a packet larger
than it supports even if both endpoints agreed to it, and that shows up as general status
`0x1A` or `0x1B`. When routing through old hardware, negotiate a smaller connection.

### 15.2 A complete connected Read Tag

Reading the DINT tag `Pump1_Speed` over an established class-3 connection.

The CIP request — service `0x4C`, a 7-word symbolic path, one element:

```
4C 07 91 0B 50 75 6D 70 31 5F 53 70 65 65 64 00 01 00
^^ Read Tag
   ^^ path size = 7 words
      ^^ ^^ ANSI symbol, 11 bytes
            P  u  m  p  1  _  S  p  e  e  d  ^^ pad
                                               ^^^^^ 1 element
```

18 bytes.

Wrapped in CPF as connected data, with sequence count 1 and connection ID `0x0A1B2C3D`:

```
02 00                      item count = 2
A1 00 04 00 3D 2C 1B 0A    connected address, the T-to-O connection ID
B1 00 14 00                connected data, 20 bytes
01 00                      connection sequence count = 1
4C 07 91 0B ...            the 18-byte CIP request
```

34 bytes.

Wrapped in `SendUnitData`:

```
70 00 28 00 <session handle> 00 00 00 00
<8 bytes sender context> 00 00 00 00
00 00 00 00                interface handle = 0 (CIP)
00 00                      timeout = 0
02 00 A1 00 ...            the 34-byte CPF
```

24 header bytes plus 40 payload bytes: 64 bytes on the wire.

The reply, unwrapped down to CIP:

```
CC 00 00 00 C4 00 E8 03 00 00
^^ 0x4C | 0x80
   ^^ reserved
      ^^ general status = success
         ^^ additional status size = 0 words
            ^^^^^ type code C4 00 = DINT
                  ^^^^^^^^^^^ 0x000003E8 = 1000
```

`Pump1_Speed` is 1000.

If the tag did not exist, the same 10-byte position would instead hold:

```
CC 00 04 00
      ^^ path segment error
         ^^ no additional status
```

— four bytes, no data, and the reason that the additional-status size must be parsed
before reaching for reply data.

---

## 16. Polling strategies — what the protocol allows

Everything above is mechanism. This section collects the choices those mechanisms leave
open to a client that wants to read a set of tags repeatedly. It describes what is
possible, not what any particular client should do.

There is one constraint that frames all of it: **named tag access is polled.** The protocol
offers no subscription, no exception reporting, and no push for named tags. Change-of-state
production exists only for implicit I/O connections, which cannot name a tag (§4). A client
that wants to know when a tag changed reads it and compares.

### 16.1 The axes

Four independent choices, which combine freely:

| Axis | Options |
| ---- | ------- |
| Transport | Unconnected `SendRRData`, or a class-3 connection via `Forward_Open` |
| Connection size | Standard Forward Open (≤ 511 bytes), or Large Forward Open (~4000 on v20+) |
| Addressing | Symbolic path (the tag name), or Symbol Instance Addressing (a 6-byte ID, v21+) |
| Batching | One tag per request, or many via Multiple Service Packet; plus whole-array and whole-structure reads |

### 16.2 What batching and addressing are worth

The binding limit on a Multiple Service Packet is the connection size, and both the request
and the reply have to fit. Counting a single DINT tag:

*Request side* — MSP overhead is 6 bytes of service and path, plus 2 bytes of count, plus
2 bytes of offset per member. Each embedded Read Tag is 1 service + 1 path size + path + 2
element count.

| Addressing | Path | Per-tag request cost |
| ---------- | ---- | -------------------- |
| Symbolic, 20-character name | 22 bytes | 28 bytes (26 + 2 offset) |
| Symbol instance | 6 bytes | 12 bytes (10 + 2 offset) |

*Reply side* — each embedded reply is 4 bytes of header, 2 bytes of type, then the data.
A DINT costs 10 bytes, plus its 2-byte offset: 12 bytes either way, since the reply carries
no path.

Putting those together:

| Connection | Addressing | Tags per round trip | Bound by |
| ---------- | ---------- | ------------------- | -------- |
| 500 bytes | Symbolic | ~17 | Request |
| 500 bytes | Instance | ~41 | Both, evenly |
| 4000 bytes (Large) | Symbolic | ~142 | Request |
| 4000 bytes (Large) | Instance | ~330 | Both, evenly |

Two things fall out. A Large Forward Open is worth roughly 8× on its own. Instance
addressing is worth roughly 2.4× on top of that, and it is worth *more* the longer the tag
names are — with 40-character names and a 500-byte connection, symbolic manages about 10
tags per packet against the same 41.

Note that these are DINT figures. Wider data shifts the bound to the reply side, where
addressing makes no difference: a batch of REALs behaves like a batch of DINTs, but a batch
of 88-byte STRINGs is reply-bound at about 5 per 500-byte packet no matter how it is
addressed.

### 16.3 Reading more than one value per request

Three mechanisms return many values for one request path, and they compose with batching:

- **Array element count.** A Read Tag on `Temps[0]` with an element count of 100 returns
  100 elements in one reply, at one path's cost (§7.1). This is by far the cheapest way to
  read contiguous data.
- **Whole-structure read.** Reading a UDT tag returns the structure's entire memory image
  in one reply (§8.2). One path, one round trip, every member. The cost is that the reply
  is opaque bytes: the template must have been fetched (§10.4) and the member offsets
  applied client-side. This is the "read the UDT" approach — distinct from instance
  addressing, and stackable with it.
- **Fragmented reads.** For a tag whose value exceeds the connection size, Read Tag
  Fragmented walks it in pieces (§7.2). This is a necessity rather than an optimization,
  and it cannot be driven from inside a Multiple Service Packet (§9).

A tag that is only partly interesting is a real tradeoff: reading a 500-byte UDT to get one
DINT out of it wastes 496 bytes of a shared budget, where a symbolic read of
`Motor.Speed` costs about 30. Which wins depends on how many members of that structure are
wanted.

### 16.4 The combinations, end to end

| Strategy | Requires | Round trips for 100 DINTs | Notes |
| -------- | -------- | ------------------------- | ----- |
| Unconnected, symbolic, one tag per request | Nothing | 100 | Simplest possible client. Starves the processor's unconnected buffers. |
| Connected, symbolic, one tag per request | Forward Open | 100 | Still one round trip per tag, but cheap ones. |
| Connected, symbolic, Multiple Service Packet | Forward Open | ~6 | The classic baseline. Works on any firmware. |
| Connected, Large, symbolic, MSP | v20+ | 1 | |
| Connected, Large, instance, MSP | v21+, plus a browse | 1 | Lowest bytes on the wire; needs the browse and the re-browse story of §5.6. |
| Connected, Large, single array read | Contiguous array | 1 | Cheapest of all, when the data happens to be an array. |

A client that supports the last row for arrays, the MSP rows for scattered tags, and
symbolic addressing as a fallback for pre-v21 firmware covers the realistic range.

### 16.5 What limits the rate

Packet count is usually not the constraint; the processor is. Relevant ceilings:

- **Connections.** Each `Forward_Open` consumes one of a bounded pool — a 1756-EN2T
  supports a few hundred CIP connections, a small CompactLogix far fewer. Exhausting it
  returns `0x0113` (§12.2).
- **Packets per second.** Rockwell publishes per-module figures (ENET-TD001). Exceeding
  them shows up as latency and dropped connections rather than an error code.
- **Controller scan impact.** Explicit messages are serviced in the controller's system
  overhead time slice. Aggressive polling of a busy processor extends its scan.
- **Intermediate modules.** An older bridge may refuse to forward a large packet even when
  both endpoints agreed to it — `0x1A` / `0x1B` (§12.1, §15.1).

---

## 17. Reference material

### Specifications

- **The CIP Networks Library, Volume 1: Common Industrial Protocol.** ODVA. The object
  model, EPATH, services, connections, status codes, data types. The authoritative source
  for everything in §3, §4, §11 and §12.
- **The CIP Networks Library, Volume 2: EtherNet/IP Adaptation of CIP.** ODVA. The
  encapsulation layer, CPF, the TCP/IP Interface and Ethernet Link objects, UDP I/O.
  Everything in §2.
  Both volumes are sold by ODVA; membership includes them.
  <https://www.odva.org/subscriptions-services/specifications/>

### ODVA public material

- ODVA technology overview and EtherNet/IP landing page —
  <https://www.odva.org/technology-standards/key-technologies/ethernet-ip/>
- *EtherNet/IP Quick Start for Vendors* (ODVA publication PUB00213) — a free document that
  reproduces the encapsulation header, the CPF item list, and a worked
  RegisterSession/SendRRData exchange. The best free substitute for Volume 2.
- *Recommended Functionality for EtherNet/IP Devices* (PUB00070) — timeouts, TCP behavior,
  and what a well-behaved device does.

### Rockwell documentation

- **1756-PM020, *Logix5000 Data Access***. The one Rockwell publication that documents the
  Symbol Object, the Template Object, the symbol type word, Read Tag and Write Tag and
  their fragmented forms, and the tag-name-to-path encoding. Essential for §5, §7 and §10.
- **ENET-AP001, *EtherNet/IP Network Devices User Manual*** — connection counts, RPI
  behavior, and what each Ethernet module can route.
- **1756-PM011, *Logix5000 Controllers Messages*** — how MSG instructions are configured,
  which is a useful mirror of what a client is doing on the wire.
- **ENET-TD001, *EtherNet/IP Network Devices Technical Data*** — the per-module connection
  and packet-rate limits that constrain batching.

### Open implementations worth reading

- **libplctag** — <https://github.com/libplctag/libplctag>. A C implementation of
  EtherNet/IP for Logix. Its `ab/` directory is a working reference for path building,
  Forward Open parameters, fragmented reads, and error decoding.
- **OpENer** — <https://github.com/EIPStackGroup/OpENer>. An ODVA-endorsed EtherNet/IP
  *adapter* (target) stack in C. Useful from the other side: it shows what a compliant
  target does with the messages a client sends.
- **pycomm3** — <https://github.com/ottowayi/pycomm3>. Python, and unusually well
  commented on the Logix-specific parts — the symbol type word, template parsing, and the
  `(size × 4) − 23` template read constant are all explained in its source.
- **cpppo** — <https://github.com/pjkundert/cpppo>. Python, with a parser-driven
  description of the CIP grammar that is a good cross-check for EPATH encoding.

### Packet analysis

- **Wireshark** dissects EtherNet/IP and CIP natively — filters `enip` and `cip`. It
  decodes the encapsulation header, CPF items, message router requests, and most CIP
  services, including Forward Open parameters. For anything ambiguous in this document,
  a capture of RSLinx or Studio 5000 talking to a real processor settles it.
- The Wireshark dissector source (`epan/dissectors/packet-cip.c` and `packet-enip.c`) is
  itself a dense, accurate reference for field layouts and status code tables.
