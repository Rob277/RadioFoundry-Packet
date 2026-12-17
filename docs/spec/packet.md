<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 Rob277 -->

# Packet terminal and node

The on-radio packet terminal, its node mode and its mailbox. They are built with `CONFIG_PACKET` on a radio with
`CONFIG_APRS`, `CONFIG_APRS_AFSK`, `CONFIG_APRS_RX` and FM (`docs/build-config.md`), and they use the APRS engine's AFSK modem without changing the stored
APRS settings. The operator's callsign, SSID, channel, power, TX delay, paclen, retries, node mode, stay-on-link,
beacon, stations heard and mail live in the settings store (`core/settings`, `pkt_*` fields).

Sources (read for the formats only; no implementation was used as a source, `CLEANROOM.md`):

- AX.25 Link Access Protocol for Amateur Packet Radio, version 2.2 (TAPR, 1998): connected-mode link layer, SABM,
  UA, DISC, DM, I and S frames, modulo-8 sequence numbers, window, T1 and N2.
- IL2P (Reed-Solomon protected AX.25 payload): header, payload, check symbols and the sync word, as implemented in
  `core/packet/il2p*.c`.
- Bell 202: 1200 baud, mark 1200 Hz, space 2200 Hz, NRZI, shared with APRS (`docs/spec/aprs.md`).

## 1. When packet is on

Packet is always off after a power cycle. The operator turns it on with Terminal in the Packet menu or by calling a
station. Turning it on checks the callsign, takes the APRS engine's modem for the packet channel, turns receive on,
beacons off and applies the packet power and TX delay. The APRS frequency, region and stored settings stay as they
were, and giving the channel back restores them. While packet has the modem, APRS does not transmit or process APRS
frames; APRS settings changed meanwhile are stored and take effect when the channel returns.

Packet runs only while a packet screen is visible. Leaving the packet screens turns it off and shows a toast; when
inbox mail is waiting, the toast gives its count. With Stay on link enabled and a link or node caller active, leaving
keeps packet on. Turn off waits for frames already queued or on the air (up to 45 s) before it gives the channel back;
a second press stops at once. The USB TNC uses the same channel and is turned off when packet stops; while it is on,
the on-radio link is dropped and the terminal and node do not send, retry or beacon until it is turned off.

## 2. Link engine

One link serves either the operator's own session or a node caller. Every link uses connected-mode AX.25 with a
modulo-8 send and receive sequence, window k = 2, T1 = 4000 ms, N2 from the settings (default 10; the engine accepts
1 to 15, the Packet menu steps 2 to 15) and the configured paclen (the engine accepts 16 to 128 bytes, the Packet menu
steps 32 to 128 in 16-byte steps). The operator's callsign must not be `N0CALL`; invalid records fall back to the defaults.

- Calling sends SABM with P/F set and retries it on T1 until UA or DM arrives. A timeout shows `*** Link timeout`.
- An incoming SABM for a free link with Node mode on is accepted with UA (P/F) and starts the landing page. Without
  Node mode, or while the link is busy with another station, it is answered with DM.
- A repeated SABM on an existing link is answered with UA again. On a node link the link state resets and the landing
  page starts again, so a lost UA or first page does not leave the caller without the page. A repeated SABM on the
  operator's link resets its sequence state.
- I frames carry PID `F0`. Incoming I frames in sequence are acknowledged with RR; duplicate or out-of-sequence frames
  get an RR with the current receive sequence. S frames with P set get an RR/F response. Receiving frames with a
  higher N(R) releases sent frames from the retransmit list. T1 resends unacknowledged I frames.
- An incoming frame that is not for this station's packet call is left to APRS. Connected-mode frames addressed to
  this station are consumed here; UI frames are left to APRS, but the station is still added to the stations heard
  list when packet is on.
- Disconnecting sends DISC and waits for UA; a caller's DISC is answered with UA. `pkt_disconnect` while calling
  drops the call locally. Frames still queued for a torn-down link (timeout, identity or format change, disconnect) are
  dropped. I frames arriving while calling or releasing are ignored; a node command that starts the release (`EX`,
  `BYE`) queues its answer and DISC with no RR after DISC. When the TX window is full, the answer waits for an ACK
  before it and DISC go out; the outbox message leaves the box only after the caller ACKs the whole mail page.

### Typed lines

A line is stored as typed plus its CR, then sent as frames while the window has room; the rest waits for an
acknowledgement (`tx_pump`). An empty line is one frame carrying only CR. A line whose last frame is full
(paclen = 128) sends its CR in the following frame instead of dropping it. A line is refused (false, with no partial
line sent) when the link is not connected, the window is full, another line is still going, or the text is longer
than 128 bytes. The UI entry is 40 characters, so normal typing fits one or two frames. The terminal screen holds 96
rows of 27 characters: 8 are visible, Up/Down scroll through history, and new text returns to the newest row.

## 3. Node

Node mode answers a caller with a four-line landing page (node callsign and `mailbox`, welcome with the caller's
call, `Type HELP for commands.`, `Type a message. EX sends.`). The operator's terminal shows the same lines.

Lines from the caller are commands, case-insensitive with an optional leading `/`:

| Command | Effect |
|---|---|
| `HELP`, `?` | command list |
| `INFO` | node state and pointers to `PORTS` and `HELP` |
| `PORTS`, `PORT` | both formats (AX.25 and IL2P) and the format the caller reached |
| `MH`, `NODES` | stations heard, excluding the caller |
| `MAIL`, `M` | the caller's outbox mail |
| `EX`, `BYE`, `QUIT` | `EX` finishes the message and disconnects; `BYE`/`QUIT` sends `*** 73` and disconnects |

Any other line without a leading slash is message text. Lines are joined with a space up to 40 characters; more text
gets `*** Full. /EX ends it.` A leading slash with an unknown command gets `*** Unknown. Try HELP.` An empty message
at `EX` gets `*** Nothing sent. 73`; otherwise the message is stored in the inbox with the caller's call and `EX`
answers `*** Saved. 73` before DISC.

Page output goes out as frames within the window; each line is shown on the operator's screen as well. Replacing a
page before its mail is sent leaves the mail in the outbox.

## 4. Mailbox, outbox and stations heard

The mailbox has four entries shared by the inbox (mail RF callers left) and the outbox (mail for a station). Entries
are newest first; when full, a new entry replaces the oldest entry of the same box, else the oldest entry. Both boxes
are saved in the settings store across power cycles, so mail survives a restart. A caller's message is one line of up
to 40 characters. The outbox is filled from the Packet menu (station call, then text, then OK). When that station
connects and types `MAIL`, its outbox entries are sent in a page; they are removed from the outbox only after the page
has gone out. If the caller leaves or another page replaces the mail page first, the entries stay.

The Station list keeps up to six calls with their frame counts, newest first, and survives power cycles (ages restart
at power on). Each new station or change of order updates the settings save counter; frames from the station already
at the top update its count and age in place without forcing a settings save. Forgetting a station, clearing the list
or hearing a new one saves it.

The mail read page deletes the entry it showed by its call and text, not by its list index, so mail arriving,
being delivered or being cleared while a page is open cannot make the page delete another entry.

## 5. On-air formats

The operator's format setting selects AX.25 or IL2P for the terminal, the node's outgoing frames and TNC sends. The
receiver always runs both: the AX.25 HDLC decoder and four IL2P receivers (two demodulator paths, each normal and
inverted). A node caller that arrives as IL2P is answered as IL2P; an AX.25 caller is answered as AX.25. When packet
is off the IL2P receivers do not run. Copies of an IL2P frame delivered by more than one receiver within 400 ms are
dropped. The host and the KISS TNC always exchange AX.25 frames; the air format is chosen at transmit time.

## 6. Screens

Tools > Packet (key 7 on a trimmed build with fewer tools; otherwise the next free key, or no key when 1-9 are filled) opens the Packet menu: Status, Terminal, Stations, Inbox, Outbox, Callsign, Channel, Node mode, Stay on
link, Format, Beacon, Beacon every, Beacon text, Power, TX delay, Paclen, Retries, USB TNC (with a host link: USB or
the programming cable) and Turn off. Status opens the Packet status page. Terminal opens the text screen, Stations the connect list, Inbox and Outbox
their lists; OK
reads a message or calls a station, hold OK forgets or deletes, hold # clears a list, and Back leaves a screen (a
first Back with a link active asks again unless Stay on link is on).

The terminal has a status line (channel, receiver running, Node on, USB TNC, format and inbox mail count), the text
area and a hint row. OK opens a one-line entry box at the bottom; OK sends the line and closes the box; Back deletes
the last character and closes the box when empty; # changes the keypad mode (`# mode`). Long OK with no link opens
the Stations list; long OK with a link drops it. Long # opens the Packet menu. # clears the screen when the entry box
is closed. The hint row shows `OK type  # clear` normally and `Up/Dn scroll  OK type` while scrolled back.

While the terminal's frames are on the air, Home keeps the selected channel on screen. Its status pill says
"TX PCKT" and its activity says "SENDING", without elapsed or remaining TX time, as for APRS ([aprs.md](aprs.md)
section 6). The pill says "TX PCKT" only when every frame in the job is a packet terminal frame, AX.25 or IL2P; a
job that also carries an APRS frame says "TX APRS". The ordinary status and activity return when the job ends or is
aborted.

## 7. Receive diagnostics and debug link

While packet is on, blocks of received audio from the APRS receive path are also given to the terminal's receive
census (`pkt_rx_audio`). While a call is unanswered the terminal writes a diagnostic line every 5 s with receiver
state, peak sample, thousands of samples heard, FCS errors, time from receiver return to the first tone, longest tone
burst and its frequency. The last 2048 samples of received audio are kept in `rx_rec` for the debug link (`pkt.rec_addr`,
`pkt.rec_pos`), paused for 15 s after a tone burst; IL2P receiver counters, syncs, drops and last dropped bytes are
also on the debug link. With packet off the audio path and the IL2P bit receivers do no work for packet.

## 8. Tests

- `tests/host/packetTest.c`: the link state machine, window and retransmits, duplicate SABM, full-field CR and pending
  line, stations heard import/export and save counter, node page and commands, mailbox/outbox delivery, and deletion by
  call and text.
- `tests/host/il2pLoopTest.c`: IL2P encode and decode through the AFSK modulator and demodulator, including a
  128-byte frame.
- `tests/host/aprsRadioTest.c`: the radio core's APRS modem borrowing and receive path used by packet.
