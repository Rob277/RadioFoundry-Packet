# RadioFoundry-Packet

A fork of [RadioFoundry](https://github.com/radiofoundry/radiofoundry) with a built-in packet node and terminal for
supported handheld and mobile radios.

**Based on [RadioFoundry](https://github.com/radiofoundry/radiofoundry), MIT licensed.**
This is a personal fork by Rob277. It is not an official RadioFoundry release, and the RadioFoundry maintainers do not
support it. All upstream work is by The RadioFoundry Authors ([AUTHORS](AUTHORS), [CONTRIBUTORS](CONTRIBUTORS)).

## What this fork adds

- **Packet terminal**: connect to another station, type lines, read the reply, and scroll through the history on the
  radio screen.
- **Node mode**: accept incoming connections and answer simple commands (`HELP`, `INFO`, `PORTS`, `MH`, `MAIL`,
  `EX`). Messages left by callers go to the inbox. Outbox mail is delivered when the station connects and asks for it.
- **AX.25 and IL2P**: connected-mode AX.25 with a selectable over-the-air format. The radio receives both formats
  and answers each caller in the format it used.
- **Stations heard**: a connect list of the stations heard with their frame counts, kept across power cycles.
- **Beacon**: the node can send a text beacon at a set interval.
- **USB KISS TNC option**: the packet channel can be given to a computer over the USB host link instead of the
  on-radio terminal. The radio does not send, retry or beacon while the TNC is on.
- **`TX PCKT` status pill**: while the packet terminal sends, Home shows `TX PCKT` and `SENDING`. APRS sends on FM
  still show `TX APRS`.

Packet uses the APRS engine's AFSK modem without changing the stored APRS settings. The feature is built with
`CONFIG_PACKET`, which turns on where `CONFIG_APRS`, `CONFIG_APRS_AFSK` and FM are on. It shares the ACK/beacon
machinery of APRS on FM.

## Status

- Built and flashed on a Baofeng DM-32UV.
- Host tests pass for the packet engine, the IL2P loop, the radio core and the UI flows (including the `TX PCKT`
  pill).
- On the air: packet frames were transmitted from the DM-32UV during connect attempts. The `TX APRS` pill was seen
  on the radio. The `TX PCKT` pill is covered by host tests, but a radio screenshot of it has not been captured yet.
- The packet terminal has no user manual page yet. Its behavior is described in [docs/spec/packet.md](docs/spec/packet.md)
  and the user-visible parts in [the APRS page](docs/user/13-aprs.md) and
  [the Home screen page](docs/user/06-home-screen.md).

## Building and installing

You need make, Python 3.11 or later, and `arm-none-eabi-gcc` (STM32F405 radios) or a `csky-elf` GCC (HR_C7000
radios).

```
tools/boards.py list        # the board ids
make BOARD=dm32             # one board's image; there is no default board
make -C tests/host          # host tests
tools/ci.sh                 # everything a pull request must pass
```

Toolchains, make targets and each radio's flashing route: [building](docs/dev/building.md). This fork has no hosted
installer. The web installer and web flasher on radiofoundry.org install official RadioFoundry images, not this
fork's build.

This repository ships no compiled firmware image and no AMBE codec. DMR voice needs the proprietary AMBE+2 vocoder
from the radio's own stock firmware ([the codec](docs/dev/codec.md)). Without a codec, DMR voice is off and FM
(including APRS and the packet terminal) still runs.

## Documentation

| | |
|---|---|
| [Packet spec](docs/spec/packet.md) | The fork's packet terminal, node, mailbox, stations heard, screens and on-air formats |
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
