# AC500 Card (abb-plc)

A small Windows app for ABB AC500 V3 PLCs. It shows what an SD card would load into the PLC and
what is wrong with it, and finds the PLC on the network. It never writes to the card or the PLC.
Not made by ABB.

![A card with problems](docs/screenshots/card.png)

![The guide, searched for "dials"](docs/screenshots/guide.png)

## Features

- **SD card**: what it loads (program, safety program, firmware, IP addresses), firmware
  versions, missing files, and the PLC's own record of the last load (`SDCARD.RDY`).
- **Files**: every file and folder on the card with what it is for, as far as that is known.
- **Versions**: searches inside the files for version numbers.
- **Network**: finds PROFINET devices by name and the CPU by its address and open ports. With
  Npcap it finds them even when the PC is on another subnet.
- **Guide**: what every dial, light, button and screen message on the panel means, with a search
  box. The same text is in [docs/guide.md](docs/guide.md).
- **Copy Report**: everything as text, to paste into a message.

## Status

The card reader is tested on made-up cards only. The network scan is tested
against a simulator, not yet on a real PLC.

## Download

It is in the folder `ac500-card` of the [latest release](https://github.com/RoyalPizza/plc-toolbox/releases/latest). Unzip and
run it; nothing to install.

## Requirements

Windows 10 or 11, 64-bit. [Npcap](https://npcap.com) is optional, for PROFINET discovery. Building
needs Visual Studio with the C++ workload.

## Building

```
git clone --recurse-submodules https://github.com/RoyalPizza/plc-toolbox.git
cd plc-toolbox\tools\abb-plc
build.bat release
```

## Usage

```
bin\ac500-card.exe [card folder] [--page card|network|guide] [--scan]
```

A card in a reader opens by itself. The log is in `%LOCALAPPDATA%\ac500-card`.

## Tests

`bin\ac500-card-tests.exe`, run from this folder.

`bin\ac500-sim.exe` is a pretend network with PLCs on it, on this PC only. While it runs,
`bin\ac500-card-tests.exe --simulator` checks the whole scan, and `bin\ac500-card.exe --simulator`
shows it.

## Docs

[Panel guide](docs/guide.md): dials, lights, display, SD card, with the manual page for each.

## Third-party

[Dear ImGui](https://github.com/ocornut/imgui), MIT.
