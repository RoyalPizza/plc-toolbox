# Third-party reference documents

Other people's documents, kept in `docs/downloaded/` and never committed. Fetch them with:

```
powershell -ExecutionPolicy Bypass -File docs\download.ps1
```

Every PDF gets a `.txt` sibling (`pdftotext -layout`) so it can be grepped. Paths below are
relative to `docs/downloaded/`. Gathered for `enet-tool` on 2026-09-29; the library's
EtherNet/IP work reads the same set.

`rockwell/1756-in603c-en-p` (old 1756-EN2T install instructions, 2010) is no longer on
Rockwell's site, so the script cannot fetch it; `1756-in050` replaces it.

## Where to look for what

| Question | Go to |
|---|---|
| ListIdentity request/reply byte layout (encap cmd 0x0063, CPF item 0x000C) | `opener/encap.c`, `cpf.c`; `wireshark/packet-enip.c` |
| Identity object fields in the reply (vendor, device type, product code, rev, status, serial, name, state) | `opener/cipidentity.c/.h` |
| "Disable BOOTP/DHCP" on the wire = CIP Set_Attribute_Single, TCP/IP Interface Object (class 0xF5, inst 1, attr 3 Configuration Control → 0 = static) | `opener/ciptcpipinterface.c` (attr 3 ~line 375); `wireshark/packet-cip.c` |
| Unconnected explicit messaging (SendRRData 0x006F, RegisterSession 0x0065) | `opener/encap.c`, `cpf.c`, `cipmessagerouter.c` |
| CIP service codes, class IDs, data types | `opener/ciptypes.h`, `cipcommon.c`; `wireshark/packet-cip.c` |
| BOOTP packet format, ports 67/68, broadcast flag | `rfc/rfc951.txt`, `rfc/rfc1542.txt` |
| DHCP messages (Discover/Offer/Request/Ack) and state machine | `rfc/rfc2131.txt` |
| DHCP/BOOTP options (1 mask, 3 router, 53 msg type, 255 end, …) | `rfc/rfc2132.txt` (supersedes `rfc1533.txt`), `rfc/rfc3396.txt` (long options) |
| Real-world BOOTP/DHCP parsing edge cases | `wireshark/packet-dhcp.c` |
| Broadcast / subnet addressing background | `rfc/rfc919.txt`, `rfc922.txt`, `rfc894.txt` |
| Rockwell BOOTP-DHCP Server tool workflow + Disable BOOTP/DHCP (and RSLinx fallback) | `rockwell/enet-um006_-en-p` (~line 1306 in .txt) |

| PROFINET discovery and device names, byte by byte | `wireshark/packet-pn-dcp.c`; the rules for names: `siemens/Communication_Function_Manual_109767623` p. 155 (~line 6115 in .txt) |
| Reading a PROFINET device's ports and serial number | `wireshark/packet-dcerpc-pn-io.c`; `siemens/PNIO_DevKits_Interface_V4.7.0` |
| Naming an ABB CM589-PNIO, and its rotary switches | `abb/AC500_V3_PLC_Automation_Manual_3ADR010583`, ~line 74993 in .txt |

## Files

### rfc/
- `rfc951` BOOTP · `rfc1542` BOOTP clarifications/extensions · `rfc2131` DHCP · `rfc2132` DHCP options
- `rfc1533` older options (superseded) · `rfc3396` long options · `rfc894` IP over Ethernet · `rfc919`/`rfc922` broadcasting

### odva/ (public ODVA publications)
- `PUB00213R0` EtherNet/IP Quick Start for Vendors (developer handbook)
- `PUB00123R1` CIP and the Family of CIP Networks (overview)
- **Not included:** The CIP Networks Library Vol 1 (CIP) and Vol 2 (EtherNet/IP Adaptation). These are the authoritative
  specs but are sold by ODVA (subscription). OpENer + Wireshark sources cover the wire formats we need.

### rockwell/ (Rockwell Automation)
**843E / 843ES encoder**
- `843-um001` User manual, standard + CIP Safety models (the 843ES-UM001 number from the README 404s; this is its current replacement). Address switches ~line 2114 in .txt
- `843-in001` Installation instructions
- `843es-pp001` Product profile
- `safety-at183` Safe homing application technique (843ES + GuardLogix, context only)

**1734-AENT / 1734-AENTR (POINT I/O adapter)**
- `1734-um011` AENT user manual
- `1734-um014` AENTR user manual (also 1738-AENTR)
- `1734-in590` AENT installation instructions
- `1734-in040` AENTR installation instructions (thumbwheels 999/888, ~line 347)

**1756-EN2T / EN2TR (ControlLogix)**
- `1756-in050` Current install instructions (G, Oct 2024)
- `1756-in603c` Older EN2T install instructions (2010, matches older hardware in the field)
- `enet-in002` Stub only: points to 1756-IN050
- `1756-td003` ControlLogix comms module specs
- `enet-um001` Stub only: points to ENET-UM006
- `1756-um022` GuardLogix 5570 user manual (safety controller context for 843ES)

**General**
- `enet-um006` EtherNet/IP Network Devices user manual: **BOOTP-DHCP server tool, Disable BOOTP/DHCP**
- `enet-rm002` Ethernet Design Considerations reference manual
- `enet-at002` EtherNet/IP Socket Interface application technique

### abb/ (AC500 V3 PLCs, for `tools/abb-plc/`)
- `3ADR010583` PLC Automation manual, Automation Builder 2.9.1: SD card, firmware, display, ports, PROFINET
- `3ADR010278` Hardware manual: CPU revisions, module LEDs
- `3ADR011074` System manual: overview
- `3ADR025091M0212` AC500-S safety user manual V1.3.2: safety CPU switches, LEDs, updates

What we use from them, by page: `tools/abb-plc/docs/guide.md`.

### siemens/ (PROFINET, for `tools/profinet-tool/`)
- `PROFINET_with_STEP7_V18_49948856` Function manual: device names and addresses (4.2.3), device replacement (6.9),
  topology, diagnostics
- `Communication_Function_Manual_109767623` SIMOTION communication: rules for device names, records, I&M data, ports used
- `PNIO_DevKits_Interface_V4.7.0_109782249` Siemens' development kits for devices: how a device sees DCP and records
- `PRONETA_V3.2_67460624` Siemens' free network tool: what ours is measured against

**Not fetched, to be got by hand if wanted:**
- PI's guidelines for planning (8.062), cabling (8.072) and commissioning (8.082): free, but the site asks to accept a
  licence first: https://www.profibus.com/download/profinet-installation-guidelines
- PI's *Diagnosis for PROFINET* (7.142) and *I&M Functions* (3.502): members only
- The standard itself, IEC 61158-5-10 and -6-10, IEC 61784-2: sold by IEC
- Siemens' *PROFINET System Description* (19292127) and *From PROFIBUS DP to PROFINET IO* (19289930), which lists the
  records: support.industry.siemens.com refuses downloads by a script, a browser gets them

### opener/, wireshark/, npcap/
- `opener/` Selected source files from OpENer (ODVA's open-source EtherNet/IP stack, adapted BSD license, see `LICENSE.txt`)
- `wireshark/` Wireshark dissectors for ENIP, CIP, DHCP, PROFINET. **GPL: read for reference only, do not copy code into the tool.**
- `npcap/` Npcap SDK 1.16 without the import libraries: `Include/pcap/pcap.h` (types and function declarations `raw.cpp` mirrors), `docs/wpcap/*.html` (pcap function reference), `Npcap_Guide.html`, `Examples-pcap/` (`LoadNpcapDlls` pattern)
- `ieee-oui.csv` IEEE MAC prefix registry (MA-L), downloaded 2026-09-29. Rockwell Automation: `grep -i rockwell`

ARP: `rfc/rfc826.txt`. ACD: `odva/PUB00123` §3.3.10 (`rfc/rfc5227.txt`). Gratuitous ARP at startup: `rockwell/enet-rm002` ~line 556.
