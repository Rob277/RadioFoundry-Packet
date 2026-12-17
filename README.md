# RadioFoundry-Packet

A fork of [RadioFoundry](https://github.com/radiofoundry/radiofoundry) with a built-in packet node and terminal for
supported handheld and mobile radios. Packet is built in on nine radios and has been flashed and tried on the Baofeng
DM-32UV only; see [Packet support](#packet-support).

**Based on [RadioFoundry](https://github.com/radiofoundry/radiofoundry), MIT licensed.**
This is a personal fork by Rob277. It is not an official RadioFoundry release, and the RadioFoundry maintainers do not
support it. All upstream work is by The RadioFoundry Authors ([AUTHORS](AUTHORS), [CONTRIBUTORS](CONTRIBUTORS)).

## What this fork adds

- **Packet terminal**: connect to another station, type lines, read the reply, and scroll through the history on the
  radio screen.
- **Node mode**: accept incoming connections and answer simple commands (`HELP`, `INFO`, `PORTS`, `MH`, `MAIL`,
  `EX`, `BYE`, `QUIT`). Messages left by callers go to the inbox. Outbox mail is delivered when the station connects and asks for it.
- **AX.25 and IL2P**: connected-mode AX.25 with a selectable over-the-air format. The radio receives both formats
  and answers each caller in the format it used.
- **Stations heard**: a connect list of the stations heard, kept across power cycles.
- **Beacon**: the node can send a text beacon at a set interval.
- **USB TNC option**: the menu row called **USB TNC** gives the packet channel to a computer over the radio's host
  port (USB, or the programming cable on radios without USB) instead of the on-radio terminal. The radio does not
  send, retry or beacon while the TNC is on.
- **`TX PCKT` status pill**: while the packet terminal sends, Home shows `TX PCKT` and `SENDING`. APRS sends on FM
  still show `TX APRS`.

Packet uses the APRS engine's AFSK modem without changing the stored APRS settings. The feature is built with
`CONFIG_PACKET`, which turns on where `CONFIG_APRS`, `CONFIG_APRS_AFSK`, `CONFIG_APRS_RX` and FM are on. It shares
the ACK/beacon machinery of APRS on FM.

## Radios and status

<!-- generated: tools/boards.py docs radios; edit boards/*/board.toml [status] and docs/spec/radios.md -->
| Radio | Builds | Host tests | On the radio | Support |
|---|:---:|:---:|:---:|---|
| [Baofeng DM-32UV](docs/testing/dm32-bringup.md) | ● | ● | ● | FM and DMR voice both ways, CTCSS/DCS, APRS both ways, GPS data, the hotspot and each split duplex half work on air. The packet terminal and node are built and host tested. Open: FM deviation at 12.5 kHz, an outdoor GPS fix and full packet on-air checks. |
| [Baofeng DM-1701](docs/spec/hardware-dm1701.md), Retevis RT84 | ● | ● | ● | FM, DMR voice and data, text messages, alerts, emergency, scan, the hotspot, single frequency repeating, each split duplex half and the USB network services work on air. Open: standalone SFR and a two-radio split duplex pair. |
| [Baofeng DM-1801 Pro](docs/testing/dm1801pro-bringup.md), DM-1801 | ● | ● | ● | FM with CTCSS/DCS, DMR voice with the radio's own codec, DMR data and text, the hotspot, single frequency repeating, the PPP network services and each split duplex half work on air. Open: VHF transmit and VOX. |
| [Radioddity DB25-D PRO](docs/spec/hardware-db25d.md), Kydera CDR-300UV (mobile) | ● | ● | ● | FM and DMR voice both ways, the hotspot, the DMR VFO, the PPP network services, cable programming and settings storage work on the radio. The older FD6818 batches run the same image, untested on a radio. Open: the Retevis RT73. |
| [TYT MD-380](docs/testing/md380-bringup.md), MD-390, Retevis RT3 | ● | ● | ● | FM with CTCSS both ways, DMR voice and SMS in simplex and through a repeater or hotspot on either slot, and codeplug and ID database programming work on a UHF radio. Open: DCS, the tone deviation and the untested VHF image. |
| [TYT MD-UV380](docs/testing/mduv380-bringup.md), MD-UV390, Retevis RT3S, MD-UV390 Plus 10 W | ● | ● | ● | Built on the UV380 family code, with the MD-UV380's keys, display, power tables and GPS. Run on radios by community testers. |
| [TYT MD-9600](docs/spec/hardware-md9600.md), Retevis RT90 (mobile) | ● | ● | ● | One image serves every board revision. On a V1-V3 radio, FM and DMR on both bands, DMR voice and data, text messages, roaming, scan, dual watch, APRS, the hotspot, each split duplex half and the USB network services work on air, with every power level measured on both bands. V4A/V5 boards are detected; on older boards the radio asks for the revision once. Open: V4 boards have not run on a radio, one V4A/V5 report has DMR transmit dropping out (#750), and SFR loses inbound voice frames. |
| Radioddity GD-88, Kydera DR-880UV | ● | ● | ◐ | Analog FM, DMR voice and data, P25 Phase 1+2 and NXDN voice, dual watch on the second receiver, transmit, saved settings and the host link work on the radio. Open: a wattmeter check of the power levels. |
| AnyTone AT-D578UV, AT-D578UV PRO, AT-D578UV PLUS (mobile) | ● | ● | ◐ | FM, DMR voice, text messages and positions, P25 and NXDN voice, dual watch, GPS and the flash stub work on the GD32F303 radios. Open: air band AM on a radio with the KTMicro receiver. The AT32 radios take the d578uva beta build. |
| [Retevis RT10](docs/spec/hardware-rt10.md) | ● | ● | ● | Boots from the boot ROM with the host link, stub entry, the watchdog and the crash log. FM receive with CTCSS/DCS decode, FM transmit, DMR transmit and receive with the radio's own codec, P25 (conventional, and trunked transmit) and NXDN at 4800 bit/s on stored channels, and APRS transmit work on the radio. |
| [Baofeng DM-36](docs/spec/hardware-dm36.md), DM36UV, DM36PRO, DM36 PLUS, DM36Ultra, MD36UV, AT36D, GT36D | ● | ● | ◐ | Boot and debug link verified over the programming cable. Two-way FM and DMR voice checks are pending on this build. |
| AnyTone AT-D878UV, AT-D878UV Plus, AT-D878UVII Plus, AT-D868UV v2b (96 KB RAM) | ◐ | ◐ | ◐ | In progress ([#391](https://github.com/radiofoundry/radiofoundry/pull/391)). FM, DMR, GPS, APRS, display, keys, settings, codeplug, USB programming and beeps work on the AT-D878UV; AT-D868UV v2b is untested. Open: Bluetooth. |
| Radioddity GD-77 / GD-77S, TYT MD-760, Baofeng DM-1801 v1 / DM-860, RD-5R | ◐ | ◐ | ◐ | In progress ([#111](https://github.com/radiofoundry/radiofoundry/pull/111)). 128x64 UI, keys, power, FM receive and DMR data work. Open: transmit, codec and update path on a radio (newer DM-1801 and DR-1801 are different hardware). |
| TYT MD-2017 / Retevis RT82 | ◐ | ◐ | ○ | In progress ([#297](https://github.com/radiofoundry/radiofoundry/pull/297)). Builds on the UV380 family with the MD-2017's pins, keys, navigation ring and second AT1846S; second receiver rests. Open: every function on air. |
| AnyTone AT-D890UV, BTECH DA-7X2 / DA-7X2 PRO, BridgeCom Maverick / Maverick Pro | ○ | ○ | ○ | In progress ([#700](https://github.com/radiofoundry/radiofoundry/pull/700)). DA-7X2 (#639) and Maverick (#871) are the same radio. |
| AnyTone AT-D168UV / AT-D168UV PRO, Radioddity GD-168 / GD-168 PRO | ○ | ○ | ○ | In progress ([#439](https://github.com/radiofoundry/radiofoundry/pull/439)). GD-168 (#743) is the same radio. |
| Radioddity DB40-D, Kydera CDR-700UV (mobile) | ○ | ○ | ○ | Planned. Hardware needed. Dual HR_C7000-class SoCs (A and B); follows the GD-88 port. |
| AnyTone AT-D868UV (64 KB RAM) | ○ | ○ | ○ | Planned. Follows the AT-D878UV port; needs a build that fits 64 KB RAM. |
| BTECH DMR-6X2 / DMR-6X2 PRO, Alinco DJ-MD5, Radioddity GD-AT10G | ○ | ○ | ○ | Planned. Follows the AT-D878UV port. |
<!-- end generated -->

## Packet support

Packet is built in the default image on the DM-32UV, DM-1701, DM-1801 Pro, DB25-D PRO, MD-UV380, MD-9600, GD-88,
RT10 and DM-36. It is not built on the MD-380 or the AT-D578UV.

Only the DM-32UV has been flashed with this fork. On the air, packet frames were sent during connect attempts. A
complete two-way link, node session, mailbox delivery, IL2P contact and host TNC session are not recorded yet.
Treat packet as experimental on every other radio. The [Radio reference](docs/user/23-radios.md#packet-support) lists
each radio.

## Status

- Built and flashed on a Baofeng DM-32UV. No other radio has been flashed with this fork.
- Host tests pass for the packet engine, the IL2P loop, the radio core and the UI flows (including the `TX PCKT`
  pill).
- On the air: packet frames were transmitted from the DM-32UV during connect attempts. The `TX APRS` pill was seen
  on the radio. The `TX PCKT` pill is covered by host tests, but a radio screenshot of it has not been captured yet.
  A complete two-way link, node session, mailbox delivery, IL2P contact and host TNC session are not recorded yet.
- The packet feature is new. Treat it as experimental until the on-air checks are complete.
- The user manual describes the packet terminal, node, mailbox, stations list, beacon and host TNC in
  [the packet page](docs/user/13-packet.md). The behavior is in [docs/spec/packet.md](docs/spec/packet.md).

## Building and installing

This fork has no hosted installer and no releases with compiled images. Do not use the web installer or web flasher
on [radiofoundry.org](https://radiofoundry.org): it writes official RadioFoundry, which has no Packet menu, and it
will replace this fork on a radio that already runs it.

Clone the fork with its submodules:

```
git clone https://github.com/Rob277/RadioFoundry-Packet.git
cd RadioFoundry-Packet
git submodule update --init
tools/boards.py list        # the board ids
```

You need make, Python 3.11 or later, and the compiler for your board:

- STM32F405 radios: `arm-none-eabi-gcc` (`tools/install-arm-toolchain.sh` installs the pinned release).
- HR_C7000 radios such as the DM-32UV: `csky-elf-gcc`. Build the toolchain once with
  `tools/build-csky-toolchain.sh`, or use the Docker image with
  `tools/docker/csky-toolchain/run.sh make BOARD=<board>`.

Build the image. For the DM-32UV:

```
make BOARD=dm32
```

To include DMR voice in the image, put the radio's stock firmware file in `codecs/` before the build. For the
DM-32UV that is `DM32.01.01.049.bin`. The build then writes `build/dm32/rfoundry_dm32_codec.bin`. Without the codec
file it writes `build/dm32/rfoundry_dm32.bin`: FM, APRS and the packet terminal work, but DMR voice shows "No codec:
voice off" ([the codec](docs/dev/codec.md)).

Flash the DM-32UV through its update mode over the programming cable:

1. Turn the radio off and connect the cable.
2. Hold **PTT** and **SK1** (the side key just below PTT) and turn the radio on. The green LED lights. Release both
   keys.
3. On the computer, install `pyserial` if needed, check the cable with `python3 tools/serial_loader.py --list-ports`,
   then write the image:

```
python3 tools/serial_loader.py --model dm32 build/dm32/rfoundry_dm32_codec.bin
```

Use `build/dm32/rfoundry_dm32.bin` if you did not merge the codec. The loader prints a plan; `--dry-run` checks
the image and cable without writing. To go back to stock, flash Baofeng's `DM32.01.01.049.bin` with
`python3 tools/serial_loader.py --stock DM32.01.01.049.bin`; back up the codeplug first
([Moving from stock DM-32UV](docs/user/19-moving-from-stock-dm32.md)).

Other boards use the build and flash route in [building](docs/dev/building.md) and their section in the
[Radio reference](docs/user/23-radios.md). Packet has not been tried on those boards yet.

Run the host checks with `make -C tests/host`; `tools/ci.sh` runs everything a pull request must pass. This
repository ships no compiled firmware image and no AMBE codec. DMR voice needs the proprietary AMBE+2 vocoder from
the radio's own stock firmware ([the codec](docs/dev/codec.md)). Without a codec, DMR voice is off and FM (including
APRS and the packet terminal) still runs.

## Documentation

| | |
|---|---|
| [Packet spec](docs/spec/packet.md) | The fork's packet terminal, node, mailbox, stations heard, screens and on-air formats |
| [Packet page](docs/user/13-packet.md) | The packet terminal, node, mailbox, stations list, beacon and USB TNC in the user manual |
| [User manual](docs/user/README.md) | Installing, keys and screens, FM, DMR, messages, APRS, settings, troubleshooting |
| [Developer docs](docs/dev/README.md) | Architecture, building, adding a radio, testing, the debug link, codec, contributing |
| [Specs](docs/spec/README.md), [UX](docs/ux/), [Testing](docs/testing/README.md) | Behavior, hardware and protocols; UI design; test procedures |
| [Upstream project](https://github.com/radiofoundry/radiofoundry) | Issues, pull requests and releases for the base project |

## Clean room and licensing

RadioFoundry-Packet is [MIT licensed](LICENSE), like the RadioFoundry project it is based on. Keep `LICENSE`,
`AUTHORS` and `CONTRIBUTORS` with every copy. Upstream file headers keep their RadioFoundry copyright line; the fork's
changes are
Copyright (c) 2026 Rob277.

The project follows the clean-room rules of the upstream project ([CLEANROOM.md](docs/CLEANROOM.md)): code is written
from public standards, datasheets and prose specs, never from another firmware's source. The AMBE codec, stock
firmware images, bootloader keys, flash dumps and audio recordings are never committed.

## Acknowledgements

Thanks to The RadioFoundry Authors and maintainers for building and documenting RadioFoundry, and to the community
work the upstream project builds on. None of that code is in RadioFoundry (see above), but the reverse engineering
and documentation behind it made the upstream project possible. The upstream project thanks:

- Travis Goodspeed KK4VCZ and the md380tools contributors, for the first open work on the MD-380 family.
- Warren Merkel KD4Z, for md380tools-vm and for support of the open DMR software development community.
- Roger Clark VK3KYY, Kai Ludwig DG4KLU, Daniel Caujolle-Bert F1RMB and the OpenGD77 contributors, for open
  firmware on the GD-77, MD-UV380, DM-1701, MD-9600 and others.
- The OpenRTX team, for their hardware documentation.
- The OpenDM32 project, for its DM-32UV research.
- Jonathan Naylor G4KLX and the MMDVM and MMDVMHost contributors, for open hotspots and repeaters.
- Cort Buffington N0MJS and the HBlink contributors, for open DMR networking.
- Hannes Matuschek DM3MAT and the qdmr contributors, for qdmr, which RadioFoundry radios work with.

And to the author of mbelib, whose ISC-licensed decoder the full-rate voice decoder's dequantizer is ported from.

## Layout

The layout is the upstream one, with the packet code added:

| Path | What |
|---|---|
| `core/packet/` | Packet engine, AX.25 link layer, IL2P codec and receivers, node commands, mailbox, station list |
| `core/aprs/` | APRS engine, AFSK modem and the shared RF transmit job |
| `core/ui/` | Radio UI, including the Packet menu and screens (`ui_packet.c`) |
| `core/radio/`, `core/dmr/`, `core/ui/`, `core/settings/` | Radio state machine, DMR stack, UI, settings store |
| `hal/`, `drivers/`, `platform/`, `boards/` | Interfaces, chip drivers, per-SoC startup and per-radio board layers |
| `tools/`, `tests/` | Flashing, debug link client, CI tools; host tests and hardware tests |
| `docs/` | User manual, developer docs, specs (`docs/spec/packet.md`), UX and testing |

The full upstream documentation starts at [docs/README.md](docs/README.md). See [FORKING.md](FORKING.md) for the
upstream license notes for forks.
