// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The on-radio packet terminal and node (docs/spec/packet.md): connected-mode AX.25 or IL2P over the radio's AFSK modem,
// a text screen the operator talks to, and an optional node that answers a connect with a landing page and commands
// (HELP, INFO, PORTS, MH, MAIL, EX, BYE), a mailbox for callers and an outbox for stations. The operator reads and
// writes mail on the packet screens, and the terminal shows the node's traffic.
#ifndef RFOUNDRY_PACKET_H
#define RFOUNDRY_PACKET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "aprs/ax25.h"

#define PKT_CALL_MAX		6	// callsign characters without the SSID
#define PKT_CALL_DEFAULT	"N0CALL"
#define PKT_SSID_DEFAULT	0
#define PKT_FREQ_DEFAULT	145100000u
#define PKT_TXDELAY		30	// the default preamble before a frame, 10 ms units (300 ms)

#define PKT_LINKS		1	// the operator's session or a node caller's link
#define PKT_HEARD		6	// stations kept for the connect list, newest first
#define PKT_HEARD_CALL		10	// "N0CALL-15" and its NUL: the settings store's field is this wide (settings.h pkt_heard_call)
#define PKT_MAIL		4	// messages kept for the operator, newest first
#define PKT_MAIL_CALL		10	// "N0CALL-15" and its NUL: the settings store's field is this wide (settings.h pkt_mail_call)
#define PKT_MAIL_TEXT		40	// characters of one message: about a row and a half of the terminal's screen
#define PKT_BEACON_TEXT		40	// characters of the node's ID beacon
#define PKT_BEACON_DEFAULT	"Packet node"	// what a beacon says until the operator sets it

#define PKT_INFO_MAX		128	// information field of one I frame; a longer line is sent as more than one
#define PKT_WINDOW		2	// k: unacknowledged I frames allowed (small, for RAM)
#define PKT_N2			10	// retries before the link is dropped
#define PKT_T1_MS		4000	// retransmit timer

#define PKT_SCREEN_COLS		27	// the terminal screen, as the UI shows it: 27 columns of the 8-pixel font fit a 240-pixel panel
						// beside the 10-pixel margin (28, 30 and 32 ran past it and cut the last character of a line)
#define PKT_SCREEN_ROWS		8	// what the terminal shows at once
#define PKT_SCREEN_HIST		96	// rows kept: a long answer (a BBS's whole help list, a message) is read by scrolling back through
						// them. 88 rows past the 8 on screen: 2592 bytes of RAM. The node's BBS help list is longer
						// than 48 rows: at that size its first lines were already gone
#define PKT_SCREEN_BYTES	(PKT_SCREEN_COLS * PKT_SCREEN_HIST)

// The operator's settings, kept in the settings store (settings.h SETTINGS_PKT_*)
typedef struct {
	char call[PKT_CALL_MAX + 1];	// base callsign, upper case, NUL terminated
	uint8_t ssid;			// 0..15
	uint32_t freq_hz;		// the packet channel
	uint8_t power;			// RF power: 0 = the radio's current level, n = the board's level n - 1
	uint8_t txdelay;		// preamble before a frame, 10 ms units, 10..60 (100..600 ms)
	uint8_t paclen;			// information field of one I frame, 16..PKT_INFO_MAX
	uint8_t n2;			// retries before the link is dropped, 1..15
	bool node_on;			// answer incoming connects with a node prompt
	bool tnc_on;			// the USB port is a KISS modem and the station there has the air (packet_tnc.c)
	bool il2p;			// the on-air format: IL2P instead of AX.25 (packet_il2p.c), for the terminal, the node and the TNC
	bool stay_on_link;		// keep packet on after its screens close while a link is up
	bool beacon_on;			// send the node's ID beacon
	uint16_t beacon_min;		// minutes between beacons, 1..1440
	char beacon_text[PKT_BEACON_TEXT + 1];	// what the beacon says, NUL terminated
} pkt_cfg_t;

// What the screen shows about the link
typedef struct {
	bool enabled;			// the terminal owns the channel
	uint8_t state;			// 0 idle, 1 calling, 2 connected, 3 releasing
	char peer[AX25_CALL_LEN + 4];	// "N0CALL-7", "" when none
	bool node_active;		// a station is connected to us as a node caller
	uint32_t uptime_ms;		// how long packet has been on, 0 when off
	uint32_t rx_frames, tx_frames, connects, retries;
} pkt_status_t;

// A station in the connect list: one we called, or one that called us (newest first)
typedef struct {
	char call[AX25_CALL_LEN + 4];	// "N0CALL-1", "" when none
	uint16_t frames;		// frames taken from it
	uint32_t age_ms;		// since its last frame
	bool saved;			// from the settings store, not heard since this power cycle: its age is not known
} pkt_heard_t;

// The stations heard, for the connect list (core/ui/ui_packet.c). 0: none left; the list keeps the newest PKT_HEARD
uint8_t pkt_heard_count(void);
bool pkt_heard_get(uint8_t i, pkt_heard_t *out, uint32_t now_ms);
void pkt_heard_forget(const char *call);	// one station, by its text as pkt_heard_get gives it
void pkt_heard_clear(void);
// The list for the settings store, and back: the calls and their frame counts, newest first. The age is not kept (a
// power cycle ends it). export returns how many entries it wrote, at most max
uint8_t pkt_heard_export(char calls[][PKT_HEARD_CALL], uint8_t *frames, uint8_t max);
void pkt_heard_import(const char calls[][PKT_HEARD_CALL], const uint8_t *frames, uint8_t n);
// Changes whenever the list does, so the radio poll saves it once per change
uint32_t pkt_heard_seq(void);

// A message in the node's mailbox (newest first)
typedef struct {
	char call[AX25_CALL_LEN + 4];	// "N0CALL-1": the caller, or the station an outbox message is for
	char text[PKT_MAIL_TEXT + 1];	// what it says, one line
	bool out;			// false: the inbox (an RF caller left it), true: the outbox
} pkt_msg_t;

// The mailbox: the node keeps PKT_MAIL messages in all, the inbox and the outbox together (the RAM for two boxes is
// not there). The operator reads them on the terminal screen, in the Inbox or in the Outbox
uint8_t pkt_mail_count(void);	// the inbox
bool pkt_mail_get(uint8_t i, pkt_msg_t *out);
void pkt_mail_forget(uint8_t i);	// one inbox message, by its place in the list
// One message in either box, by its call and text: the list moves while a read page is open, so the page deletes by
// what it showed, not by an index that may now be another message
bool pkt_mail_forget_match(bool out, const char *call, const char *text);
void pkt_mail_clear(void);		// the inbox
// For the settings store, and back: the calls, the texts and which box each one is in, newest first, so a message
// survives a power cycle
uint8_t pkt_mail_export(char calls[][PKT_MAIL_CALL], char texts[][PKT_MAIL_TEXT + 1], uint8_t *outs, uint8_t max);
void pkt_mail_import(const char calls[][PKT_MAIL_CALL], const char texts[][PKT_MAIL_TEXT + 1], const uint8_t *outs,
		     uint8_t n);
// Changes whenever the mailbox does, so the radio poll saves it once per change
uint32_t pkt_mail_seq(void);

// The outbox: mail for a station, handed over when that station connects to the node (newest first). The operator writes
// it in the Packet menu's Outbox, and the node forgets a message once the caller has read it. When the box is full the
// oldest message of the same kind goes
uint8_t pkt_outbox_count(void);
bool pkt_outbox_get(uint8_t i, pkt_msg_t *out);
void pkt_outbox_put(const char *call, const char *text);
void pkt_outbox_forget(uint8_t i);
void pkt_outbox_clear(void);

void pkt_cfg_defaults(pkt_cfg_t *c);
// Upper-case the callsign, terminate the strings, clamp the numbers
void pkt_cfg_normalize(pkt_cfg_t *c);
// 1..6 letters/digits, SSID 0..15, a non-zero frequency
bool pkt_cfg_valid(const pkt_cfg_t *c);

// Call once at start-up, before anything else here
void pkt_init(void);
// Set the settings; now_ms is for the settings store, which keeps them across a power cycle (packet_radio.c)
void pkt_set_config(const pkt_cfg_t *c, uint32_t now_ms);
void pkt_get_config(pkt_cfg_t *out);
// The terminal takes the channel and answers. false: the configuration is not valid
bool pkt_set_enabled(bool on);
bool pkt_enabled(void);
// Stop new beacons, retries and frames while Turn off waits for the queue to drain
void pkt_set_stopping(bool on);
void pkt_set_lock(void (*lock)(void), void (*unlock)(void));
// Where the settings are kept across a power cycle (packet_radio.c gives it at start-up). Without it they live in RAM
void pkt_set_store(void (*fn)(const pkt_cfg_t *c, uint32_t now_ms));

// A block of received audio (the APRS engine's, aprs_ax25.c aprs_rx_audio): how much of it is on Bell 202's two tones.
// The terminal shows the counts while a call goes unanswered: tones there mean the far station is heard, none mean the
// audio is noise, and no amount of AX.25 work opens a link that is never received
void pkt_rx_audio(const int16_t *s, size_t n);
// The receive audio kept in RAM for the debug link: the buffer (written round) and how many samples have gone into it,
// so a computer can read the recording and decode it itself
void pkt_rx_rec(const int16_t **buf, uint32_t *pos);
// What the receive audio census saw since the last call, then it starts again: samples (thousands), tonal pieces
// (evenly spaced sign changes: a signal, at any frequency), the frequency most of them were at, those above 900 Hz, and
// those on each Bell 202 tone
void pkt_rx_census(uint32_t *ksamples, uint32_t *tonal, uint32_t *top_hz, uint32_t *second_hz, uint32_t *hi,
		   uint32_t *mark, uint32_t *space, uint32_t *run_max, uint32_t *runs_full, uint32_t *dt_ms,
		   uint32_t *len_ms);
void pkt_rx_listen_started(uint32_t now_ms);	// the receiver came back on the channel after a transmission

// One received AX.25 frame (no FCS). True when it was a connected-mode frame for us and the terminal consumed it;
// false leaves it to APRS (UI frames, other destinations)
bool pkt_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// Timers and the screen. Call from the radio poll
void pkt_tick(uint32_t now_ms);

// --- The USB modem (packet_tnc.c) ---
// The radio as a KISS modem on the USB port: a frame from the host goes out as it is and every received frame goes back,
// so a BBS or a node can run on the phone. The station there has the air: the on-radio terminal hears nothing while it
// is on. The terminal's channel must be taken first (pkt_radio_apply)
void pkt_tnc_set(bool on);
bool pkt_tnc_on(void);
uint32_t pkt_tnc_lost(void);	// frames dropped for a host that was not reading
// Counters for the debug link: frames from the host, frames handed to the modem, frames refused
void pkt_tnc_stats(uint32_t *in, uint32_t *tx, uint32_t *drop);
// One received frame: true when the host took it (the radio task, from the engine's receive path)
bool pkt_tnc_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms);

// --- IL2P (packet_il2p.c) ---
// The station's frames go out as IL2P instead of AX.25: the same tones, with a preamble, a sync word, a scrambler and
// Reed-Solomon check symbols. The host, the terminal and the node keep speaking AX.25; only the air changes
bool pkt_il2p(void);
// Set when the configuration changes (pkt_set_config), which also clears any half-received packet
void pkt_il2p_set(bool enable);
// One bit decision from the demodulator (0: the audio as received, 1: high passed), fed to the receivers
void pkt_il2p_rx_bit(uint8_t path, bool mark);
// Counters for the debug link: frames handed to the engine, sync words matched (all four receivers), packets dropped
void pkt_il2p_stats(uint32_t *frames, uint32_t *syncs, uint32_t *drops);
// The bytes of the packet dropped last (NULL before any): what a station that is heard but never decoded sent
const uint8_t *pkt_il2p_last(size_t *n);
// Why that packet was dropped (1 header, 2 fields, 3 length, 4 body) and the bytes collected by then
void pkt_il2p_last_info(uint8_t *reason, uint16_t *have);

// --- The operator's side (UI task) ---
// Connect to a station or a node from the operator's own call
bool pkt_connect(const char *call, uint32_t now_ms);
void pkt_disconnect(uint32_t now_ms);
// Send one typed line (a CR is appended). False: not connected, the window is full, or the line before is still going
bool pkt_send_line(const char *s, size_t n, uint32_t now_ms);
// The screen as text: PKT_SCREEN_ROWS lines of PKT_SCREEN_COLS characters, wrapped, NUL terminated at max. The lines are
// the newest ones, or the ones a scroll left in view
size_t pkt_screen(char *out, size_t max);
// Scroll the view through the screen's history: positive goes back from the newest line. New text, a clear or a new
// session puts the view back on the newest line
void pkt_screen_scroll(int8_t lines);
// How many lines the view is back from the newest, 0: the newest (the UI says so while it is scrolled)
uint8_t pkt_screen_view(void);
// Changes whenever the screen's text does, so a screen drawn once need not be redrawn until it moves
uint32_t pkt_screen_seq(void);
void pkt_screen_clear(void);
// A line in the terminal's text (packet_radio.c's receive diagnostic: the screen is where the radio can say it)
void pkt_screen_note(const char *s);
void pkt_get_status(pkt_status_t *out);

// --- The radio task ---
// A frame is waiting in the packet send queue (not yet handed to the modem)
bool pkt_out_pending(void);
// One assembled frame waiting for the APRS engine (aprs_queue_packet_frame). Call from the radio poll, never from the
// engine's receive path: the engine's lock is held there. il2p says which on-air format the frame needs
bool pkt_out_take(const uint8_t **frame, size_t *n, bool *il2p);
// It did not reach the engine this time (its queue was full): keep it at the front for the next poll. Dropped when its
// link was torn down and the ring cleared meanwhile
void pkt_out_retry(const uint8_t *frame, size_t n, bool il2p);
// The receive path says which format the frame came in: the node answers a caller in the same one
void pkt_rx_format(bool il2p);

// The channel the terminal holds while it is on, 0 when it is off. The radio keeps its receiver there (radio_sm.c parks
// it): a radio with one receiver cannot listen on two, and a terminal that returns to the operator's channel after every
// frame never hears the answer to one
bool pkt_channel_hz(uint32_t *hz);
// The AFSK receiver is running: the terminal's status line says so, so a channel the radio is not on shows itself
bool pkt_rx_listening(void);
// A frame is queued or on the air: leaving packet waits for it before it gives the channel back
bool pkt_radio_busy(void);

// packet_radio.c: park the APRS engine on the packet channel, and give the channel back (stop)
void pkt_radio_apply(const pkt_cfg_t *c, uint32_t now_ms);
void pkt_radio_stop(uint32_t now_ms);
// Every radio poll, after aprs_tick: the store's settings are read once here (the first poll), then one frame goes out
void pkt_radio_poll(uint32_t now_ms);
#endif
