# AC500 Card (abb-plc)

A small Windows app for ABB AC500 V3 PLCs. It shows what an SD card would load into the PLC and
what is wrong with it, and finds the PLC on the network. It never writes to the card or the PLC.
Not made by ABB.

![A card with problems](docs/screenshots/card.png)

## Features

- **SD card**: what it loads (program, safety program, firmware, IP addresses), firmware
  versions, missing files, and the PLC's own record of the last load (`SDCARD.RDY`).
- **Network**: finds PROFINET devices by name and the CPU by its address and open ports. With
  Npcap it finds them even when the PC is on another subnet.
- **Copy Report**: everything as text, to paste into a message.

## Status

The card reader is tested on made-up cards only. The PROFINET and ARP code is tested on made-up
frames, not yet on a real PLC.

## Download

Get `ac500-card` from the [releases](https://github.com/RoyalPizza/plc-toolbox/releases). Unzip and
run it; nothing to install.

## Requirements

Windows 10 or 11, 64-bit. [Npcap](https://npcap.com) is optional, for PROFINET discovery. Building
needs Visual Studio with the C++ workload.

## Building

```
git clone --recurse-submodules https://github.com/RoyalPizza/plc-toolbox.git
cd plc-toolbox\abb-plc
build.bat release
```

## Usage

```
bin\ac500-card.exe [card folder] [--page card|network] [--scan]
```

A card in a reader opens by itself. The log is in `%LOCALAPPDATA%\ac500-card`.

## Tests

`bin\ac500-card-tests.exe`, run from this folder.

## Docs

[AC500 notes](docs/ac500.md): display, SD card, safety CPU, ports, and the manual page for each.

## Third-party

[Dear ImGui](https://github.com/ocornut/imgui), MIT.
