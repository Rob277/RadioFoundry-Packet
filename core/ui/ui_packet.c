// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// Tools > Packet: the packet screens (core/packet). The Packet menu (long #) reaches the others:
//
//   Terminal  the text screen you type into ("C <call>" connects, "D" drops the link, any other line goes out). The
//             line is typed in a box at the bottom of the terminal, so the terminal never leaves the screen. A
//             caller that connects to this station as a node reads the node's landing page on this same screen: it is
//             the terminal, not a separate one, and the title says "Node" while a caller is in
//   Stations  the stations heard, newest first: OK calls one, "Type a call" calls another, hold OK forgets one,
//             hold # clears the list
//   Inbox     the mail RF callers left: OK reads one, hold OK deletes it, hold # clears the box
//   Outbox    the mail for a station: the node sends it when that station calls in. Row 0 writes a new one (the call,
//             then the text); OK reads one, hold OK deletes it, hold # clears the box
//   Menu      terminal on/off, stations, inbox, outbox, callsign, channel, node, TX delay, paclen, retries, power on
//
// Opening the terminal gives it the channel: the APRS engine keeps the modem and moves to the packet frequency. Leaving
// the packet screens gives the channel back to APRS, so packet never runs behind the main screen.
#include "config.h"

#if CONFIG_PACKET

#include <string.h>
#include "ui_nav.h"
#include "board.h"
#include "packet/packet.h"
#include "radio/radio.h"
#include "fmt.h"
#include "i18n.h"

char ui_packet_text[UI_PKT_TEXT_MAX + 1u];

// What the entry in front of the operator takes: a line for the link, this station's callsign, a station to call, or
// the two parts of a message for the outbox
enum { ENTRY_LINE, ENTRY_MY_CALL, ENTRY_PEER, ENTRY_MAIL_TO, ENTRY_MAIL_TEXT, ENTRY_BEACON_TEXT };
static uint8_t entry_kind;
#define PKT_OFF_WAIT_MS 45000u	// longer than two RF retry waits (3 tries, 15 s each)
static bool off_pending;		// Turn off asked while a frame was queued or on the air
static uint32_t off_wait_ms;	// when the wait started, for the timeout
static char mail_to[AX25_CALL_LEN + 4];	// the station a new outbox message is for, while its text is typed

static const char *state_word(const pkt_status_t *s)
{
	if (!s->enabled) {
		return TR(VALUE_OFF, "Off");
	}
	switch (s->state) {
	case 1: return TR(PKT_STATE_CALLING, "Calling");
	case 2: return TR(PKT_STATE_CONNECTED, "Connected");
	case 3: return TR(PKT_STATE_RELEASING, "Bye");
	default: return TR(PKT_STATE_READY, "Ready");
	}
}

// Give the terminal the channel. The switch build's node answers a connect with its landing page and mailbox
bool ui_packet_enable(void)
{
	pkt_cfg_t c;
	pkt_get_config(&c);
	if (!pkt_cfg_valid(&c)) {
		ui_toast(TR(PKT_TOAST_NEED_CALL, "Set the callsign first"));
		return false;
	}
	off_pending = false;	// opening the terminal cancels an earlier Turn off that was waiting
	off_wait_ms = 0;
	pkt_set_stopping(false);
	if (pkt_enabled()) {
		return true;
	}
	pkt_set_config(&c, ui_st.now_ms);
	if (!pkt_set_enabled(true)) {
		return false;
	}
	pkt_radio_apply(&c, ui_st.now_ms);
	return true;
}

// The channel goes back to APRS
void ui_packet_off(void)
{
	off_pending = false;
	off_wait_ms = 0;
	pkt_set_stopping(false);
	if (!pkt_enabled()) {
		return;
	}
	if (pkt_tnc_on()) {
		pkt_cfg_t c;
		pkt_get_config(&c);
		c.tnc_on = false;	// with the channel gone, the phone's station has no modem either
		pkt_set_config(&c, ui_st.now_ms);
		pkt_tnc_set(false);
	}
	pkt_set_enabled(false);
	pkt_radio_stop(ui_st.now_ms);
	static char off_toast[40];
	uint8_t mail = pkt_mail_count();
	if (mail != 0) {
		sbuf_t b;
		sb_init(&b, off_toast, sizeof off_toast);
		sb_str(&b, TR(PKT_TOAST_OFF_MAIL, "Packet off, mail "));
		sb_u32(&b, mail, 1);
		ui_toast(off_toast);
	} else {
		ui_toast(TR(PKT_TOAST_OFF, "Packet off"));
	}
}

// The callsign with its SSID ("N0CALL-1"), as the settings row and the entry show it
static void call_text(const pkt_cfg_t *c, char *out, size_t max)
{
	sbuf_t b;
	sb_init(&b, out, max);
	sb_str(&b, c->call);
	if (c->ssid != 0) {
		sb_chr(&b, '-');
		sb_u32(&b, c->ssid, 1);
	}
}

static void entry_begin(uint8_t kind)
{
	entry_kind = kind;
	ui_packet_text[0] = '\0';
	if (kind == ENTRY_MY_CALL || kind == ENTRY_BEACON_TEXT) {
		pkt_cfg_t c;
		pkt_get_config(&c);
		if (kind == ENTRY_MY_CALL)
			call_text(&c, ui_packet_text, sizeof ui_packet_text);
		else
			str_copy(ui_packet_text, sizeof ui_packet_text, c.beacon_text);
	}
	if (kind == ENTRY_LINE) {
		ui_packet_text_inline_open();	// the terminal's bottom text box: never leaves SCR_PACKET
	} else {
		ui_packet_text_open();		// callsign, peer, mail and beacon text stay full-screen
	}
}

static void set_call(const char *t)
{
	pkt_cfg_t c;
	ax25_addr_t a;
	bool valid = ax25_addr_parse(t, strlen(t), &a);
	if (valid) {
		pkt_get_config(&c);
		memset(c.call, 0, sizeof c.call);
		memcpy(c.call, a.call, sizeof c.call);
		c.ssid = a.ssid;
		valid = pkt_cfg_valid(&c);
	}
	if (!valid) {
		ui_toast(TR(PKT_TOAST_BAD_CALL, "Not a callsign"));
		return;
	}
	pkt_set_config(&c, ui_st.now_ms);
	if (pkt_enabled()) {
		pkt_radio_apply(&c, ui_st.now_ms);
	}
	ui_toast(TR(PKT_TOAST_CALL_SET, "Call set"));
}

// Call a station: the terminal takes the channel first, then the link, and the terminal shows it
static void connect_to(const char *call)
{
	if (!ui_packet_enable()) {
		return;
	}
	if (!pkt_connect(call, ui_st.now_ms)) {
		ui_toast(TR(PKT_TOAST_CANT_CALL, "Can't connect now"));
		return;
	}
	if (ui_frame()->scr != SCR_PACKET) {
		ui_push(SCR_PACKET, 0);
	}
	ui_dirty();
}

// The line typed in the entry (ui_menus.c)
void ui_packet_text_kept(void)
{
	char *t = ui_packet_text;
	while (*t == ' ') {
		t++;
	}
	size_t n = strlen(t);
	while (n != 0 && t[n - 1u] == ' ') {
		t[--n] = '\0';
	}
	uint8_t kind = entry_kind;
	entry_kind = ENTRY_LINE;
	if (kind == ENTRY_MY_CALL) {
		if (n != 0) {
			set_call(t);
		}
		return;
	}
	if (kind == ENTRY_PEER) {
		if (n != 0) {
			connect_to(t);
		}
		return;
	}
	if (kind == ENTRY_MAIL_TO) {
		// The station the mail is for, in the form the node uses for a caller (CALL or CALL-SSID): then the message
		ax25_addr_t a;
		if (n != 0 && ax25_addr_parse(t, n, &a)) {
			ax25_addr_format(&a, false, mail_to);
			entry_begin(ENTRY_MAIL_TEXT);
		} else if (n != 0) {
			ui_toast(TR(PKT_TOAST_BAD_CALL, "Not a callsign"));
		}
		return;
	}
	if (kind == ENTRY_MAIL_TEXT) {
		if (n != 0 && mail_to[0] != '\0') {
			pkt_outbox_put(mail_to, t);
			ui_toast(TR(PKT_TOAST_MAIL_KEPT, "Mail kept"));
			ui_dirty();
		}
		return;
	}
	if (kind == ENTRY_BEACON_TEXT) {
		pkt_cfg_t c;
		pkt_get_config(&c);
		str_copy(c.beacon_text, sizeof c.beacon_text, t);
		pkt_set_config(&c, ui_st.now_ms);
		ui_toast(TR(PKT_TOAST_BEACON_TEXT, "Beacon text set"));
		ui_dirty();
		return;
	}
	pkt_status_t st;
	pkt_get_status(&st);
	if (n == 0) {
		// An empty line still sends its CR: a node or a BBS shows its prompt again with it
		if (st.state == 2) {
			pkt_send_line("", 0, ui_st.now_ms);
		}
		ui_dirty();
		return;
	}
	// "C <call>" is this terminal's own connect, and only while it has no link: with a caller on it, a line is text
	// for that caller
	if (st.state == 0 && (t[0] == 'C' || t[0] == 'c') && (t[1] == ' ' || t[1] == '\0')) {
		const char *call = t + 1;
		while (*call == ' ') {
			call++;
		}
		if (*call == '\0') {
			ui_toast(TR(PKT_TOAST_CANT_CALL, "Can't connect now"));
		} else {
			connect_to(call);
		}
		return;
	}
	if ((t[0] == 'D' || t[0] == 'd') && t[1] == '\0') {
		pkt_disconnect(ui_st.now_ms);
		ui_dirty();
		return;
	}
	if (!pkt_send_line(t, n, ui_st.now_ms)) {
		ui_toast(st.state == 2 ? TR(PKT_TOAST_LINK_BUSY, "Wait for ack") :
			TR(PKT_TOAST_NOT_CONNECTED, "Not connected"));
	}
	ui_dirty();
}

// --- The terminal (SCR_PACKET) ---

// One scratch buffer for the screens that format text to draw: the terminal's rows and the mail page are never drawn at
// the same time, so they share it (it also keeps the mail page's text out of the mailbox's RAM)
static char ui_buf[PKT_SCREEN_ROWS * (PKT_SCREEN_COLS + 1u) + 1u];

static void packet_draw(void)
{
	char *text = ui_buf;	// the rows drawn, not the whole history
	pkt_status_t s;
	pkt_cfg_t c;
	pkt_get_status(&s);
	pkt_get_config(&c);
	pkt_screen(text, sizeof ui_buf);
	gfx_clear(ui_col.bg);
	const char *prefix = TR(PKT_TITLE_TERM, "Terminal");
	const char *name = s.peer[0] != '\0' ? s.peer : state_word(&s);
	if (s.node_active) {
		prefix = TR(PKT_TITLE_NODE, "Node");	// a caller reads the node prompt on this same screen
	} else if (s.peer[0] == '\0' && s.enabled && c.node_on) {
		name = TR(PKT_STATE_NODE, "Node ready");
	}
	int top = ui_draw_top(ui_view(), &ui_st, prefix, name) + 2;
	const font_t *f = ui_layout.tiny;
	// The channel the terminal sits on, and whether the node answers here: one line, so the screen says what it is
	char status[PKT_SCREEN_COLS + 1u];
	sbuf_t b;
	sb_init(&b, status, sizeof status);
	uint32_t on_hz = ui_view()->ch.rx_hz;
	sb_freq(&b, on_hz != 0 ? on_hz : c.freq_hz);	// the radio's channel, not just the setting
	if (pkt_rx_listening()) {
		sb_str(&b, TR(PKT_STATUS_RX, " rx"));	// the modem hears here: without it no answer ever arrives
	}
	if (c.node_on) {
		sb_str(&b, TR(PKT_STATUS_NODE_ON, " Node on"));
	}
	if (pkt_tnc_on()) {
		sb_str(&b, TR(PKT_STATUS_TNC, " USB TNC"));	// the phone's station has the air, not this screen
	}
	sb_str(&b, c.il2p ? " IL2P" : " AX.25");
	if (c.node_on && pkt_mail_count() != 0) {
		sb_str(&b, TR(PKT_STATUS_MAIL, " Mail "));
		sb_u32(&b, pkt_mail_count(), 1);
	}
	gfx_text(f, 0, top, status, ui_col.dim);
	int rows = (ui_layout.hint_y - (top + f->h)) / f->h;
	if (rows > PKT_SCREEN_ROWS) {
		rows = PKT_SCREEN_ROWS;
	}
	if (rows < 0) {
		rows = 0;
	}
	char line[PKT_SCREEN_COLS + 1u];
	for (int r = 0; r < rows; r++) {
		const char *src = text + (size_t)(PKT_SCREEN_ROWS - rows + r) * (PKT_SCREEN_COLS + 1u);
		memcpy(line, src, PKT_SCREEN_COLS);
		line[PKT_SCREEN_COLS] = '\0';
		gfx_text(f, 0, top + f->h + r * f->h, line, ui_col.fg);
	}
	bool inline_entry = ui_packet_text_inline_active();
	if (inline_entry) {
		// The line being typed sits in a box at the bottom of the terminal, above the hint row
		int bw = gfx_width();
		int pad = gfx_height() >= 200 ? 2 : 1;
		int bh = ui_layout.small->h + 2 * pad;
		int by = ui_layout.hint_y - bh;
		if (by < top) {
			by = top;
		}
		if (gfx_bpp() == 1) {
			gfx_fill(0, by, bw, bh, ui_col.fg);
		} else {
			gfx_fill(0, by, bw, bh, ui_col.hint_bg);
			gfx_rect(0, by, bw, bh, ui_col.focus);
		}
		static char box[UI_PKT_TEXT_MAX + 2u];
		const char *val = ui_packet_text;
		int cols = (bw - 4) / ui_layout.small->w;
		if (cols < 1) {
			cols = 1;
		}
		size_t n = strlen(val);
		size_t start = n + 1u > (size_t)cols ? n + 1u - (size_t)cols : 0;
		size_t k = 0;
		for (size_t i = start; i < n && k < sizeof box - 2u; i++) {
			box[k++] = val[i];
		}
		box[k++] = '_';
		box[k] = '\0';
		gfx_text(ui_layout.small, 2, by + pad, box, gfx_bpp() == 1 ? ui_col.bg : ui_col.fg);
	}
	// A scrolled-back view says how to get out of it: the hint is the only line that can
	if (inline_entry) {
		ui_draw_bottom(&ui_st, TR(TEXT_HINT_SEND, TEXT_ALT_OPEN "Back delete  # ABC/123/abc  OK send"
			TEXT_ALT_NEXT "Back del  # mode  OK" TEXT_ALT_CLOSE));
	} else {
		ui_draw_bottom(&ui_st, pkt_screen_view() != 0 ? TR(PKT_HINT_SCROLL, "Up/Dn scroll  OK type") :
				 TR(PKT_HINT, "OK type  # clear"));
	}
	ui_draw_banner(&ui_st);
}

static bool packet_key(const input_event_t *ev)
{
	if (ui_packet_text_inline_active()) {
		(void)ui_packet_text_inline_key(ev);	// the text box has every key while it is open
		return true;
	}
	int8_t nav = ev->action == ACT_NAV_UP ? 1 : ev->action == ACT_NAV_DOWN ? -1 : 0;
	if (nav != 0 && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT || ev->gesture == GESTURE_LONG)) {
		pkt_screen_scroll(nav);	// an answer longer than the screen (a BBS's help, a message) is read by scrolling
		ui_dirty();
		return true;
	}
	bool press = ev->gesture == GESTURE_PRESS;
	bool hold = ev->gesture == GESTURE_LONG;
	if (!press && !hold) {
		return false;
	}
	if (ev->action == ACT_BACK) {
		return false;
	}
	pkt_status_t s;
	pkt_get_status(&s);
	if (ev->action == ACT_SELECT) {
		if (hold) {
			if (s.state != 0) {
				pkt_disconnect(ui_st.now_ms);	// a link up: long OK drops it
			} else {
				ui_push(SCR_PACKET_HEARD, 0);	// nothing up: the stations, to call one
			}
			ui_dirty();
			return true;
		}
		entry_begin(ENTRY_LINE);
		return true;
	}
	if (ev->action == ACT_CONTEXT) {
		if (hold) {
			ui_push(SCR_PACKET_CFG, 0);	// the Packet menu
		} else {
			pkt_screen_clear();
			ui_dirty();
		}
		return true;
	}
	return false;
}

// --- Stations: the connect list (SCR_PACKET_HEARD) ---

static uint16_t heard_rows(void)
{
	return (uint16_t)pkt_heard_count() + 1u;	// row 0 calls a station typed in
}

static void heard_item(uint16_t i, ui_item_t *it)
{
	pkt_heard_t h;
	if (i == 0) {
		str_copy(it->label, sizeof it->label, TR(PKT_ROW_TYPE_CALL, "Type a call"));
		return;
	}
	if (!pkt_heard_get((uint8_t)(i - 1u), &h, ui_st.now_ms)) {
		return;
	}
	str_copy(it->label, sizeof it->label, h.call);
	if (h.saved) {
		str_copy(it->value, sizeof it->value, TR(PKT_VALUE_SAVED, "saved"));	// heard before the last power cycle
	} else {
		ui_sb_age(it->value, sizeof it->value, h.age_ms);
	}
}

static void heard_select(uint16_t i, bool hold)
{
	pkt_heard_t h;
	if (i == 0) {
		entry_begin(ENTRY_PEER);
		return;
	}
	if (!pkt_heard_get((uint8_t)(i - 1u), &h, ui_st.now_ms)) {
		return;
	}
	if (hold) {
		pkt_heard_forget(h.call);
		ui_toast(TR(PKT_TOAST_FORGOT, "Removed"));
		ui_dirty();
		return;
	}
	connect_to(h.call);
}

static bool heard_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_LONG || ev->action != ACT_CONTEXT) {
		return false;
	}
	pkt_heard_clear();
	ui_toast(TR(PKT_TOAST_LIST_CLEARED, "Stations cleared"));
	ui_dirty();
	return true;
}

const ui_scr_def_t ui_packet_heard_screen = {
	.name = "packet-heard", .flags = SF_LIST | SF_FIELD, .prefix = TRN(PKT_HEARD_TITLE, "Stations"),
	.hint = TRN(PKT_HEARD_HINT, "OK call  Hold OK del  Back"),
	.count = heard_rows, .item = heard_item, .select = heard_select, .key = heard_key,
};

// --- The mailbox: the inbox (what RF callers left) and the outbox (mail for a station) ---

// "From W4RSW-7, 2m ago" style is the terminal's; here the page says who wrote it or who it is for, then the message
static void mail_read_show(bool out, const char *call, const char *text)
{
	sbuf_t b;
	sb_init(&b, ui_buf, sizeof ui_buf);	// the message the page shows, in the shared scratch buffer
	sb_str(&b, out ? TR(MSG_BODY_TO, "To ") : TR(MSG_BODY_FROM, "From "));
	sb_str(&b, call);
	sb_chr(&b, '\n');
	sb_str(&b, text);
}

static bool mail_read_out;
static char mail_read_call[AX25_CALL_LEN + 4];	// the page deletes by what it shows, not by an index that may have moved
static char mail_read_text[PKT_MAIL_TEXT + 1];

static void mail_read_draw(void)
{
	uint16_t first = 0;
	ui_draw_text_page(ui_view(), &ui_st, TR(PKT_MAIL_TITLE, "Mail"), ui_buf, &first, false);
	ui_draw_bottom(&ui_st, TR(PKT_MAIL_READ_HINT, "Hold OK delete  Back"));
}

static bool mail_read_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_LONG || ev->action != ACT_SELECT) {
		return false;
	}
	// Mail can arrive, be delivered or cleared while the page is open: forget the entry the page showed when it is
	// still there, and close the page when it is gone
	if (pkt_mail_forget_match(mail_read_out, mail_read_call, mail_read_text)) {
		ui_toast(TR(PKT_TOAST_MAIL_GONE, "Deleted"));
	}
	ui_pop();
	ui_dirty();
	return true;
}

static uint16_t inbox_rows(void)
{
	return pkt_mail_count();
}

static void inbox_item(uint16_t i, ui_item_t *it)
{
	pkt_msg_t m;
	if (!pkt_mail_get((uint8_t)i, &m)) {
		return;
	}
	str_copy(it->label, sizeof it->label, m.text);	// a preview, cut at its end: the page has the whole text
	str_copy(it->value, sizeof it->value, m.call);
	it->flags |= UI_ITEM_PREVIEW;
}

static void inbox_select(uint16_t i, bool hold)
{
	pkt_msg_t m;
	if (!pkt_mail_get((uint8_t)i, &m)) {
		return;
	}
	if (hold) {
		pkt_mail_forget((uint8_t)i);
		ui_toast(TR(PKT_TOAST_MAIL_GONE, "Deleted"));
		ui_dirty();
		return;
	}
	mail_read_out = false;
	str_copy(mail_read_call, sizeof mail_read_call, m.call);
	str_copy(mail_read_text, sizeof mail_read_text, m.text);
	mail_read_show(false, m.call, m.text);
	ui_push(SCR_PACKET_MAIL, 0);
}

static bool inbox_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_LONG || ev->action != ACT_CONTEXT) {
		return false;
	}
	pkt_mail_clear();
	ui_toast(TR(PKT_TOAST_INBOX_CLEARED, "Inbox cleared"));
	ui_dirty();
	return true;
}

const ui_scr_def_t ui_packet_inbox_screen = {
	.name = "packet-inbox", .flags = SF_LIST | SF_FIELD, .prefix = TRN(PKT_INBOX_TITLE, "Inbox"),
	.hint = TRN(PKT_MAIL_HINT, "OK read  Hold OK del  Back"),
	.count = inbox_rows, .item = inbox_item, .select = inbox_select, .key = inbox_key,
	.empty = TRN(PKT_INBOX_EMPTY, "No mail"),
};

static uint16_t outbox_rows(void)
{
	return (uint16_t)pkt_outbox_count() + 1u;	// row 0 writes a new message
}

static void outbox_item(uint16_t i, ui_item_t *it)
{
	if (i == 0) {
		str_copy(it->label, sizeof it->label, TR(PKT_ROW_NEW_MAIL, "Write mail"));
		return;
	}
	pkt_msg_t m;
	if (!pkt_outbox_get((uint8_t)(i - 1u), &m)) {
		return;
	}
	str_copy(it->label, sizeof it->label, m.text);	// a preview: the page has the whole text
	str_copy(it->value, sizeof it->value, m.call);	// and the station it waits for
	it->flags |= UI_ITEM_PREVIEW;
}

static void outbox_select(uint16_t i, bool hold)
{
	if (i == 0) {
		mail_to[0] = '\0';
		entry_begin(ENTRY_MAIL_TO);	// the call first, then the text (ui_packet_text_kept)
		return;
	}
	pkt_msg_t m;
	if (!pkt_outbox_get((uint8_t)(i - 1u), &m)) {
		return;
	}
	if (hold) {
		pkt_outbox_forget((uint8_t)(i - 1u));
		ui_toast(TR(PKT_TOAST_MAIL_GONE, "Deleted"));
		ui_dirty();
		return;
	}
	mail_read_out = true;
	str_copy(mail_read_call, sizeof mail_read_call, m.call);
	str_copy(mail_read_text, sizeof mail_read_text, m.text);
	mail_read_show(true, m.call, m.text);
	ui_push(SCR_PACKET_MAIL, 0);
}

static bool outbox_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_LONG || ev->action != ACT_CONTEXT) {
		return false;
	}
	pkt_outbox_clear();
	ui_toast(TR(PKT_TOAST_OUTBOX_CLEARED, "Outbox cleared"));
	ui_dirty();
	return true;
}

const ui_scr_def_t ui_packet_outbox_screen = {
	.name = "packet-outbox", .flags = SF_LIST | SF_FIELD, .prefix = TRN(PKT_OUTBOX_TITLE, "Outbox"),
	.hint = TRN(PKT_MAIL_HINT, "OK read  Hold OK del  Back"),
	.count = outbox_rows, .item = outbox_item, .select = outbox_select, .key = outbox_key,
};

const ui_scr_def_t ui_packet_mail_screen = {
	.name = "packet-mail", .flags = SF_FIELD | SF_NO_STRIP, .draw = mail_read_draw, .key = mail_read_key,
};

// --- Packet menu (SCR_PACKET_CFG): rows instead of typed commands ---

// The terminal is a row like the settings: it opens the terminal screen itself. "Turn off" stops it and gives the
// channel back to APRS, so nothing here hides behind a long press
enum { PC_STATUS, PC_TERM, PC_STATIONS, PC_INBOX, PC_OUTBOX, PC_CALL, PC_FREQ, PC_NODE,
	PC_STAY, PC_FORMAT, PC_BEACON, PC_BEACON_MIN, PC_BEACON_TEXT, PC_POWER, PC_TXDELAY, PC_PACLEN,
	PC_RETRIES,
#if CONFIG_HOSTLINK
	PC_TNC,
#endif
	PC_OFF, PC_COUNT };
static uint8_t cfg_edit;	// PC_FREQ or PC_BEACON_MIN while typed into, else PC_COUNT
static char cfg_digits[UI_ENTRY_MAX + 1u];
static uint8_t cfg_len;

static void cfg_enter(void)
{
	cfg_edit = PC_COUNT;
}

static uint16_t cfg_count(void)
{
	return PC_COUNT;
}

static const char *cfg_hint(void)
{
	return cfg_edit != PC_COUNT ? TR(HINT_TYPE_OK_EDIT_SAVE_BACK, "0-9 type  OK edit/save  Back") :
		TR(HINT_OK_CHANGE_BACK, "OK change  Back");
}

static void cfg_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t labels[PC_COUNT] = {
		TRN(PKT_ROW_STATUS, "Status"), TRN(PKT_TITLE_TERM, "Terminal"),
		TRN(PKT_HEARD_TITLE, "Stations"), TRN(PKT_INBOX_TITLE, "Inbox"), TRN(PKT_OUTBOX_TITLE, "Outbox"),
		TRN(PKT_ROW_CALLSIGN, "Callsign"),
		TRN(PKT_ROW_CHANNEL, "Channel"), TRN(PKT_ROW_NODE_MODE, "Node mode"),
		TRN(PKT_ROW_STAY, "Stay on link"), TRN(PKT_ROW_FORMAT, "Format"),
		TRN(PKT_ROW_BEACON, "Beacon"), TRN(PKT_ROW_BEACON_MIN, "Beacon every"),
		TRN(PKT_ROW_BEACON_TEXT, "Beacon text"),
		TRN(LABEL_POWER, "Power"),
		TRN(PKT_ROW_TX_DELAY, "TX delay"), TRN(PKT_ROW_PACLEN, "Paclen"),
		TRN(PKT_ROW_RETRIES, "Retries"),
#if CONFIG_HOSTLINK
		TRN(PKT_ROW_USB_TNC, "USB TNC"),
#endif
		TRN(PKT_ROW_TURN_OFF, "Turn off") };
	if (i >= PC_COUNT)
		return;
	pkt_cfg_t c;
	pkt_get_config(&c);
	str_copy(it->label, sizeof it->label, tr(labels[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (i == PC_STATUS) {
		// One Status row: the summary opens the status page
		pkt_status_t s;
		pkt_get_status(&s);
		if (!s.enabled) {
			sb_str(&b, TR(VALUE_OFF, "Off"));
		} else {
			sb_str(&b, TEXT_ALT_OPEN);
			sb_str(&b, TR(VALUE_ON, "On"));
			sb_chr(&b, ' ');
			sb_freq(&b, c.freq_hz);
			sb_str(&b, " MHz");
			if (c.node_on)
				sb_str(&b, TR(PKT_STATUS_NODE_ON, " Node on"));
			sb_str(&b, c.il2p ? " IL2P" : " AX.25");
			if (pkt_mail_count() != 0) {
				sb_str(&b, TR(PKT_STATUS_MAIL, " Mail "));
				sb_u32(&b, pkt_mail_count(), 1);
			}
			sb_str(&b, TEXT_ALT_NEXT);
			sb_str(&b, TR(VALUE_ON, "On"));
			sb_chr(&b, ' ');
			sb_freq(&b, c.freq_hz);
			sb_str(&b, " MHz");
			sb_str(&b, TEXT_ALT_NEXT);
			sb_str(&b, TR(VALUE_ON, "On"));
			sb_str(&b, TEXT_ALT_CLOSE);
		}
		return;
	}
	switch (i) {
	case PC_TERM:
		sb_str(&b, pkt_enabled() ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case PC_STATIONS:
		sb_u32(&b, pkt_heard_count(), 1);
		break;
	case PC_INBOX:
		sb_u32(&b, pkt_mail_count(), 1);
		break;
	case PC_OUTBOX:
		sb_u32(&b, pkt_outbox_count(), 1);
		break;
	case PC_CALL:
		call_text(&c, it->value, sizeof it->value);
		break;
	case PC_FREQ:
		if (cfg_edit == PC_FREQ) {
			it->flags |= UI_ITEM_EDIT;
			sb_str(&b, cfg_digits);
			sb_chr(&b, '_');
		} else {
			sb_freq(&b, c.freq_hz);
		}
		break;
	case PC_STAY:
		sb_str(&b, c.stay_on_link ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case PC_BEACON:
		sb_str(&b, c.beacon_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case PC_BEACON_MIN:
		if (cfg_edit == PC_BEACON_MIN) {
			it->flags |= UI_ITEM_EDIT;
			sb_str(&b, cfg_digits);
			sb_chr(&b, '_');
		} else {
			sb_u32(&b, c.beacon_min, 1);
			sb_str(&b, " min");
		}
		break;
	case PC_BEACON_TEXT:
		sb_str(&b, c.beacon_text);
		break;
	case PC_NODE:
		sb_str(&b, c.node_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case PC_TXDELAY:
		sb_u32(&b, (uint32_t)c.txdelay * 10u, 1);	// 10 ms units shown as milliseconds
		sb_str(&b, " ms");
		break;
	case PC_PACLEN:
		sb_u32(&b, c.paclen, 1);
		break;
	case PC_RETRIES:
		sb_u32(&b, c.n2, 1);
		break;
#if CONFIG_HOSTLINK
	case PC_TNC:
		// The live state, not the saved one: after a power cycle the terminal is off, so the modem is too, and a row
		// that said On would send the operator looking for a fault that is not there
		sb_str(&b, pkt_tnc_on() ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
#endif
	case PC_FORMAT:
		// The frame format on the air: AX.25 with everything else, or IL2P with stations that speak it. The host and
		// the terminal keep speaking AX.25 either way
		sb_str(&b, c.il2p ? "IL2P" : "AX.25");
		break;
	case PC_POWER:
		sb_str(&b, c.power == 0 ? TR(APRS_VALUE_AS_CHANNEL, "As channel") :
			ui_power_name((uint8_t)(c.power - 1u), c.freq_hz));
		break;
	case PC_OFF:
		if (!pkt_enabled()) {
			it->flags |= UI_ITEM_DIM;	// nothing to stop
		} else if (off_pending) {
			sb_str(&b, TR(PKT_VALUE_WAITING, "Waiting"));
		}
		break;
	default:
		break;
	}
}

static void cfg_select(uint16_t i, bool hold)
{
	(void)hold;
	pkt_cfg_t c;
	pkt_get_config(&c);
	switch (i) {
	case PC_STATUS:
		ui_push(SCR_PACKET_STATUS, 0);
		break;
	case PC_TERM:
		// The terminal screen, from the menu: the channel is taken first, as a connect always did
		if (ui_packet_enable()) {
			ui_push(SCR_PACKET, 0);
		} else {
			ui_toast(TR(PKT_TOAST_NEED_CALL, "Set the callsign first"));
		}
		break;
#if CONFIG_HOSTLINK
	case PC_TNC:
		if (pkt_tnc_on()) {
			pkt_tnc_set(false);	// the USB port is the APRS TNC's again
			c.tnc_on = false;
			pkt_set_config(&c, ui_st.now_ms);
			ui_toast(TR(PKT_TOAST_TNC_OFF, "USB TNC off"));
			break;
		}
		// The station on the phone needs the channel and the modem: the terminal takes them first. pkt_set_config
		// drops the on-radio link and keeps its timers, page and beacon quiet while tnc_on is set
		if (!ui_packet_enable()) {
			break;
		}
		pkt_get_config(&c);
		c.tnc_on = true;
		pkt_set_config(&c, ui_st.now_ms);
		pkt_tnc_set(true);
		ui_toast(TR(PKT_TOAST_TNC_ON, "USB TNC on"));
		break;
#endif
	case PC_FORMAT:
		c.il2p = !c.il2p;
		pkt_set_config(&c, ui_st.now_ms);	// a format change drops links that cannot go on
		ui_toast(c.il2p ? TR(PKT_TOAST_IL2P, "On air: IL2P") : TR(PKT_TOAST_AX25, "On air: AX.25"));
		break;
	case PC_OFF:
		if (pkt_enabled()) {
			if (off_pending) {
				ui_packet_off();	// a second press stops now, without waiting
			} else if (pkt_radio_busy()) {
				off_pending = true;
				off_wait_ms = ui_st.now_ms;
				pkt_set_stopping(true);	// no new beacon or retry while the queue drains
				ui_toast(TR(PKT_TOAST_WAIT_FRAME, "Waiting for frame"));
			} else {
				ui_packet_off();	// the channel goes back to APRS
			}
		}
		break;
	case PC_STATIONS:
		ui_push(SCR_PACKET_HEARD, 0);
		break;
	case PC_INBOX:
		ui_push(SCR_PACKET_INBOX, 0);
		break;
	case PC_OUTBOX:
		ui_push(SCR_PACKET_OUTBOX, 0);
		break;
	case PC_CALL:
		entry_begin(ENTRY_MY_CALL);	// the same entry: a callsign and its SSID
		break;
	case PC_FREQ:
		cfg_edit = PC_FREQ;	// digits, as the APRS frequency row
		cfg_len = 0;
		cfg_digits[0] = '\0';
		break;
	case PC_NODE:
		c.node_on = !c.node_on;
		pkt_set_config(&c, ui_st.now_ms);
		ui_toast(c.node_on ? TR(PKT_TOAST_NODE_ON, "Node on") : TR(PKT_TOAST_NODE_OFF, "Node off"));
		break;
	case PC_STAY:
		c.stay_on_link = !c.stay_on_link;
		pkt_set_config(&c, ui_st.now_ms);
		ui_toast(c.stay_on_link ? TR(PKT_ROW_STAY, "Stay on link") :
			TR(PKT_TOAST_STAY_OFF, "Off when leaving"));
		break;
	case PC_BEACON:
		c.beacon_on = !c.beacon_on;
		pkt_set_config(&c, ui_st.now_ms);
		ui_toast(c.beacon_on ? TR(PKT_TOAST_BEACON_ON, "Beacon on") : TR(PKT_TOAST_BEACON_OFF, "Beacon off"));
		break;
	case PC_BEACON_MIN:
		cfg_edit = PC_BEACON_MIN;
		cfg_len = 0;
		cfg_digits[0] = '\0';
		break;
	case PC_BEACON_TEXT:
		entry_begin(ENTRY_BEACON_TEXT);
		break;
	case PC_POWER:
		c.power = (uint8_t)((c.power + 1u) % (board.power_count + 1u));	// as channel, then each level
		pkt_set_config(&c, ui_st.now_ms);
		if (pkt_enabled()) {
			pkt_radio_apply(&c, ui_st.now_ms);
		}
		break;
	case PC_TXDELAY:
		c.txdelay = c.txdelay >= 60 ? 10 : (uint8_t)(c.txdelay + 5);	// 100..600 ms in 50 ms steps
		pkt_set_config(&c, ui_st.now_ms);
		if (pkt_enabled()) {
			pkt_radio_apply(&c, ui_st.now_ms);	// the modem keys up for the new preamble
		}
		break;
	case PC_PACLEN:
		c.paclen = c.paclen >= PKT_INFO_MAX ? 32 : (uint8_t)(c.paclen + 16);	// 32..128 in 16 byte steps
		pkt_set_config(&c, ui_st.now_ms);
		break;
	case PC_RETRIES:
		c.n2 = c.n2 >= 15 ? 2 : (uint8_t)(c.n2 + 1);	// 2..15
		pkt_set_config(&c, ui_st.now_ms);
		break;
	default:
		return;
	}
	ui_dirty();
}

static bool cfg_key(const input_event_t *ev)
{
	if (cfg_edit == PC_COUNT) {
		return false;
	}
	if (ev->gesture != GESTURE_PRESS) {
		return true;
	}
	if (ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9) {
		ui_freq_entry_digit(cfg_digits, &cfg_len, (char)('0' + ev->action - ACT_DIGIT_0));
	} else if (ev->action == ACT_BACK) {
		cfg_edit = PC_COUNT;
	} else if (ev->action == ACT_SELECT) {
		pkt_cfg_t c;
		pkt_get_config(&c);
		if (cfg_edit == PC_FREQ) {
			uint32_t hz = ui_freq_entry_hz(cfg_digits, cfg_len);
			if (hz == 0) {
				return true;	// too few digits, or outside the bands: it said why
			}
			c.freq_hz = hz;
			pkt_set_config(&c, ui_st.now_ms);
			if (pkt_enabled()) {
				pkt_radio_apply(&c, ui_st.now_ms);	// the terminal moves to the new channel
			}
		} else {
			uint32_t min = 0;
			for (uint8_t i = 0; i < cfg_len; i++) {
				min = min * 10u + (uint32_t)(cfg_digits[i] - '0');
			}
			if (min < 1 || min > 1440) {
				ui_toast(TR(PKT_TOAST_BAD_MIN, "1 to 1440 minutes"));
				return true;
			}
			c.beacon_min = (uint16_t)min;
			pkt_set_config(&c, ui_st.now_ms);
		}
		cfg_edit = PC_COUNT;
	}
	ui_dirty();
	return true;
}

const ui_scr_def_t ui_packet_cfg_screen = {
	.name = "packet-cfg", .flags = SF_LIST | SF_FIELD | SF_HINT_FN, .prefix = TRN(PKT_CFG_TITLE, "Packet menu"),
	.hint_fn = cfg_hint, .count = cfg_count, .item = cfg_item, .select = cfg_select, .key = cfg_key,
	.enter = cfg_enter,
};

// The terminal writes its own screen (packet.c, under its lock): redraw only when that text or what the screen shows
// changed, so an idle terminal draws nothing. The engine's sequence number says when the text moved; the key below
// holds only the status fields the terminal draws, not the uptime and counters that change every poll
static uint32_t shown_seq;
static bool shown_valid;

typedef struct {
	bool enabled, node_active, rx_listening, tnc, node_on, il2p;
	uint8_t state, mail;
	char peer[AX25_CALL_LEN + 4];
	uint32_t rx_hz;
} term_key_t;

static term_key_t shown_term;

// What the status strip shows and the terminal's text do not: the battery, the minute (a clock where a build shows one),
// the receiver's state and level, and the GPS icon's once-a-second blink while it searches. The strip is drawn with the
// screen, so it must not freeze while the text stands still
typedef struct {
	uint8_t battery, state;		// ui_st.battery_pct, radio_state_t
	uint16_t minute;		// now_ms / 60000
	int16_t rssi;			// radio_view_t.rssi_dbm
	uint8_t blink;			// the GPS icon's phase, 0 when it is off or has a fix
} strip_key_t;

static strip_key_t strip;

// --- Node status (SCR_PACKET_STATUS): one page with what the node is doing ---

static void status_draw(void)
{
	pkt_status_t s;
	pkt_cfg_t c;
	pkt_get_status(&s);
	pkt_get_config(&c);
	sbuf_t b;
	sb_init(&b, ui_buf, sizeof ui_buf);
	sb_str(&b, TR(PKT_STATUS_PACKET, "Packet: "));
	sb_str(&b, s.enabled ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
	if (s.enabled) {
		sb_str(&b, TR(PKT_STATUS_UP, "  Up "));
		sb_mmss(&b, s.uptime_ms / 1000u);
	}
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_LINK, "Link: "));
	sb_str(&b, s.state == 0 ? TR(VALUE_NONE, "None") : s.peer);
	if (s.node_active) {
		sb_str(&b, TR(PKT_STATUS_NODE_TAG, " (node)"));
	}
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_NODE, "Node: "));
	sb_str(&b, c.node_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
	sb_str(&b, TR(PKT_STATUS_MAIL_COUNT, "  Mail: "));
	sb_u32(&b, pkt_mail_count(), 1);
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_HEARD, "Heard: "));
	sb_u32(&b, pkt_heard_count(), 1);
	sb_str(&b, TR(PKT_STATUS_OUTBOX, "  Outbox: "));
	sb_u32(&b, pkt_outbox_count(), 1);
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_CHANNEL, "Channel: "));
	sb_freq(&b, c.freq_hz);
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_FORMAT, "Format: "));
	sb_str(&b, c.il2p ? "IL2P" : "AX.25");
	sb_str(&b, "  ");
	sb_str(&b, c.power == 0 ? TR(APRS_VALUE_AS_CHANNEL, "As channel") : ui_power_name((uint8_t)(c.power - 1u), c.freq_hz));
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_BEACON, "Beacon: "));
	sb_str(&b, c.beacon_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
	if (c.beacon_on) {
		sb_str(&b, " ");
		sb_u32(&b, c.beacon_min, 1);
		sb_str(&b, TR(PKT_STATUS_MIN, " min"));
	}
	sb_chr(&b, '\n');
	sb_str(&b, TR(PKT_STATUS_TEXT, "Text: "));
	sb_str(&b, c.beacon_text);
	uint16_t first = 0;
	ui_draw_text_page(ui_view(), &ui_st, TR(PKT_STATUS_TITLE, "Packet status"), ui_buf, &first, false);
	ui_draw_bottom(&ui_st, TR(HINT_BACK, "Back"));
}

const ui_scr_def_t ui_packet_status_screen = {
	.name = "packet-status", .flags = SF_FIELD | SF_NO_STRIP, .draw = status_draw,
};

// The packet screens: the terminal, its line entry, the menu and the pages the menu opens. Packet runs only while one
// of them is the current screen; leaving them gives the channel back to APRS
static bool packet_screen(uint8_t scr)
{
	switch (scr) {
	case SCR_PACKET:
	case SCR_PACKET_TEXT:
	case SCR_PACKET_CFG:
	case SCR_PACKET_HEARD:
	case SCR_PACKET_INBOX:
	case SCR_PACKET_OUTBOX:
	case SCR_PACKET_MAIL:
	case SCR_PACKET_STATUS:
		return true;
	default:
		return false;
	}
}

// BACK or Home on a packet screen with a link up: the first press asks, the second leaves. Home still goes Home;
// BACK leaves the whole packet group, so a screen three levels down does not need three more presses
static bool leave_asked;
static uint8_t leave_scr;
static uint32_t leave_ms;

bool ui_packet_back(bool home)
{
	uint8_t scr = ui_frame()->scr;
	if (!packet_screen(scr) || !pkt_enabled()) {
		return false;
	}
	pkt_cfg_t c;
	pkt_get_config(&c);
	if (c.stay_on_link) {
		return false;	// the link keeps packet on, so leaving is safe
	}
	pkt_status_t s;
	pkt_get_status(&s);
	if (s.state == 0 && !s.node_active) {
		return false;
	}
	if (leave_asked && leave_scr == scr && ui_st.now_ms - leave_ms < 3000u) {
		leave_asked = false;
		if (home) {
			return false;	// Home goes Home, and its own path turns packet off
		}
		while (ui_depth() != 0 && packet_screen(ui_frame()->scr)) {
			ui_pop();	// leave the packet screens together
		}
		return true;	// the second press: leave
	}
	leave_asked = true;
	leave_scr = scr;
	leave_ms = ui_st.now_ms;
	ui_toast(TR(PKT_TOAST_LEAVE_LINK, "Link active: Back again to leave"));
	return true;
}

// The terminal listens where it sends: the radio task keeps its receiver on the packet channel while the terminal is on
// (radio_sm.c pkt_park), so nothing here moves the radio. The status line shows the channel the radio is on and whether
// the modem's receiver runs there, which is the one thing a connect cannot work without
void ui_packet_tick(uint32_t now_ms)
{
	uint8_t scr = ui_frame()->scr;
	if (off_pending && (!pkt_radio_busy() || (uint32_t)(now_ms - off_wait_ms) >= PKT_OFF_WAIT_MS)) {
		ui_packet_off();	// the explicit Turn off waited for the frame, or timed out; now stop
		shown_valid = false;
		return;
	}
	if (!packet_screen(scr)) {
		if (pkt_enabled()) {
			pkt_cfg_t c;
			pkt_status_t s;
			pkt_get_config(&c);
			pkt_get_status(&s);
			bool link = s.state != 0 || s.node_active;
			if (c.stay_on_link && link) {
				shown_valid = false;
				return;	// the operator asked the link to keep packet on
			}
			if (pkt_radio_busy()) {
				shown_valid = false;
				return;	// the frame on the air finishes first
			}
			ui_packet_off();	// packet only runs while its screens are open, with the mail sign in the toast
		}
		leave_asked = false;
		shown_valid = false;
		return;
	}
	if (scr != SCR_PACKET) {
		shown_valid = false;	// back on the screen: draw it once
		return;
	}
	pkt_status_t s;
	pkt_cfg_t c;
	pkt_get_status(&s);
	pkt_get_config(&c);
	uint32_t seq = pkt_screen_seq();
	const radio_view_t *v = ui_view();
	term_key_t now_term;
	memset(&now_term, 0, sizeof now_term);	// its padding too: it is compared as bytes
	now_term.enabled = s.enabled;
	now_term.node_active = s.node_active;
	now_term.state = s.state;
	strncpy(now_term.peer, s.peer, sizeof now_term.peer - 1u);
	now_term.node_on = c.node_on;
	now_term.il2p = c.il2p;
	now_term.rx_listening = pkt_rx_listening();
	now_term.tnc = pkt_tnc_on();
	now_term.mail = pkt_mail_count();
	now_term.rx_hz = v->ch.rx_hz;
	strip_key_t now_strip;
	memset(&now_strip, 0, sizeof now_strip);	// its padding too: it is compared as bytes
	now_strip.battery = ui_st.battery_pct;
	now_strip.state = v->state;
	now_strip.minute = (uint16_t)(now_ms / 60000u);
	now_strip.rssi = v->rssi_dbm;
	now_strip.blink = ui_st.gps == UI_GPS_OFF ? 0 : (uint8_t)((now_ms / 1000u) % 2u);
	if (shown_valid && seq == shown_seq && memcmp(&now_term, &shown_term, sizeof now_term) == 0 &&
	    memcmp(&now_strip, &strip, sizeof strip) == 0) {
		return;	// nothing new
	}
	shown_seq = seq;
	shown_term = now_term;
	strip = now_strip;
	shown_valid = true;
	ui_dirty();
}

static void packet_enter(void)
{
	ui_packet_text_inline_cancel();
}

const ui_scr_def_t ui_packet_screen = {
	.name = "packet", .flags = SF_FIELD, .prefix = TRN(PKT_TITLE_TERM, "Terminal"),
	.draw = packet_draw, .key = packet_key, .enter = packet_enter,
};

#endif
