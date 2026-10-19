# enetprobe — what it does on the wire

A read-only probe of EtherNet/IP discovery. It asks "who's out there" every way
EtherNet/IP allows, then shows which way each device answered. It changes nothing on
any device.

## ListIdentity in one paragraph

ListIdentity is a command in EtherNet/IP itself, the open ODVA standard, so any
vendor's EtherNet/IP device answers it, not just Allen-Bradley ones. The request is a
24-byte encapsulation header with command `0x63`, sent to port **44818**. No session
or connection is needed. The reply carries vendor, device type, product code, firmware
revision, serial number, product name, and the device's own IP. Devices that don't
speak EtherNet/IP (PCs, phones, routers, PROFINET or Modbus gear) never answer. That's
why a home network shows nothing.

## The flow

| # | Step | On the wire |
|---|------|-------------|
| 0 | This PC | Nothing sent. Captures `ipconfig /all` and the Windows Firewall state into the log. |
| 1 | Adapters | Nothing sent. Lists the network adapters and picks which to use (`nic` in the ini). Says whether each target is on an adapter's subnet. |
| 2 | Broadcast | UDP ListIdentity to `255.255.255.255:44818` from each chosen adapter, using the enet-tool's own discovery code. Every EtherNet/IP device on that wire should answer, each after a random delay up to `max_delay_ms`. Repeated `broadcasts` times. |
| 3 | Subnet broadcast | The same request to the subnet's own broadcast address, e.g. `172.24.169.255`. |
| 4 | Direct | ListIdentity to each target's IP, first over UDP, then over TCP (connect to 44818, send, read, close). No broadcast involved. |
| 5 | TCP/IP settings | For each target: TCP connect → `RegisterSession` → CIP `Get_Attribute_Single` reads of the TCP/IP object (IP, mask, gateway, BOOTP/DHCP/static, host name) and the MAC → `UnRegisterSession`. Reads only. |
| — | Report | A table of every device heard from, marking which of the four ways reached it, then a plain-words verdict per target. |

## Reading the verdict

| Broadcast | UDP direct | TCP direct | Meaning |
|---|---|---|---|
| yes | — | — | Discovery works. |
| no | yes | — | The device works, but broadcast replies are being dropped. Most likely Windows Firewall on this PC. |
| no | no | yes | UDP 44818 is blocked between here and the device. |
| no | no | no | Wrong address, no route, a firewall in the path, or not an EtherNet/IP device. |

## Why it can't change anything

It sends only ListIdentity, `RegisterSession`/`UnRegisterSession`, and
`Get_Attribute_Single`. The enet-tool files that hand out addresses or change device
settings (`bootp`, `commission`, `arp`, `raw`) are not compiled in. `build.bat` also
refuses a source that names the settings-changing job or `Set_Attribute`.

## Running it

1. Copy `bin\enetprobe.exe` and `bin\enetprobe.ini` into one folder.
2. Edit the ini: `targets` is the device(s) to also ask directly.
3. Run it. It takes about 15 s. If Windows asks to allow network access, allow it on
   private networks. That prompt is itself a clue, so note it.
4. Bring back `enetprobe-<date>-<time>.log`, which is written next to the exe.

Build: `build.bat release`.
