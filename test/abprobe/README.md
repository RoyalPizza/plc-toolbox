# abprobe — what it does on the wire

A read-only probe of an Allen-Bradley Logix processor. It runs the steps below in order,
logs each one, and hex-dumps every packet. It never writes.

## The layers

```
TCP 44818
 └─ Encapsulation      24-byte header: command, length, session handle, status
     └─ CIP            service code + path ("what to do" + "to which object")
         └─ Tag data   type code + value bytes
```

Every request is one encapsulation frame with a CIP message inside it. There are two ways
to send CIP:

- **Unconnected** (`SendRRData`). Each request stands alone. Used only to open and close
  the connection.
- **Connected** (`SendUnitData`). Rides on a connection opened by Forward Open. Used for
  everything else: browse and reads.

## The flow

| # | Step | On the wire |
|---|------|-------------|
| 0 | Address | Nothing sent. `172.24.169.10/1/0` → IP, then the route: port 1 (backplane), slot 0. |
| 1 | ListIdentity | New TCP socket, encapsulation `0x63`, no session. The **Ethernet module** says who it is. Socket closed. |
| 2 | Connect | TCP → `RegisterSession` (`0x65`), which returns a session handle → **Forward Open** (unconnected, routed through the backplane to slot 0). Tries Large Forward Open (`0x5B`, 4000-byte packets) first, then standard (`0x54`, 500 bytes). The reply gives the connection ID that every later request carries. |
| 3 | Processor identity | `Get_Attributes_All` (`0x01`) on the Identity object. Now it's the **CPU** answering, which confirms the route reached the L8. |
| 4 | Raw tag listing | `Get_Instance_Attribute_List` (`0x55`) on the Symbol object (class `0x6B`), asking for name + type. The answer comes back a page at a time (status `0x06` = "more"). Repeated under each `Program:X` for program tags. Nothing filtered. |
| 5 | Library browse | The same request, through the library's own browse, which keeps only single-value controller tags. Compared against step 4. |
| 6 | Ini tags | For each tag in `[tags]`: one **Read Tag** (`0x4C`) sent raw, to log its real type and bytes, then the same read through the library path. |
| 7 | Read everything browsed | Many Read Tags packed into one **Multiple Service Packet** (`0x0A`), as many as fit in the packet size from step 2, several packets if needed. This is exactly how the engine polls. |
| 8 | Edge cases | Reads meant to fail, to capture the real error codes: missing tag, wrong declared type, array index out of range, a structure. Plus an array element and a program tag that should succeed. |
| 9 | Poll loop | Step 7's batched read on up to 32 tags, every 100 ms for 30 s. Timing logged. |
| 10 | Idle | 90 s with no reads, only encapsulation `NOP` (`0x00`) keepalives every 30 s. Then one read, to prove the connection survived. |
| 11 | Reconnect ×3 | **Forward Close** (`0x4E`) + `UnRegisterSession` (`0x66`) + close the socket, then step 2 again and one read. Checks the PLC frees the connection each time. |
| 12 | Disconnect | Forward Close, UnRegisterSession, close. |

## Why it can't write

Every outgoing packet passes a check before it's sent. Connected requests may only be
`0x01`, `0x03`, `0x0E`, `0x4C`, `0x52`, `0x55`, or a `0x0A` whose members are all on that
list. Unconnected requests may only be Forward Open or Forward Close. Anything else
(Write Tag is `0x4D`) stops the program before the request leaves.

## Running it

1. Copy `bin\abprobe.exe` and `bin\abprobe.ini` into one folder.
2. Edit the ini: address, and some known tag names under `[tags]`.
3. Run it. About 2½ minutes.
4. Bring back `abprobe-<date>-<time>.log`, which is written next to the exe.

Build: `build.bat release`.
