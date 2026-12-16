// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The packet terminal's way into the radio (packet.h). The AFSK modulator, the HDLC framing and the keying are the APRS
// engine's, so this file only borrows them: a frame goes out through aprs_queue_packet_frame() and comes back through
// aprs_rx_frame()'s handoff. Starting the terminal parks APRS on the packet channel with receive on and beacons off.
// The settings (callsign, SSID, channel, node, stay on link, beacon) live in the settings store, in the fields appended for them,
// so they survive a power cycle; a record from before them reads as none and the defaults apply.
#include "config.h"

#if CONFIG_PACKET

#include <string.h>
#include "packet/packet.h"
#include "aprs/aprs.h"
#include "storage/storage.h"
#include "settings/settings.h"
#include "ui/fmt.h"

// The terminal borrows the modem: the stored APRS settings are left alone, so they come back as they were
static bool borrowed;

// The stations heard are kept in the settings store too (settings.h pkt_heard_*), so the connect list survives a power
// cycle. The store's arrays are 6 wide: a change to PKT_HEARD must change them with it
_Static_assert(PKT_HEARD == 6, "settings.h pkt_heard_call is 6 entries wide");
_Static_assert(PKT_HEARD_CALL == 10, "settings.h pkt_heard_call is 10 bytes a call");
static char heard_calls[PKT_HEARD][PKT_HEARD_CALL];	// the list on its way to the store, outside both locks
static uint8_t heard_frames[PKT_HEARD];

// The mailbox is kept there as well (settings.h pkt_mail_*), so a message left over RF is read after a power cycle
_Static_assert(PKT_MAIL == 4, "settings.h pkt_mail_call is 4 entries wide");
_Static_assert(PKT_MAIL_CALL == 10, "settings.h pkt_mail_call is 10 bytes a call");
static char mail_calls[PKT_MAIL][PKT_MAIL_CALL];
static char mail_texts[PKT_MAIL][PKT_MAIL_TEXT + 1];
static uint8_t mail_outs[PKT_MAIL];	// which box each one is in: the outbox shares the four places

// The list as it stands, into the settings store: settings_end saves it a moment later, and only if it changed
static void pkt_radio_heard_store(uint32_t now_ms)
{
	uint8_t n = pkt_heard_export(heard_calls, heard_frames, PKT_HEARD);
	settings_t *s = settings_begin();

	s->pkt_heard_n = n;
	memcpy(s->pkt_heard_call, heard_calls, sizeof s->pkt_heard_call);
	memcpy(s->pkt_heard_frames, heard_frames, sizeof s->pkt_heard_frames);
	settings_end(now_ms);
}

// The mailbox as it stands, into the settings store: settings_end saves it a moment later, and only if it changed
static void pkt_radio_mail_store(uint32_t now_ms)
{
	uint8_t n = pkt_mail_export(mail_calls, mail_texts, mail_outs, PKT_MAIL);
	settings_t *s = settings_begin();

	s->pkt_mail_n = n;
	memcpy(s->pkt_mail_call, mail_calls, sizeof s->pkt_mail_call);
	memcpy(s->pkt_mail_text, mail_texts, sizeof s->pkt_mail_text);
	uint8_t outs = 0;
	for (uint8_t i = 0; i < n; i++) {
		if (mail_outs[i] != 0) {
			outs = (uint8_t)(outs | (1u << i));
		}
	}
	s->pkt_mail_out = outs;
	settings_end(now_ms);
}

// The store's copy, with the defaults for anything a record leaves out
static void cfg_from_settings(const settings_t *s, pkt_cfg_t *c)
{
	pkt_cfg_defaults(c);
	if (s->pkt_freq_hz == 0) {
		return;	// never set: the defaults
	}
	memcpy(c->call, s->pkt_call, PKT_CALL_MAX);
	c->call[PKT_CALL_MAX] = '\0';
	c->ssid = s->pkt_ssid;
	c->freq_hz = s->pkt_freq_hz;
	c->txdelay = s->pkt_txdelay;	// 0 in a record from before them: pkt_cfg_normalize puts the defaults
	c->paclen = s->pkt_paclen;
	c->n2 = s->pkt_n2;
	c->node_on = (s->pkt_flags & SETTINGS_PKT_NODE) != 0;
	c->tnc_on = (s->pkt_flags & SETTINGS_PKT_TNC) != 0;
	c->il2p = (s->pkt_flags & SETTINGS_PKT_IL2P) != 0;
	c->stay_on_link = (s->pkt_flags & SETTINGS_PKT_STAY) != 0;
	c->beacon_on = (s->pkt_flags & SETTINGS_PKT_BEACON) != 0;
	c->power = (uint8_t)((s->pkt_flags & SETTINGS_PKT_POWER_MASK) >> SETTINGS_PKT_POWER_SHIFT);
	c->beacon_min = s->pkt_beacon_min;
	memcpy(c->beacon_text, s->pkt_beacon_text, sizeof c->beacon_text);
	c->beacon_text[PKT_BEACON_TEXT] = '\0';
	if (c->beacon_min == 0 && c->beacon_text[0] == '\0') {
		memcpy(c->beacon_text, PKT_BEACON_DEFAULT, sizeof(PKT_BEACON_DEFAULT));	// record from before the beacon
	}
	pkt_cfg_normalize(c);
	if (!pkt_cfg_valid(c)) {
		pkt_cfg_defaults(c);	// a record with no usable callsign or channel: the defaults
	}
}

// pkt_set_store's: any task may call it, the store holds its own copy and writes it a moment later, and only if it changed
static void pkt_radio_store(const pkt_cfg_t *c, uint32_t now_ms)
{
	settings_t *s = settings_begin();
	memset(s->pkt_call, 0, sizeof s->pkt_call);
	memcpy(s->pkt_call, c->call, PKT_CALL_MAX);
	s->pkt_ssid = c->ssid;
	s->pkt_freq_hz = c->freq_hz;
	s->pkt_txdelay = c->txdelay;
	s->pkt_paclen = c->paclen;
	s->pkt_n2 = c->n2;
	s->pkt_flags = (uint8_t)((c->node_on ? SETTINGS_PKT_NODE : 0) |
				(c->tnc_on ? SETTINGS_PKT_TNC : 0) | (c->il2p ? SETTINGS_PKT_IL2P : 0) |
				(c->stay_on_link ? SETTINGS_PKT_STAY : 0) | (c->beacon_on ? SETTINGS_PKT_BEACON : 0) |
				((c->power & 0x07u) << SETTINGS_PKT_POWER_SHIFT));
	s->pkt_beacon_min = c->beacon_min;
	memset(s->pkt_beacon_text, 0, sizeof s->pkt_beacon_text);
	memcpy(s->pkt_beacon_text, c->beacon_text, sizeof s->pkt_beacon_text);
	settings_end(now_ms);
}

// The first poll: the settings from the store, the stations heard and the mailbox; packet itself always starts off
static void pkt_radio_start(uint32_t now_ms)
{
	pkt_cfg_t c;
	// The store's own copy, not a copy on this task's stack: the record is over half a kilobyte and the start-up task's
	// stack is the tightest one (the stack check said so). Nothing is changed here, so settings_end saves nothing
	settings_t *s = settings_begin();
	cfg_from_settings(s, &c);
	// The stations heard before the last power cycle: the connect list starts with them (copied out, since the store's
	// copy is not ours after settings_end)
	uint8_t heard_n = s->pkt_heard_n <= PKT_HEARD ? s->pkt_heard_n : (uint8_t)PKT_HEARD;
	memcpy(heard_calls, s->pkt_heard_call, sizeof heard_calls);
	memcpy(heard_frames, s->pkt_heard_frames, sizeof heard_frames);
	// And the mailbox: a message left before the last power cycle
	uint8_t mail_n = s->pkt_mail_n <= PKT_MAIL ? s->pkt_mail_n : (uint8_t)PKT_MAIL;
	memcpy(mail_calls, s->pkt_mail_call, sizeof mail_calls);
	memcpy(mail_texts, s->pkt_mail_text, sizeof mail_texts);
	// And which of them are mail for a station, still to send
	for (uint8_t i = 0; i < PKT_MAIL; i++) {
		mail_outs[i] = (uint8_t)((s->pkt_mail_out >> i) & 1u);
	}
	settings_end(now_ms);
	pkt_init();
	pkt_set_lock(storage_lock, storage_unlock);
	pkt_set_store(pkt_radio_store);	// the engine keeps them; this file is where they reach the settings store
	pkt_set_config(&c, now_ms);
	pkt_heard_import(heard_calls, heard_frames, heard_n);
	pkt_mail_import(mail_calls, mail_texts, mail_outs, mail_n);
	// Packet is always off after a power cycle: APRS keeps the channel and the operator turns packet on
	if (c.tnc_on) {
		// The modem did not start, so the saved state must not say it did: the row shows the live state, and a saved
		// "on" with the modem off would make the first press of that row turn it on instead of off
		c.tnc_on = false;
		pkt_set_config(&c, now_ms);
	}

}

// Borrow the APRS engine: its modem on the packet channel — that frequency passed on its own, that bandwidth, receive
// on, no beacons. Nothing is stored and the APRS frequency is not rewritten: a connect never leaves APRS set to the
// packet channel
void pkt_radio_apply(const pkt_cfg_t *c, uint32_t now_ms)
{
	aprs_cfg_t a;
	aprs_get_cfg(&a);
	a.narrow = false;		// 25 kHz: a 1200 baud packet channel
	a.rx_on = true;
	a.tx_on = false;
	a.txdelay = c->txdelay;
	a.power = c->power;
	aprs_borrow_rf(&a, c->freq_hz, now_ms);
	borrowed = true;
}

// The terminal lets the modem go: the APRS settings come back from the settings store, so this holds after a power
// cycle too (the terminal may have taken the channel at power on)
void pkt_radio_stop(uint32_t now_ms)
{
	if (!borrowed) {
		return;
	}
	borrowed = false;
	aprs_release_rf(now_ms);
}

// Whether the modem's receiver is running on the packet channel (aprs_rx_listening): the terminal says so on its status
// line, where a receiver that is not on the channel shows itself
bool pkt_rx_listening(void)
{
	return aprs_rx_listening();
}

// A frame is queued or on the air: leaving packet waits for it before it gives the channel back
bool pkt_radio_busy(void)
{
#if CONFIG_APRS_AFSK
	aprs_view_t v;
	aprs_get_view(&v);
	return v.rf_active || aprs_rf_queued() || pkt_out_pending();
#else
	return false;
#endif
}

// While a call goes unanswered the terminal writes what the receiver sees, once every 5 s: listening or not, the largest
// sample since it started (0 = no audio at all), good frames, FCS errors and the starts the board refused. A connect can
// only work if the answer to a SABM is demodulated, and this is the one place the radio can show it
static void rx_diag(uint32_t now_ms)
{
	static uint32_t said_ms;
	pkt_status_t st;
	pkt_get_status(&st);
	if (!st.enabled || st.state != 1 || now_ms - said_ms < 5000u) {
		return;
	}
	said_ms = now_ms;
	char line[PKT_SCREEN_COLS + 1];
	sbuf_t b;
	sb_init(&b, line, sizeof line);
#if CONFIG_APRS_RX
	aprs_rx_stats_t rs;
	aprs_rx_stats(&rs);
	uint32_t ksamples, tonal, top_hz, second_hz, hi, mark, space, run_max, runs_full, dt_ms, len_ms;
	pkt_rx_census(&ksamples, &tonal, &top_hz, &second_hz, &hi, &mark, &space, &run_max, &runs_full, &dt_ms,
		       &len_ms);
	(void)run_max;
	(void)runs_full;
	(void)second_hz;
	(void)hi;
	(void)tonal;
	(void)mark;
	(void)space;
	sb_str(&b, aprs_rx_listening() ? "RX" : "no RX");
	sb_str(&b, " pk ");
	sb_u32(&b, rs.peak, 1);
	sb_str(&b, " au ");
	sb_u32(&b, ksamples, 1);	// thousands of samples heard (8 a second is all of it)
	sb_str(&b, " x ");
	sb_u32(&b, rs.fcs_errors, 1);
#else
	sb_str(&b, "RX not built");
#endif
	pkt_screen_note(line);
#if CONFIG_APRS_RX
	// Its own line: tonal pieces (evenly spaced sign changes) at any frequency, and on each of Bell 202's two tones
	char line2[PKT_SCREEN_COLS + 1];
	sbuf_t b2;
	sb_init(&b2, line2, sizeof line2);
	sb_str(&b2, "dt ");
	sb_u32(&b2, dt_ms, 1);	// ms from the receiver coming back to the first tone
	sb_str(&b2, " len ");
	sb_u32(&b2, len_ms, 1);	// ms of the longest tone burst: a whole frame is 100 or more
	sb_str(&b2, " f ");
	sb_u32(&b2, top_hz, 1);
	pkt_screen_note(line2);
#endif
}

// Every radio poll, after aprs_tick: hand one assembled frame to the engine and run the link timers. Never called from
// the engine's own receive path
void pkt_radio_poll(uint32_t now_ms)
{
	static bool started;
	if (!started) {
		pkt_radio_start(now_ms);
		started = true;
	}
	// The receiver stops for each transmission: one returning is the moment the node's answer can arrive
	static bool was_listening;
	bool listening = pkt_rx_listening();
	if (listening && !was_listening) {
		pkt_rx_listen_started(now_ms);
	}
	was_listening = listening;
	const uint8_t *frame;
	size_t n;
	bool il2p;
	if (pkt_out_take(&frame, &n, &il2p)) {
		bool ok = il2p ? aprs_queue_packet_frame_il2p(frame, n) : aprs_queue_packet_frame(frame, n);
		if (!ok) {
			pkt_out_retry(frame, n, il2p);
		}
	}
	pkt_tick(now_ms);
	rx_diag(now_ms);
	// A station heard, forgotten or the list cleared: the settings store keeps the list as it is now
	static uint32_t heard_saved;
	uint32_t heard_seq = pkt_heard_seq();
	if (heard_seq != heard_saved) {
		heard_saved = heard_seq;
		pkt_radio_heard_store(now_ms);
	}
	// A message left in the mailbox: the same, one save per change
	static uint32_t mail_saved;
	uint32_t mail_seq = pkt_mail_seq();
	if (mail_seq != mail_saved) {
		mail_saved = mail_seq;
		pkt_radio_mail_store(now_ms);
	}
}

#endif
