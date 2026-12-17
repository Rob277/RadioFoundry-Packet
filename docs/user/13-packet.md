<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Rob277 -->

# Packet Terminal and Node

The packet terminal connects the radio to another packet station, so you can type lines and read the reply on the radio screen. With node mode on, the radio also answers callers with a small mailbox.

Packet works at 1200 baud on FM, using the same modem as APRS. The radio can send standard AX.25 or IL2P frames and receives both formats. While packet is on, the radio stays on the packet channel, and APRS does not send or receive. Your stored APRS settings are left alone and come back when packet stops.

Not every radio is built with packet. The [Radio reference](23-radios.md#packet-support) lists which radios build it and what has been checked. Builds without packet do not show **Tools > Packet**.

Packet is new. So far only one radio has been flashed with this fork, and its on-air packet checks are not complete. Treat packet as experimental.

## Before you start

- You need an amateur radio license. Packet is for amateur radio bands only. The radio refuses frequencies outside its bands, and it refuses to transmit on a frequency in the band that is not an amateur band.
- Set your callsign in the packet menu (see [Callsign](#the-packet-menu) below). Packet refuses to start while the callsign is not set or is `N0CALL`. The packet callsign is separate from the radio's name and the APRS callsign.
- Set the packet channel to the frequency the other station uses. The default is 145.100 MHz.
- Put the radio where it can hear the other station. Packet receives while a packet screen is open.

## Opening packet

Press **OK**, **6** (Tools), then **Packet**. A number key opens Packet directly when the build has a free one; the key is shown beside the row. The Packet menu opens.

Packet starts off after every power cycle. To start it, choose **Terminal**, or call a station from **Stations**. The terminal opens and packet takes the radio's modem and moves to the packet channel.

Packet runs only while one of its screens is open. When you leave the packet screens, packet stops and the channel goes back to APRS. A toast says "Packet off", and gives the count of inbox mail when mail is waiting. With **Stay on link** on and a link or a node caller active, leaving the packet screens keeps packet on.

## The packet menu

| Row | Values | Default | What it does |
|---|---|---|---|
| Status | Off, or a summary | | Opens the [packet status page](#the-packet-status-page) |
| Terminal | On, Off | Off | Opens the terminal and starts packet |
| Stations | Count | | Opens the stations heard list, to call or forget a station |
| Inbox | Count | | Opens the mail RF callers left |
| Outbox | Count | | Opens the mail waiting for stations to collect |
| Callsign | Callsign and optional SSID | `N0CALL` | Your station's callsign, for example `N0ABC-7`. Press **OK** to edit it. The base call is up to six letters and digits, and the SSID is 0 to 15. **OK** keeps it, **Back** cancels. An invalid call shows "Not a callsign" |
| Channel | Frequency | 145.100 MHz | The packet channel. Press **OK**, type the digits in MHz including kHz (145100 for 145.100 MHz), then press **OK** to keep it or **Back** to cancel. Changing the channel drops any open link |
| Node mode | On, Off | Off | Answers incoming calls with the node landing page and commands (see [Node mode](#node-mode)) |
| Stay on link | On, Off | Off | On: leaving the packet screens keeps packet on while a link or a node caller is active |
| Format | AX.25, IL2P | AX.25 | The format the terminal, node and KISS TNC send. The radio always receives both formats and answers a caller in the format the caller used. Changing the format drops any open link |
| Beacon | On, Off | Off | Sends the beacon text at the set interval while packet is on |
| Beacon every | 1 to 1440 minutes | 10 min | Minutes between beacons. Press **OK**, type the minutes, then press **OK** to keep or **Back** to cancel |
| Beacon text | Up to 40 characters | `Packet node` | The text of the beacon. Press **OK** to edit it, **OK** to keep or **Back** to cancel |
| Power | As channel, or a level | As channel | The transmit power packet uses |
| TX delay | 100 to 600 ms, steps of 50 ms | 300 ms | The preamble sent before each frame. **OK** steps to the next value |
| Paclen | 32 to 128 bytes, steps of 16 | 128 | The information field of one frame. Longer lines are sent as more than one frame. **OK** steps to the next value |
| Retries | 2 to 15 | 10 | How many times the radio resends an unanswered frame before the link drops. **OK** steps to the next value |
| USB TNC | On, Off | Off | Gives the packet channel and modem to a KISS TNC on the radio's host serial port: USB, or the programming cable on radios without USB (only on builds with a host link) |
| Turn off | | | Stops packet and gives the channel back to APRS. If a frame is queued or on the air, the row reads "Waiting" and packet stops after the frame or after 45 s. Press **OK** again to stop at once. The row is dimmed while packet is off |

Settings changed here take effect at once and are kept across power cycles. Packet and USB TNC always start off at power on.

## The terminal

The terminal is the screen you type into. Its header reads **Terminal**; on the right it shows the other station's callsign, or the state: **Ready**, **Calling**, **Connected**, **Bye** or **Off**. With node mode on and no link up, it shows **Node ready**. While a station is connected to your node, the header reads **Node**.

Below the header, a status line shows the radio's channel, "rx" when the receiver is listening on the packet channel, "Node on" when node mode is on, "USB TNC" when the modem is given to the computer, the format (**AX.25** or **IL2P**), and "Mail" with the inbox count when mail is waiting.

The text area shows 8 lines of 27 characters. The terminal keeps the last 96 lines. **Up** and **Down** scroll through the history; new text returns to the newest line. The hint row reads `OK type  # clear`, and while you are scrolled back it reads `Up/Dn scroll  OK type`.

| Key | Press | Hold |
|---|---|---|
| **OK** | Opens the entry box at the bottom of the screen. In the entry box: sends the line and closes the box | With no link: opens **Stations**. With a link: drops the link |
| **Back** | Goes back one screen; with a link up, asks first. In the entry box: deletes the last character, and closes the box when the text is empty | Returns to Home, leaving the packet screens |
| **#** | Clears the terminal text | Opens the Packet menu |
| **Up**, **Down** | Scrolls the terminal history | Repeats |
| **0** to **9** | In the entry box: types letters as on a phone keypad | |

In the entry box, the hint row reads `Back delete  # ABC/123/abc  OK send` (or `Back del  # mode  OK` where the row is narrow). **#** switches between ABC (upper case), 123 (digits) and abc (lower case). A line can hold up to 40 characters.

### Typed lines

| Line | What it does |
|---|---|
| `C <call>` | Calls a station, for example `C K1ABC-9`. This works while no link is up. It is the same as calling from **Stations** |
| `D` | Drops the current link |
| An empty line | Sends one empty line to the other station, for example to ask a node or bulletin board for its prompt again |
| Any other text | Sends the line to the other station. This works only while a link is up |

While calling or connected, the terminal shows the link's progress: "*** Calling", "*** CONNECTED", "*** Caller connected" for a station at your node, "*** Disconnected", "*** Busy / refused" when the other station refuses the call, and "*** Link timeout" when the other station does not answer.

The radio resends the call until the other station answers or **Retries** runs out. A refusal or a busy station shows "*** Busy / refused" and ends the call. While the link is busy with a previous line that is not acknowledged yet, typing says "Wait for ack". Typing with no link says "Not connected".

### While packet sends

Home keeps the packet channel on screen while frames are going out. Its status line shows **TX PCKT**, Home says **SENDING**, and the red LED lights. A job that also carries an APRS frame shows **TX APRS**. See [The Home screen](06-home-screen.md).

## Stations

**Stations** lists the stations heard, newest first, up to six. A station's row shows how long ago it was heard, or **saved** for a station heard before the radio was last switched off; ages start again at power on. Stations heard include stations whose packets the radio received while packet was on, and stations you called.

| Row or key | What it does |
|---|---|
| `Type a call` (row 0) | Opens the entry box. Type a callsign with an optional SSID, then press **OK** to call it |
| **OK** on a station | Calls that station and opens the terminal |
| Hold **OK** on a station | Forgets the station |
| Hold **#** | Clears the whole stations list |
| **Back** | Returns to the previous screen |

The list is saved and survives a power cycle.

## Node mode

Node mode is off by default. With **Node mode** on and packet on, the radio answers an incoming call from another packet station. If a link is already up, the radio refuses the call.

A caller that connects reads a four-line landing page on the terminal, which is also shown on your screen:

```
*** N0ABC-1 mailbox
Welcome K1ABC-9.
Type HELP for commands.
Type a message. EX sends.
```

Lines from the caller are commands, in any case, with or without a leading `/`:

| Command | What it does |
|---|---|
| `HELP`, `?` | Lists the commands |
| `INFO` | Shows the node info |
| `PORTS`, `PORT` | Shows the two formats (AX.25 and IL2P) and the format the caller reached |
| `MH`, `NODES` | Lists the stations heard, except the caller |
| `MAIL`, `M` | Sends the caller's mail from your outbox |
| `EX` | Finishes the caller's message and disconnects |
| `BYE`, `QUIT` | Sends `*** 73` and disconnects |

Any other line without a leading `/` is part of a message for you. Lines are joined with a space up to 40 characters; the next line after that gets "*** Full. /EX ends it." A leading `/` with an unknown command gets "*** Unknown. Try HELP." An empty message at `EX` gets "*** Nothing sent. 73" and nothing is stored. A message at `EX` is stored in your Inbox and answered with "*** Saved. 73", then the caller is disconnected.

Each line the caller reads is shown on your terminal too, and a saved message appears there as `*** Mail CALL: text`.

## Mailbox

The mailbox has four places, shared by the Inbox and the Outbox. New messages are first in each list. When all four places are full, a new message replaces the oldest message in its own box; if that box has none, it replaces the oldest message in the other box. Mail is saved across power cycles.

**Inbox** holds messages RF callers left through node mode.

- **OK** on a message reads it, with the sender's callsign.
- Hold **OK** deletes it, also from the open message.
- Hold **#** clears the inbox.
- With no mail, the list says "No mail".

When packet starts and inbox mail is waiting, the terminal prints "*** Mail waiting: N" and each waiting message.

**Outbox** holds messages for stations to collect.

- **Write mail** (row 0): press **OK**, type the station's callsign (with an optional SSID), press **OK**, then type the message and press **OK**. The message can hold up to 40 characters. An invalid callsign shows "Not a callsign".
- **OK** on a message reads it, with the station it is for.
- Hold **OK** deletes it.
- Hold **#** clears the outbox.

When that station connects to your node and types `MAIL`, the node sends all of its outbox messages in one page. A message leaves the outbox only after the caller acknowledges the whole page; if the caller leaves or another page replaces the mail page first, the messages stay in the outbox.

## The packet status page

Choose **Status** in the Packet menu, or **OK** on the Status row, to see what the node is doing:

| Line | Shows |
|---|---|
| Packet | On or Off, and how long packet has been on |
| Link | None, or the other station's callsign, with "(node)" when a caller is at your node |
| Node | Node mode On or Off, and the number of inbox messages |
| Heard | The number of stations in the Stations list, and the number of outbox messages |
| Channel | The packet frequency |
| Format | AX.25 or IL2P, and the transmit power |
| Beacon | On with the interval, or Off |
| Text | The beacon text |

**Back** returns to the Packet menu.

## Beacon

With **Beacon** on, the radio sends the beacon text as a packet to `BEACON` on the packet channel, in the chosen format. The first beacon goes out one interval after packet starts, then each interval after that while packet stays on. Set the interval with **Beacon every** and the text with **Beacon text**. With Beacon off, nothing is sent.

## USB TNC

On a radio with a host link, **USB TNC** turns the radio into a KISS TNC for a packet program on a computer. The row keeps the name **USB TNC** on every radio. The computer connects to the radio's host serial port: USB on radios that have it, or the programming cable on radios without USB. The radio sends the computer's frames on the packet channel in the chosen format and passes received frames to the computer.

While USB TNC is on, the on-radio link is dropped, the terminal and node do not send, retry or beacon, and the receiver passes frames to the computer only. The terminal's status line shows "USB TNC". Turn **USB TNC** off to return the host port to APRS and give the modem back to the terminal.

USB TNC is shown only on builds with a host link. Packet stops USB TNC when packet stops, including when you leave the packet screens.

## Leaving and turning off

- **Back** on a packet screen returns to the previous packet screen. With a link up and **Stay on link** off, the first **Back** shows "Link active: Back again to leave"; press **Back** again within 3 seconds to leave the packet screens. Holding **Back** returns to Home (with a link up, it asks first).
- Leaving the packet screens stops packet, unless **Stay on link** is on and a link or a node caller is active. The toast gives the inbox mail count when mail is waiting.
- **Turn off** in the Packet menu stops packet the same way. If a frame is queued or on the air, packet waits for it (up to 45 s) and the row reads "Waiting". Press **OK** again to stop at once.
- Switching the radio off stops packet. Packet is always off at the next power on; your callsign, channel, settings, stations heard and mail are kept.
