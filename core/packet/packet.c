// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The on-radio packet terminal and node (packet.h). The RF is the APRS engine's AFSK modem: pkt_tick drains the frames
// assembled here into aprs_queue_packet_frame(), and aprs_rx_frame() hands non-UI frames here. The link state machine is
// connected-mode AX.25: SABM / UA / DISC, I frames with modulo-8 sequence numbers, k = 2, N2 = 10, T1 = 4 s, on the
// calling side as well as the answering side. One link serves the operator's own session (pkt_connect from the keypad)
// or a node caller's link when one connects to us.
#include "config.h"

#if CONFIG_PACKET

#include <string.h>
#include "packet/packet.h"

enum { LNK_FREE = 0, LNK_CALLING, LNK_CONNECTED, LNK_RELEASING };

#define PKT_SABM	0x2F
#define PKT_DISC	0x43
#define PKT_DM		0x0F
#define PKT_UA		0x63
#define PKT_UI		0x03
#define PKT_RR		0x01
#define PKT_PF		0x10
#define PKT_PID_NONE	0xF0

#define PKT_OUT_FRAMES	4	// frames waiting for the APRS engine
#define PKT_FRAME_MAX	(2u * AX25_ADDR_BYTES + 2u + PKT_INFO_MAX)	// 14 address bytes, control, PID, 128 info

typedef struct {
	uint8_t ns;
	uint16_t len;
	uint8_t data[PKT_FRAME_MAX];	// the whole frame, addresses and PID included
} unacked_t;

// One station in the connect list: the newest first, so a full list drops the oldest
typedef struct {
	char text[AX25_CALL_LEN + 4];	// "N0CALL-1": a frame's address has no NUL of its own, so the text is kept
	uint32_t last_ms;
	uint16_t frames;
} heard_t;

// A message an RF caller left in the mailbox: one line, with the call it came from
typedef struct {
	char call[AX25_CALL_LEN + 4];
	char text[PKT_MAIL_TEXT + 1];
} msg_t;

typedef struct {
	uint8_t state;
	uint8_t vs, va, vr;
	uint8_t retries;
	uint32_t t1_ms;
	bool t1_armed;
	bool il2p;		// this link's on-air format: the caller's, or the operator's setting
	ax25_addr_t peer;
	uint8_t nslots;
	unacked_t unacked[PKT_WINDOW];
	uint8_t u[2u * AX25_ADDR_BYTES + 1u];	// the SABM or DISC frame, kept for its retries
	size_t u_len;
} link_t;

static struct {
	bool enabled;
	pkt_cfg_t cfg;
	ax25_addr_t me;
	void (*lock)(void);
	void (*unlock)(void);
	void (*cfg_store)(const pkt_cfg_t *c, uint32_t now_ms);	// settings store, NULL in a build or test without one
	link_t link[PKT_LINKS];
	// The stations heard, for the connect list (core/ui/ui_packet.c)
	heard_t heard[PKT_HEARD];
	uint8_t heard_n;
	uint32_t heard_seq;	// changes whenever the list does: the radio poll saves it to the settings store then
	// The node
	bool node_conn;		// the link is a station that connected to us as a node caller
	char cmd[PKT_MAIL_TEXT + 1];	// the caller's line, as it is typed
	uint8_t cmd_len;
	// The mailbox: what RF callers left and the mail for stations, newest first (core/packet packet.h PKT_MAIL)
	msg_t msg[PKT_MAIL];
	bool msg_out[PKT_MAIL];	// true: an outbox message, for a station
	bool deliver[PKT_MAIL];	// in the page going to a caller now: forgotten when the page has gone
	uint8_t msg_n;
	uint32_t mail_seq;	// changes whenever the mailbox does: the radio poll saves it then
	char mail[PKT_MAIL_TEXT + 1];	// the message a caller is typing
	uint8_t mail_len;
	// The screen the UI shows
	char scr[PKT_SCREEN_BYTES];
	uint8_t row, col;
	uint8_t view;		// rows the operator scrolled back from the newest, 0: the newest
	bool cr;			// the last character was a CR: the LF after it is not a second line end
	uint32_t scr_seq;		// changes with the text, so the UI redraws only then
	// Frames waiting for the APRS engine: assembling one here keeps aprs's lock out of its receive path
	uint8_t out_n;
	bool out_held;		// the front frame was handed to the radio and is still to leave the ring
	uint16_t out_len[PKT_OUT_FRAMES];
	bool out_il2p[PKT_OUT_FRAMES];	// each frame's on-air format
	uint8_t out[PKT_OUT_FRAMES][PKT_FRAME_MAX];
	// A line being sent: frames go while the window has room, the rest waits for an ack. Kept as typed plus its CR, so
	// a full information field still ends with its CR (in the next frame when the line fills one)
	char tx_line[PKT_INFO_MAX + 1u];
	uint8_t tx_len, tx_pos;
	bool tx_active;
	bool rx_il2p;			// the frame being received came from an IL2P station
	bool stopping;			// Turn off is waiting for queued frames: no new beacons or retries
	uint32_t enabled_ms;		// when packet was turned on, for the status page
	uint32_t beacon_ms;		// when the next ID beacon is due
	uint32_t rx_frames, tx_frames, connects, retries;
} pkt;

#define LOCK()		do { if (pkt.lock != NULL) { pkt.lock(); } } while (0)
#define UNLOCK()	do { if (pkt.unlock != NULL) { pkt.unlock(); } } while (0)

// --- The screen ---

static void scr_scroll(void)
{
	memmove(pkt.scr, pkt.scr + PKT_SCREEN_COLS, PKT_SCREEN_BYTES - PKT_SCREEN_COLS);
	memset(pkt.scr + PKT_SCREEN_BYTES - PKT_SCREEN_COLS, ' ', PKT_SCREEN_COLS);
}

static void scr_clear(void)
{
	memset(pkt.scr, ' ', PKT_SCREEN_BYTES);
	pkt.row = 0;
	pkt.col = 0;
	pkt.view = 0;
	pkt.cr = false;
	pkt.scr_seq++;
}

static void scr_next_row(void)
{
	pkt.col = 0;
	if (++pkt.row >= PKT_SCREEN_HIST) {
		pkt.row = PKT_SCREEN_HIST - 1;
		scr_scroll();
	}
}

// The rows the newest line leaves below it: a view further back than this would show nothing but blank rows
static uint8_t scr_view_max(void)
{
	uint8_t end = (uint8_t)(pkt.row + 1u);	// the newest line is the one being written
	return end > PKT_SCREEN_ROWS ? (uint8_t)(end - PKT_SCREEN_ROWS) : 0;
}

// A full row: the break goes at its last space, so a word goes to the next row whole (the node's text is prose, and a
// word cut in two on 27 columns reads badly). A row with no space to break at, or a word wider than the screen, breaks
// where it is full
static void scr_wrap(void)
{
	char *row = pkt.scr + pkt.row * PKT_SCREEN_COLS;
	int sp = -1;
	for (uint8_t c = PKT_SCREEN_COLS; c > 0 && sp < 0; c--) {
		if (row[c - 1u] == ' ') {
			sp = (int)c - 1;
		}
	}
	if (sp <= 0) {
		scr_next_row();
		return;
	}
	uint8_t keep = (uint8_t)sp;			// the text that stays on this row
	uint8_t take = (uint8_t)(PKT_SCREEN_COLS - keep - 1u);	// the word that goes down with the next character
	char carry[PKT_SCREEN_COLS];
	memcpy(carry, row + keep + 1u, take);
	memset(row + keep, ' ', (size_t)take + 1u);	// the space and the word leave the row
	scr_next_row();					// it may scroll, so the word is copied after it
	memcpy(pkt.scr + pkt.row * PKT_SCREEN_COLS, carry, take);
	pkt.col = take;
	pkt.scr_seq++;
}

static void scr_char(char c)
{
	pkt.view = 0;	// new text: the view goes back to the newest line, where the operator was reading
	if (c == '\r') {
		pkt.cr = true;	// a node ends a line with a CR alone (BPQ does), so the CR is the break and a LF after it is not
		scr_next_row();
		return;
	}
	if (c == '\n') {
		if (!pkt.cr) {
			scr_next_row();
		}
		pkt.cr = false;
		return;
	}
	pkt.cr = false;
	if (pkt.col >= PKT_SCREEN_COLS) {
		scr_wrap();
	}
	pkt.scr[pkt.row * PKT_SCREEN_COLS + pkt.col] = c;
	pkt.col++;
	pkt.scr_seq++;
}

static void scr_text(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		scr_char(s[i]);
	}
}

static void scr_line(const char *s)
{
	scr_text(s, strlen(s));
	scr_char('\r');
	scr_char('\n');
}

// --- Frames ---

static void put_addr(uint8_t *out, const ax25_addr_t *a, bool last, bool cbit)
{
	for (size_t i = 0; i < AX25_CALL_LEN; i++) {
		char c = a->call[i] != '\0' ? a->call[i] : ' ';
		out[i] = (uint8_t)((uint8_t)c << 1);
	}
	out[6] = (uint8_t)(0x60u | ((a->ssid & 0x0Fu) << 1) | (cbit ? 0x80u : 0u) | (last ? 1u : 0u));
}

static size_t enc(const ax25_addr_t *dst, const ax25_addr_t *src, uint8_t control, int pid,
		  const uint8_t *info, size_t n, bool command, uint8_t *out, size_t max)
{
	size_t need = 2u * AX25_ADDR_BYTES + 1u + (pid >= 0 ? 1u : 0u) + n;
	if (need > max || n > PKT_INFO_MAX) {
		return 0;
	}
	put_addr(out, dst, false, command);
	put_addr(out + AX25_ADDR_BYTES, src, true, !command);
	size_t k = 2u * AX25_ADDR_BYTES;
	out[k++] = control;
	if (pid >= 0) {
		out[k++] = (uint8_t)pid;
	}
	if (n != 0) {
		memcpy(out + k, info, n);
	}
	return k + n;
}

// Never hand a frame to the APRS engine from here: this file assembles frames inside the engine's receive path, where
// the engine's lock is already held. pkt_out_take drains the ring from the radio poll instead
static bool queue_frame(const uint8_t *frame, size_t n, bool il2p)
{
	if (pkt.stopping || pkt.out_n >= PKT_OUT_FRAMES || n > sizeof(pkt.out[0])) {
		return false;	// Turn off is pending, or the radio is busy; the link's retries cover a lost frame
	}
	memcpy(pkt.out[pkt.out_n], frame, n);
	pkt.out_len[pkt.out_n] = (uint16_t)n;
	pkt.out_il2p[pkt.out_n] = il2p;
	pkt.out_n++;
	pkt.tx_frames++;
	return true;
}

// The queued frames belong to a link that is starting over: a retried SABM drops them before its UA
static void out_clear(void)
{
	pkt.out_n = 0;
	pkt.out_held = false;
}

static void send_u(link_t *l, uint8_t control, bool command)
{
	uint8_t out[2u * AX25_ADDR_BYTES + 1u];
	l->u_len = enc(&l->peer, &pkt.me, control, -1, NULL, 0, command, out, sizeof(out));
	if (l->u_len != 0) {
		memcpy(l->u, out, l->u_len);
		queue_frame(l->u, l->u_len, l->il2p);
	}
}

static void send_s(link_t *l, uint8_t kind, uint8_t nr, uint8_t p)
{
	uint8_t out[2u * AX25_ADDR_BYTES + 1u];
	uint8_t ctrl = (uint8_t)(((nr & 0x07u) << 5) | ((p & 0x01u) << 4) | (kind & 0x0Fu));
	size_t n = enc(&l->peer, &pkt.me, ctrl, -1, NULL, 0, false, out, sizeof(out));
	if (n != 0) {
		queue_frame(out, n, l->il2p);
	}
}

static link_t *find_peer(const ax25_addr_t *peer)
{
	for (uint8_t i = 0; i < PKT_LINKS; i++) {
		if (pkt.link[i].state != LNK_FREE && ax25_addr_equal(&pkt.link[i].peer, peer)) {
			return &pkt.link[i];
		}
	}
	return NULL;
}

static void free_link(link_t *l)
{
	// A session that was up ends without a word from the far station: say so on the screen, or the operator is left looking
	// at a terminal that no longer answers. A call that never came up says "*** Link timeout" in pkt_tick instead
	if ((l->state == LNK_CONNECTED || l->state == LNK_RELEASING) && !pkt.node_conn) {
		scr_line("*** Disconnected");
	}
	l->state = LNK_FREE;
	l->nslots = 0;
	l->t1_armed = false;
	out_clear();		// frames still queued belong to the link that just went away
	pkt.node_conn = false;
	pkt.cmd_len = 0;
	pkt.mail_len = 0;
	pkt.mail[0] = '\0';
	pkt.tx_active = false;
	pkt.tx_pos = pkt.tx_len = 0;
}

// --- The stations heard ---

// A frame's address is padded with spaces and has no NUL of its own: this copy stops at either, then adds the SSID
static void addr_text(const ax25_addr_t *a, char *out, size_t max)
{
	size_t k = 0;
	// k + 4 <= max: "-15" and the NUL are four bytes, so a six character call keeps its SSID (a 10 byte buffer was
	// one short of "KJ4XYZ-9" and the list showed the call without it)
	for (size_t i = 0; i < AX25_CALL_LEN && k + 4u <= max; i++) {
		char c = a->call[i];
		if (c == '\0' || c == ' ') {
			break;
		}
		out[k++] = c;
	}
	if (a->ssid != 0 && k + 4u <= max) {
		out[k++] = '-';
		if (a->ssid >= 10u) {
			out[k++] = '1';
		}
		out[k++] = (char)('0' + a->ssid % 10u);
	}
	out[k] = '\0';
}

// The entry goes to the front: the list is ordered newest first, so the last entry is the oldest
static void heard_put(const char *text, uint16_t frames, uint32_t last_ms)
{
	uint8_t n = pkt.heard_n < PKT_HEARD ? pkt.heard_n : (uint8_t)(PKT_HEARD - 1);
	memmove(&pkt.heard[1], &pkt.heard[0], (size_t)n * sizeof pkt.heard[0]);
	memset(&pkt.heard[0], 0, sizeof pkt.heard[0]);
	size_t k = strnlen(text, sizeof pkt.heard[0].text - 1u);
	memcpy(pkt.heard[0].text, text, k);
	pkt.heard[0].frames = frames;
	pkt.heard[0].last_ms = last_ms;
	if (pkt.heard_n < PKT_HEARD) {
		pkt.heard_n++;
	}
	pkt.heard_seq++;
}

static void heard_remove(uint8_t i)
{
	memmove(&pkt.heard[i], &pkt.heard[i + 1], (size_t)(pkt.heard_n - i - 1u) * sizeof pkt.heard[0]);
	pkt.heard_n--;
	pkt.heard_seq++;
}

// A frame from this station, or a call we made: it moves to the top of the list
static void heard_touch(const ax25_addr_t *a, uint32_t now_ms)
{
	char text[AX25_CALL_LEN + 4];
	addr_text(a, text, sizeof text);
	for (uint8_t i = 0; i < pkt.heard_n; i++) {
		if (strcmp(pkt.heard[i].text, text) == 0) {
			if (i == 0) {
				// Already first: update in place without touching heard_seq, so a stream of frames from the top station
				// does not make the radio rewrite the settings store (and its flash) on every frame
				if (pkt.heard[0].frames < 0xFFFFu) {
					pkt.heard[0].frames++;
				}
				pkt.heard[0].last_ms = now_ms;
				return;
			}
			uint16_t frames = pkt.heard[i].frames;
			heard_remove(i);	// one entry per station: the old one goes before the new one is put in front
			heard_put(text, frames < 0xFFFFu ? (uint16_t)(frames + 1u) : frames, now_ms);
			return;
		}
	}
	heard_put(text, 1, now_ms);
}

// --- The mailbox ---

// One entry leaves the list (both arrays move together: an entry's place says which box it is in)
static void msg_remove(uint8_t i)
{
	size_t tail = (size_t)(pkt.msg_n - i - 1u);
	memmove(&pkt.msg[i], &pkt.msg[i + 1], tail * sizeof pkt.msg[0]);
	memmove(&pkt.msg_out[i], &pkt.msg_out[i + 1], tail * sizeof pkt.msg_out[0]);
	memmove(&pkt.deliver[i], &pkt.deliver[i + 1], tail * sizeof pkt.deliver[0]);
	pkt.msg_n--;
	pkt.mail_seq++;
}

// The entry goes to the front: the list is ordered newest first, so a message goes when the box is full: the oldest of
// the same kind, else the oldest (mail left by a caller never loses to a message for a station that the operator wrote)
static void msg_put(const char *call, const char *text, bool out)
{
	if (pkt.msg_n >= PKT_MAIL) {
		uint8_t drop = (uint8_t)(PKT_MAIL - 1u);
		for (uint8_t i = PKT_MAIL; i-- > 0;) {
			if (pkt.msg_out[i] == out) {
				drop = i;
				break;
			}
		}
		msg_remove(drop);
	}
	memmove(&pkt.msg[1], &pkt.msg[0], (size_t)pkt.msg_n * sizeof pkt.msg[0]);
	memmove(&pkt.msg_out[1], &pkt.msg_out[0], (size_t)pkt.msg_n * sizeof pkt.msg_out[0]);
	memmove(&pkt.deliver[1], &pkt.deliver[0], (size_t)pkt.msg_n * sizeof pkt.deliver[0]);
	pkt.deliver[0] = false;	// a new message is not in a page going out
	memset(&pkt.msg[0], 0, sizeof pkt.msg[0]);
	memcpy(pkt.msg[0].call, call, strnlen(call, sizeof pkt.msg[0].call - 1u));
	memcpy(pkt.msg[0].text, text, strnlen(text, sizeof pkt.msg[0].text - 1u));
	pkt.msg_out[0] = out;
	pkt.msg_n++;
	pkt.mail_seq++;
}

// "N0CALL-1": the place of the i-th message of one box, over the two mixed together (PKT_MAIL when there is none)
static uint8_t msg_find(uint8_t i, bool out)
{
	for (uint8_t k = 0; k < pkt.msg_n; k++) {
		if (pkt.msg_out[k] == out && i-- == 0) {
			return k;
		}
	}
	return (uint8_t)PKT_MAIL;
}

// How many of one box there are, and where to put a new one
static uint8_t msg_count(bool out)
{
	uint8_t n = 0;
	for (uint8_t k = 0; k < pkt.msg_n; k++) {
		if (pkt.msg_out[k] == out) {
			n++;
		}
	}
	return n;
}

// The caller went away before the mail went out: it stays for the next time
static void outbox_unmark(void)
{
	memset(pkt.deliver, 0, sizeof pkt.deliver);
}

// The page that carried the mail has gone: those messages are read, so they leave the box (by their text and their call:
// the list moves under them while the page goes out)
static void outbox_drop_marked(void)
{
	bool any = false;
	for (uint8_t i = pkt.msg_n; i-- > 0;) {
		if (pkt.deliver[i]) {
			msg_remove(i);
			any = true;
		}
	}
	outbox_unmark();
	(void)any;
}

// --- The node ---

// The landing page a caller reads (defined below, after send_data): it says who answered and what to type. Each line
// goes to the caller and to the operator's screen
static void node_page(const char *const *lines, uint8_t n, uint32_t now_ms);
static void node_line(const char *s, uint32_t now_ms);
static void node_landing(uint32_t now_ms);
static void node_command(uint32_t now_ms);
static void node_help(uint32_t now_ms);
static void node_info(uint32_t now_ms);
static void node_ports(uint32_t now_ms);
static void node_mheard(uint32_t now_ms);
static void node_mail(uint32_t now_ms);
static void node_bye(uint32_t now_ms);
static void node_port_text(void);
static size_t put(char *out, size_t k, size_t max, const char *s);
static const char *const *page_lines;	// the page going out, NULL when there is none
static bool page_disc;			// /EX or /BYE is waiting for the answer to get a window slot

static void node_release(uint32_t now_ms)
{
	link_t *l = &pkt.link[0];
	if (l->state != LNK_CONNECTED) {
		return;
	}
	send_u(l, (uint8_t)(PKT_DISC | PKT_PF), true);
	l->state = LNK_RELEASING;
	l->retries = 0;	// the release gets its own N2, not the page's count
	l->t1_armed = true;
	l->t1_ms = now_ms + PKT_T1_MS;
}

// "/EX": the message is kept, the caller reads the answer, and the link goes. An empty message leaves nothing
static void node_finish(uint32_t now_ms)
{
	char call[AX25_CALL_LEN + 4];
	addr_text(&pkt.link[0].peer, call, sizeof call);
	if (pkt.mail_len == 0) {
		node_line("*** Nothing sent. 73", now_ms);
	} else {
		char note[80];
		pkt.mail[pkt.mail_len] = '\0';
		msg_put(call, pkt.mail, false);
		size_t k = put(note, 0, sizeof note, "*** Mail ");
		k = put(note, k, sizeof note, call);
		k = put(note, k, sizeof note, ": ");
		put(note, k, sizeof note, pkt.mail);
		scr_line(note);		// the operator reads the message as it comes in
		node_line("*** Saved. 73", now_ms);
	}
	pkt.mail_len = 0;
	pkt.mail[0] = '\0';
	link_t *l = &pkt.link[0];
	if (l->state == LNK_CONNECTED) {
		if (page_lines != NULL) {
			page_disc = true;	// the answer waits for a window slot; DISC follows it
		} else {
			node_release(now_ms);
		}
	}
}

// A command line, compared without case: "/help" is "/HELP"
static bool cmd_is(const char *line, size_t n, const char *cmd)
{
	size_t m = strlen(cmd);
	if (n != m) {
		return false;
	}
	for (size_t i = 0; i < m; i++) {
		char c = line[i];
		if (c >= 'a' && c <= 'z') {
			c = (char)(c - 'a' + 'A');
		}
		if (c != cmd[i]) {
			return false;
		}
	}
	return true;
}

// A line from the caller: a command, or part of the message
static void node_command(uint32_t now_ms)
{
	char line[sizeof pkt.cmd + 1];
	size_t n = pkt.cmd_len;
	pkt.cmd_len = 0;
	memcpy(line, pkt.cmd, n);
	line[n] = '\0';

	size_t a = 0;
	while (a < n && line[a] == ' ') {
		a++;
	}
	while (n > a && (line[n - 1u] == ' ' || line[n - 1u] == '\r' || line[n - 1u] == '\n')) {
		n--;
	}
	if (n == a) {
		return;		// an empty line says nothing
	}
	bool slash = line[a] == '/';
	const char *c = line + a + (slash ? 1 : 0);
	size_t m = n - a - (slash ? 1 : 0);
	if (m != 0) {
		if (cmd_is(c, m, "EX")) {
			node_finish(now_ms);
			return;
		}
		if (cmd_is(c, m, "HELP") || cmd_is(c, m, "?")) {
			node_help(now_ms);
			return;
		}
		if (cmd_is(c, m, "INFO")) {
			node_info(now_ms);
			return;
		}
		if (cmd_is(c, m, "PORTS") || cmd_is(c, m, "PORT")) {
			node_ports(now_ms);
			return;
		}
		if (cmd_is(c, m, "MH") || cmd_is(c, m, "NODES")) {
			node_mheard(now_ms);
			return;
		}
		if (cmd_is(c, m, "MAIL") || cmd_is(c, m, "M")) {
			node_mail(now_ms);
			return;
		}
		if (cmd_is(c, m, "BYE") || cmd_is(c, m, "QUIT")) {
			node_bye(now_ms);
			return;
		}
	}
	if (slash) {
		node_line("*** Unknown. Try HELP.", now_ms);
		return;
	}
	if (pkt.mail_len != 0 && pkt.mail_len < PKT_MAIL_TEXT) {
		pkt.mail[pkt.mail_len++] = ' ';	// the lines of a message are one line
	}
	for (size_t i = a; i < n; i++) {
		if (pkt.mail_len >= PKT_MAIL_TEXT) {
			node_line("*** Full. /EX ends it.", now_ms);
			break;
		}
		pkt.mail[pkt.mail_len++] = line[i];
	}
	pkt.mail[pkt.mail_len] = '\0';
}

// --- The link table ---

static void ack_to(link_t *l, uint8_t nr, uint32_t now_ms)
{
	// N(R) must name a frame in the window: a corrupt or stale ack cannot release frames we never sent
	uint8_t dist = (uint8_t)((nr - l->va) & 0x07u);
	if (dist > l->nslots) {
		return;
	}
	bool progress = false;
	for (uint8_t guard = 0; guard < PKT_WINDOW; guard++) {
		if (l->va == nr || l->nslots == 0) {
			break;
		}
		for (uint8_t i = 1; i < l->nslots; i++) {
			l->unacked[i - 1] = l->unacked[i];
		}
		l->nslots--;
		l->va = (uint8_t)((l->va + 1) & 0x07u);
		progress = true;
	}
	if (progress) {
		// A link that is making progress is not timing out: the retry budget starts again, and T1 runs from
		// the newest ack. Without this a long page used up N2 across many successful windows and dropped.
		l->retries = 0;
		if (l->nslots != 0) {
			l->t1_ms = now_ms + PKT_T1_MS;
		}
	}
	if (l->nslots == 0) {
		l->t1_armed = false;
	}
}

static uint8_t i_ns(uint8_t c) { return (uint8_t)((c >> 1) & 0x07u); }
static uint8_t i_nr(uint8_t c) { return (uint8_t)((c >> 5) & 0x07u); }
static uint8_t pf(uint8_t c) { return (uint8_t)((c >> 4) & 0x01u); }

// Data from the far side: the operator's session shows it, a node caller's lines are the message it is leaving
static void data_in(const uint8_t *p, size_t n, uint32_t now_ms)
{
	if (pkt.node_conn) {
		for (size_t i = 0; i < n; i++) {
			char c = (char)p[i];
			if (c == '\r' || c == '\n') {
				node_command(now_ms);
			} else if (pkt.cmd_len < sizeof(pkt.cmd) - 1u) {
				pkt.cmd[pkt.cmd_len++] = c;	// a line longer than a message is cut: /EX still ends it
			}
		}
		return;
	}
	scr_text((const char *)p, n);
}


// No such link, or one that was never set up: the far station is told to give up (disconnected mode, final)
static void send_dm(const ax25_addr_t *peer, bool il2p)
{
	uint8_t out[2u * AX25_ADDR_BYTES + 1u];
	size_t k = enc(peer, &pkt.me, (uint8_t)(PKT_DM | PKT_PF), -1, NULL, 0, false, out, sizeof(out));
	if (k != 0) {
		queue_frame(out, k, il2p);
	}
}

static void link_establish(link_t *l)
{
	l->state = LNK_CONNECTED;
	l->vs = l->va = l->vr = 0;
	l->retries = 0;
	l->nslots = 0;
	l->t1_armed = false;
}

static void connected(link_t *l)
{
	link_establish(l);
	pkt.connects++;
	scr_line(pkt.node_conn ? "*** Caller connected" : "*** CONNECTED");
}

static bool send_data(link_t *l, const uint8_t *p, size_t n, uint32_t now_ms)
{
	if (l->state != LNK_CONNECTED || l->nslots >= PKT_WINDOW || n > PKT_INFO_MAX) {
		return false;
	}
	unacked_t *u = &l->unacked[l->nslots];
	uint8_t ctrl = (uint8_t)(((l->vr & 0x07u) << 5) | ((l->vs & 0x07u) << 1));
	u->len = (uint16_t)enc(&l->peer, &pkt.me, ctrl, PKT_PID_NONE, p, n, true, u->data, sizeof(u->data));
	if (u->len == 0) {
		return false;
	}
	if (!queue_frame(u->data, u->len, l->il2p)) {
		return false;	// not queued: the sequence number and slot stay for the next try
	}
	u->ns = l->vs;
	l->nslots++;
	l->vs = (uint8_t)((l->vs + 1) & 0x07u);
	if (!l->t1_armed) {
		l->t1_armed = true;
		l->t1_ms = now_ms + PKT_T1_MS;
	}
	return true;
}

// A pending line goes out as frames while the window has room; pkt_tick and an incoming ack call it
static void tx_pump(link_t *l, uint32_t now_ms)
{
	if (!pkt.tx_active || pkt.stopping) {
		return;
	}
	while (pkt.tx_pos < pkt.tx_len && l->state == LNK_CONNECTED && l->nslots < PKT_WINDOW) {
		size_t chunk = (size_t)(pkt.tx_len - pkt.tx_pos);
		if (chunk > pkt.cfg.paclen) {
			chunk = pkt.cfg.paclen;
		}
		if (!send_data(l, (const uint8_t *)pkt.tx_line + pkt.tx_pos, chunk, now_ms)) {
			break;
		}
		pkt.tx_pos = (uint8_t)(pkt.tx_pos + chunk);
	}
	if (pkt.tx_pos >= pkt.tx_len) {
		pkt.tx_active = false;
	}
}

// --- The node's pages ---

// A caller reads a landing page when the link comes up. A page goes out one line at a time: the window holds two frames,
// so the rest wait for an ack (pkt_tick sends the next when a slot frees). The operator's screen gets the same lines, so
// it shows what the caller reads
static uint8_t page_n, page_i;
static char page_call[PKT_SCREEN_COLS + 1];	// "*** W4RSW-6 mailbox"
static char page_peer[PKT_SCREEN_COLS + 1];	// "Welcome KJ4XYZ-9."
static char page_port[PKT_SCREEN_COLS + 1];	// "You are on: AX.25"
static const char *page_land[4];		// the short welcome page
static const char *page_help[10];		// the command list
static const char *page_info[4];		// the node's state
static const char *page_ports[3];		// both ports, and the caller's
static const char *page_mheard[PKT_HEARD + 3];	// the stations heard
static const char *page_mail_lines[3 + PKT_MAIL];	// the caller's mail, when it types MAIL
static char page_mail_buf[PKT_MAIL][PKT_MAIL_TEXT + 1];	// the mail in that page, out of the box while it goes
static const char *one_line[1];			// a page of one line
static uint8_t page_mail;			// outbox messages in the page going out: forgotten once its lines are acked

// Append to a line, never past its end
static size_t put(char *out, size_t k, size_t max, const char *s)
{
	while (*s != '\0' && k + 1u < max) {
		out[k++] = *s++;
	}
	out[k] = '\0';
	return k;
}

// The next lines of the page, as many as the window holds
static void node_pump(uint32_t now_ms)
{
	link_t *l = &pkt.link[0];
	if (page_lines == NULL) {
		if (page_mail != 0) {	// the mail page is queued: drop it only after the caller acks all of it
			if (!pkt.node_conn || l->state != LNK_CONNECTED) {
				page_mail = 0;
				outbox_unmark();
			} else if (l->nslots == 0) {
				outbox_drop_marked();
				page_mail = 0;
			}
		}
		return;
	}
	if (!pkt.node_conn || l->state != LNK_CONNECTED) {
		page_lines = NULL;	// the caller is gone: the rest of the page has nowhere to go
		page_disc = false;
		page_mail = 0;		// and the mail it carried is still to send
		outbox_unmark();
		return;
	}
	while (page_i < page_n && l->nslots < PKT_WINDOW) {
		const char *s = page_lines[page_i];
		uint8_t buf[PKT_INFO_MAX];
		size_t n = strlen(s);
		if (n > sizeof buf - 1u) {
			n = sizeof buf - 1u;
		}
		memcpy(buf, s, n);
		buf[n++] = '\r';	// a node reads lines
		if (!send_data(l, buf, n, now_ms)) {
			break;		// no room after all: this line goes next time
		}
		scr_line(s);		// the operator sees what the caller reads
		page_i++;
	}
	if (page_i >= page_n) {
		page_lines = NULL;
		if (page_disc) {
			page_disc = false;
			node_release(now_ms);	// now the answer is queued ahead of DISC
		}
	}
}

static void node_page(const char *const *lines, uint8_t n, uint32_t now_ms)
{
	page_lines = lines;
	page_n = n;
	page_i = 0;
	node_pump(now_ms);
}

// A new page replaces the landing page: mail it had not handed over stays in the outbox
static void node_page_clear_mail(void)
{
	page_disc = false;
	if (page_mail != 0) {
		outbox_unmark();
		page_mail = 0;
	}
}

static void node_line(const char *s, uint32_t now_ms)
{
	node_page_clear_mail();
	one_line[0] = s;
	node_page(one_line, 1, now_ms);
}

// "*** W4RSW-6 mailbox": the header of the landing page
static void node_call_text(void)
{
	size_t k = put(page_call, 0, sizeof page_call, "*** ");
	k = put(page_call, k, sizeof page_call, pkt.cfg.call);
	if (pkt.cfg.ssid != 0) {
		// "-1" or "-12": the tens digit only when there is one
		char ssid[4];
		size_t m = 0;
		ssid[m++] = '-';
		if (pkt.cfg.ssid >= 10u) {
			ssid[m++] = (char)('0' + (pkt.cfg.ssid / 10u) % 10u);
		}
		ssid[m++] = (char)('0' + pkt.cfg.ssid % 10u);
		ssid[m] = '\0';
		k = put(page_call, k, sizeof page_call, ssid);
	}
	put(page_call, k, sizeof page_call, " mailbox");
}

// "You are on: AX.25" or "You are on: IL2P": the port the caller reached
static void node_port_text(void)
{
	size_t k = put(page_port, 0, sizeof page_port, "You are on: ");
	put(page_port, k, sizeof page_port, pkt.link[0].il2p ? "IL2P" : "AX.25");
}

// The landing page: a short welcome. Mail, ports and the command list are commands
static void node_landing(uint32_t now_ms)
{
	char peer[AX25_CALL_LEN + 4];
	addr_text(&pkt.link[0].peer, peer, sizeof peer);
	node_call_text();
	size_t k = put(page_peer, 0, sizeof page_peer, "Welcome ");
	k = put(page_peer, k, sizeof page_peer, peer);
	put(page_peer, k, sizeof page_peer, ".");
	page_land[0] = page_call;
	page_land[1] = page_peer;
	page_land[2] = "Type HELP for commands.";
	page_land[3] = "Type a message. EX sends.";
	node_page_clear_mail();
	node_page(page_land, 4, now_ms);
}

// HELP: the commands, one line each
static void node_help(uint32_t now_ms)
{
	node_page_clear_mail();
	page_help[0] = page_call;
	page_help[1] = "Commands:";
	page_help[2] = "  HELP   this list";
	page_help[3] = "  INFO   node info";
	page_help[4] = "  PORTS  list the ports";
	page_help[5] = "  MH     stations heard";
	page_help[6] = "  MAIL   read your mail";
	page_help[7] = "  EX     send and quit";
	page_help[8] = "  BYE    quit";
	page_help[9] = "Other lines are text.";
	node_page(page_help, 10, now_ms);
}

// INFO: the node's state, without the port list or the mail
static void node_info(uint32_t now_ms)
{
	node_page_clear_mail();
	page_info[0] = page_call;
	page_info[1] = "Node info:";
	page_info[2] = "Type PORTS for ports.";
	page_info[3] = "Type HELP for commands.";
	node_page(page_info, 4, now_ms);
}

// PORTS: both ports are open, and the one the caller reached
static void node_ports(uint32_t now_ms)
{
	node_page_clear_mail();
	node_port_text();
	page_ports[0] = page_call;
	page_ports[1] = "Ports: AX.25 and IL2P";
	page_ports[2] = page_port;
	node_page(page_ports, 3, now_ms);
}

// MH: the stations the node has heard (mheard), for a caller that wants to call one
static void node_mheard(uint32_t now_ms)
{
	char peer[AX25_CALL_LEN + 4];
	addr_text(&pkt.link[0].peer, peer, sizeof peer);
	node_page_clear_mail();
	uint8_t n = 0;
	page_mheard[n++] = page_call;
	page_mheard[n++] = "MHeard:";
	uint8_t shown = 0;
	for (uint8_t i = 0; i < pkt.heard_n && n < PKT_HEARD + 2; i++) {
		if (strcmp(pkt.heard[i].text, peer) == 0) {
			continue;	// the caller itself is not a station to call
		}
		page_mheard[n++] = pkt.heard[i].text;
		shown++;
	}
	if (shown == 0) {
		page_mheard[n++] = "None yet.";
	}
	page_mheard[n++] = "Type HELP for commands.";
	node_page(page_mheard, n, now_ms);
}

// MAIL: the mail for this caller. It stays in the outbox until the page has gone out
static void node_mail(uint32_t now_ms)
{
	char peer[AX25_CALL_LEN + 4];
	addr_text(&pkt.link[0].peer, peer, sizeof peer);
	node_page_clear_mail();
	outbox_unmark();
	uint8_t n = 0;
	page_mail_lines[n++] = page_call;
	uint8_t m = 0;
	for (uint8_t i = 0; i < pkt.msg_n; i++) {
		if (pkt.msg_out[i] && pkt.msg[i].call[0] != '\0' && strcmp(pkt.msg[i].call, peer) == 0) {
			if (m == 0) {
				page_mail_lines[n++] = "*** Mail for you:";
			}
			pkt.deliver[i] = true;
			memcpy(page_mail_buf[m], pkt.msg[i].text, sizeof page_mail_buf[0]);
			page_mail_buf[m][PKT_MAIL_TEXT] = '\0';
			page_mail_lines[n++] = page_mail_buf[m];
			m++;
		}
	}
	if (m == 0) {
		page_mail_lines[n++] = "No mail for you.";
	} else {
		page_mail_lines[n++] = "*** End of mail";
	}
	page_mail = m;
	node_page(page_mail_lines, n, now_ms);
}

// "/BYE": a short goodbye, then the link goes
static void node_bye(uint32_t now_ms)
{
	node_line("*** 73", now_ms);
	if (pkt.link[0].state == LNK_CONNECTED) {
		if (page_lines != NULL) {
			page_disc = true;	// the answer waits for a window slot; DISC follows it
		} else {
			node_release(now_ms);
		}
	}
}

// --- Public: setup ---

void pkt_cfg_defaults(pkt_cfg_t *c)
{
	memset(c, 0, sizeof(*c));
	memcpy(c->call, PKT_CALL_DEFAULT, sizeof(PKT_CALL_DEFAULT));
	c->ssid = PKT_SSID_DEFAULT;
	c->freq_hz = PKT_FREQ_DEFAULT;
	c->txdelay = PKT_TXDELAY;
	c->paclen = PKT_INFO_MAX;
	c->n2 = PKT_N2;
	c->node_on = false;
	c->beacon_min = 10;
	memcpy(c->beacon_text, PKT_BEACON_DEFAULT, sizeof(PKT_BEACON_DEFAULT));
}

void pkt_cfg_normalize(pkt_cfg_t *c)
{
	for (size_t i = 0; i < PKT_CALL_MAX; i++) {
		char ch = c->call[i];
		if (ch >= 'a' && ch <= 'z') {
			c->call[i] = (char)(ch - 'a' + 'A');
		} else if (ch == '\0') {
			for (size_t k = i; k < PKT_CALL_MAX; k++) {
				c->call[k] = '\0';
			}
			break;
		}
	}
	c->call[PKT_CALL_MAX] = '\0';
	c->ssid &= 0x0F;
	if (c->txdelay < 10 || c->txdelay > 60) {
		c->txdelay = PKT_TXDELAY;
	}
	if (c->paclen < 16 || c->paclen > PKT_INFO_MAX) {
		c->paclen = PKT_INFO_MAX;
	}
	if (c->n2 < 1 || c->n2 > 15) {
		c->n2 = PKT_N2;
	}
	if (c->beacon_min < 1 || c->beacon_min > 1440) {
		c->beacon_min = 10;
	}
	c->beacon_text[PKT_BEACON_TEXT] = '\0';
}

bool pkt_cfg_valid(const pkt_cfg_t *c)
{
	size_t n = 0;
	for (; n < PKT_CALL_MAX && c->call[n] != '\0'; n++) {
		char ch = c->call[n];
		if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'))) {
			return false;
		}
	}
	// The placeholder is not a callsign: until the operator sets one nothing may go on the air, so no frame ever
	// carries N0CALL
	return n != 0 && c->ssid < 16 && c->freq_hz != 0 && strcmp(c->call, PKT_CALL_DEFAULT) != 0;
}

void pkt_set_lock(void (*lock)(void), void (*unlock)(void))
{
	pkt.lock = lock;
	pkt.unlock = unlock;
}

// The settings store's copy (packet_radio.c gives it at start-up): the engine itself needs no flash, so the host test
// can run it. Without one the settings live in RAM only
void pkt_set_store(void (*fn)(const pkt_cfg_t *c, uint32_t now_ms))
{
	pkt.cfg_store = fn;
}

void pkt_init(void)
{
	memset(&pkt, 0, sizeof(pkt));
	pkt_cfg_defaults(&pkt.cfg);
	pkt_il2p_set(false);
	scr_clear();
}

void pkt_set_config(const pkt_cfg_t *c, uint32_t now_ms)
{
	pkt_cfg_t v = *c;
	pkt_cfg_normalize(&v);
	if (pkt.cfg_store != NULL) {
		pkt.cfg_store(&v, now_ms);	// the settings store, outside the lock: it takes the storage one
	}
	LOCK();
	bool same_id = pkt.cfg.ssid == v.ssid && strcmp(pkt.cfg.call, v.call) == 0;
	bool same_format = pkt.cfg.il2p == v.il2p;
	bool same_freq = pkt.cfg.freq_hz == v.freq_hz;
	pkt.cfg = v;
	pkt.beacon_ms = now_ms + (uint32_t)v.beacon_min * 60000u;
	memset(&pkt.me, 0, sizeof(pkt.me));
	memcpy(pkt.me.call, pkt.cfg.call, sizeof(pkt.me.call));
	pkt.me.ssid = pkt.cfg.ssid;
	// A changed identity or air format drops every link: the frames sent carry the old call or format. The USB TNC
	// also has the modem on its own: the on-radio link, its queue and any page go away when it takes over
	if (!same_id || !same_format || !same_freq || v.tnc_on) {
		for (uint8_t i = 0; i < PKT_LINKS; i++) {
			free_link(&pkt.link[i]);
		}
		if (v.tnc_on) {
			page_lines = NULL;
			page_disc = false;
			if (page_mail != 0) {
				outbox_unmark();
				page_mail = 0;
			}
		}
	}
	UNLOCK();
	pkt_il2p_set(v.il2p);	// the on-air format, for the modem's transmit and receive paths
}

void pkt_get_config(pkt_cfg_t *out)
{
	LOCK();
	*out = pkt.cfg;
	UNLOCK();
}

bool pkt_enabled(void)
{
	return pkt.enabled;
}

bool pkt_channel_hz(uint32_t *hz)
{
	LOCK();
	bool on = pkt.enabled;
	if (on) {
		*hz = pkt.cfg.freq_hz;
	}
	UNLOCK();
	return on;
}

bool pkt_set_enabled(bool on)
{
	LOCK();
	if (on && !pkt_cfg_valid(&pkt.cfg)) {
		UNLOCK();
		return false;
	}
	pkt.enabled = on;
	pkt.stopping = false;
	pkt.enabled_ms = 0;	// the first tick after this sets it, and the beacon's first due time
	pkt.beacon_ms = 0;
	if (on && msg_count(false) != 0) {
		// What came in over RF while the terminal was off: the operator reads it here, the oldest first
		char count[PKT_SCREEN_COLS + 16];
		size_t k = put(count, 0, sizeof count, "*** Mail waiting: ");
		if (k + 1u < sizeof count) {
			count[k++] = (char)('0' + msg_count(false) % 10u);
			count[k] = '\0';
		}
		scr_line(count);
		for (uint8_t i = pkt.msg_n; i-- > 0;) {
			char note[80];
			if (pkt.msg_out[i]) {
				continue;	// mail for a station: the Outbox has it
			}
			size_t m = put(note, 0, sizeof note, pkt.msg[i].call);
			m = put(note, m, sizeof note, ": ");
			put(note, m, sizeof note, pkt.msg[i].text);
			scr_line(note);
		}
	}
	if (!on) {
		for (uint8_t i = 0; i < PKT_LINKS; i++) {
			free_link(&pkt.link[i]);	// also clears the send queue
		}
	}
	UNLOCK();
	return true;
}

void pkt_set_stopping(bool on)
{
	LOCK();
	pkt.stopping = on;
	UNLOCK();
}

// --- Public: the operator's side ---

bool pkt_connect(const char *call, uint32_t now_ms)
{
	ax25_addr_t peer;
	size_t n = strlen(call);
	if (!pkt.enabled || !ax25_addr_parse(call, n, &peer)) {
		return false;
	}
	LOCK();
	link_t *l = &pkt.link[0];
	if (l->state != LNK_FREE || pkt.cfg.tnc_on) {
		UNLOCK();
		return false;
	}
	pkt.node_conn = false;
	memset(l, 0, sizeof(*l));
	l->peer = peer;
	l->il2p = pkt.cfg.il2p;
	heard_touch(&peer, now_ms);
	l->state = LNK_CALLING;
	send_u(l, (uint8_t)(PKT_SABM | PKT_PF), true);
	l->t1_armed = true;
	l->t1_ms = now_ms + PKT_T1_MS;
	scr_line("*** Calling");
	UNLOCK();
	return true;
}

void pkt_disconnect(uint32_t now_ms)
{
	LOCK();
	link_t *l = &pkt.link[0];
	if (l->state == LNK_CONNECTED) {
		send_u(l, (uint8_t)(PKT_DISC | PKT_PF), true);
		l->state = LNK_RELEASING;
		l->retries = 0;	// the release gets its own N2, not the session's count
		l->t1_armed = true;
		l->t1_ms = now_ms + PKT_T1_MS;
	} else if (l->state == LNK_CALLING) {
		free_link(l);
	}
	UNLOCK();
}

bool pkt_send_line(const char *s, size_t n, uint32_t now_ms)
{
	LOCK();
	link_t *l = &pkt.link[0];
	if (l->state != LNK_CONNECTED || pkt.tx_active || pkt.stopping || pkt.cfg.tnc_on ||
	    pkt.out_n >= PKT_OUT_FRAMES || n > PKT_INFO_MAX || l->nslots >= PKT_WINDOW) {
		UNLOCK();
		return false;	// not connected, stopping, the window or send queue is full, or the last line is still going
	}
	scr_text(s, n);	// what the operator typed, on the screen: the far station's answer comes in under it
	scr_char('\r');
	scr_char('\n');
	// The line waits in tx_line as typed plus its CR: a node reads lines, and even a line that fills a full information
	// field (paclen = PKT_INFO_MAX) gets its CR in the next frame instead of losing it
	memcpy(pkt.tx_line, s, n);
	pkt.tx_line[n] = '\r';
	pkt.tx_len = (uint8_t)(n + 1u);
	pkt.tx_pos = 0;
	pkt.tx_active = true;
	tx_pump(l, now_ms);
	bool ok = pkt.tx_pos != 0 || !pkt.tx_active;	// the window check guarantees a slot went out
	if (!ok) {
		pkt.tx_active = false;
		pkt.tx_pos = pkt.tx_len = 0;
	}
	UNLOCK();
	return ok;
}

size_t pkt_screen(char *out, size_t max)
{
	size_t k = 0;
	if (max == 0) {
		return 0;
	}
	LOCK();
	uint8_t view = pkt.view > scr_view_max() ? scr_view_max() : pkt.view;
	uint8_t end = (uint8_t)(pkt.row + 1u);	// the newest line, not included
	uint8_t first = end > (uint8_t)(PKT_SCREEN_ROWS + view) ? (uint8_t)(end - PKT_SCREEN_ROWS - view) : 0u;
	for (uint8_t r = 0; r < PKT_SCREEN_ROWS && k + PKT_SCREEN_COLS + 1u < max; r++) {
		for (uint8_t c = 0; c < PKT_SCREEN_COLS; c++) {
			out[k++] = pkt.scr[(size_t)(first + r) * PKT_SCREEN_COLS + c];
		}
		out[k++] = '\n';
	}
	UNLOCK();
	out[k] = '\0';
	return k;
}

void pkt_screen_scroll(int8_t lines)
{
	LOCK();
	int v = (int)pkt.view + (int)lines;
	int max = (int)scr_view_max();
	if (v < 0) {
		v = 0;
	}
	if (v > max) {
		v = max;
	}
	if ((uint8_t)v != pkt.view) {
		pkt.view = (uint8_t)v;
		pkt.scr_seq++;
	}
	UNLOCK();
}

uint8_t pkt_screen_view(void)
{
	return pkt.view;	// one byte: the UI only reads it to say that it is scrolled
}

uint32_t pkt_screen_seq(void)
{
	return pkt.scr_seq;	// one 32-bit read: a half-written value only costs one more redraw
}

void pkt_screen_clear(void)
{
	LOCK();
	scr_clear();
	UNLOCK();
}

// --- The receive audio census (the terminal's own diagnostics) ---
static uint32_t tone_mark, tone_space;	// pieces on each tone since the last reading
static uint32_t tone_any;		// pieces with evenly spaced sign changes, whatever the frequency
static uint32_t tone_hi;		// those above 900 Hz: where a packet's tones live
static uint16_t tone_hist[20];		// 200 Hz bins to 4000 Hz: where the tonality sits
static uint32_t tone_samples;		// samples heard since the last reading
static uint32_t tone_run, tone_run_max, tone_runs_full;	// pieces in a row that were tonal, the longest, and those reaching 8
static uint32_t pkt_now;		// the last time the engine was ticked, for the audio (which has no clock)
static uint32_t listen_ms;		// when the receiver last came back on the channel
static uint32_t burst_start_ms, burst_dt_ms, burst_len_ms, burst_longest_ms;	// the last burst: its start, how long
								// after the receiver, its length, and the longest heard
static int16_t tone_buf[64];		// 8 ms: about one bit at 1200 baud
static uint8_t tone_n;

// The receive audio itself, kept for the debug link: the last quarter second, so a packet that does not decode can be
// pulled out of the radio and decoded on a computer. Power of two, written round (pkt_rx_rec tells the debug link where)
#define PKT_REC_SAMPLES 2048u
static int16_t rx_rec[PKT_REC_SAMPLES];
static uint32_t rx_rec_pos;
static uint32_t rec_hold_until;	// a burst stops the recording for this long, so the packet stays there to be read

void pkt_rx_rec(const int16_t **buf, uint32_t *pos)
{
	*buf = rx_rec;
	*pos = rx_rec_pos;
}

// One 64-sample piece: a single AFSK tone has evenly spaced sign changes, noise does not. Only the radio task calls this
// (from the engine's receive path), as it does the reading
static void tone_piece(const int16_t *s)
{
	size_t first = 0, last = 0;
	uint32_t lo = 0x7FFFFFFFu, hi = 0, cnt = 0;
	for (size_t i = 1; i < sizeof tone_buf / sizeof tone_buf[0]; i++) {
		if ((s[i] < 0) == (s[i - 1] < 0)) {
			continue;
		}
		if (cnt == 0) {
			first = i;
		} else {
			uint32_t d = (uint32_t)(i - last);
			if (d < lo) {
				lo = d;
			}
			if (d > hi) {
				hi = d;
			}
		}
		last = (size_t)i;
		cnt++;
	}
	if (cnt < 8 || last == first || hi > lo * 2u + 1u) {
		if (tone_run != 0) {
			burst_len_ms = pkt_now - burst_start_ms;	// this burst ended
			if (burst_len_ms > burst_longest_ms) {
				burst_longest_ms = burst_len_ms;
			}
		}
		tone_run = 0;	// too few sign changes, or unevenly spaced: noise
		return;
	}
	tone_any++;
	uint32_t hz = (uint32_t)(4000ull * (cnt - 1u) / (last - first));	// 8 kHz audio
	if (tone_run == 0) {	// a burst starts: how long after the receiver came back
		burst_start_ms = pkt_now;
		burst_dt_ms = listen_ms != 0 ? pkt_now - listen_ms : 0;
	}
	if (++tone_run > tone_run_max) {
		tone_run_max = tone_run;
	}
	if (tone_run == 8) {
		tone_runs_full++;	// 64 ms of tone in a row: a frame's worth, not a fragment
	}

	if (hz >= 900) {
		tone_hi++;
	}
	if (hz / 200u < sizeof tone_hist / sizeof tone_hist[0]) {
		tone_hist[hz / 200u]++;
	}
	if (hz >= 1000 && hz <= 1450) {
		tone_mark++;	// 1200 Hz
	} else if (hz >= 1950 && hz <= 2500) {
		tone_space++;	// 2200 Hz
	}
	if (tone_mark != 0 || tone_space != 0) {
		rec_hold_until = pkt_now + 15000u;	// 15 s for the debug link to read the packet out
	}
}

void pkt_rx_audio(const int16_t *s, size_t n)
{
	if (!pkt.enabled) {
		return;	// no terminal on the channel: leave the receive path alone
	}
	tone_samples += (uint32_t)n;
	bool record = (int32_t)(pkt_now - rec_hold_until) >= 0;
	for (size_t i = 0; i < n; i++) {
		if (record) {
			rx_rec[rx_rec_pos & (PKT_REC_SAMPLES - 1u)] = s[i];
			rx_rec_pos++;
		}
		tone_buf[tone_n++] = s[i];
		if (tone_n == sizeof tone_buf / sizeof tone_buf[0]) {
			tone_n = 0;
			tone_piece(tone_buf);
		}
	}
}

void pkt_rx_listen_started(uint32_t now_ms)
{
	listen_ms = now_ms != 0 ? now_ms : 1u;	// 0 means no receiver yet
}

void pkt_rx_census(uint32_t *ksamples, uint32_t *tonal, uint32_t *top_hz, uint32_t *second_hz, uint32_t *hi,
		   uint32_t *mark, uint32_t *space, uint32_t *run_max, uint32_t *runs_full, uint32_t *dt_ms,
		   uint32_t *len_ms)
{
	uint16_t best = 0, next = 0;
	uint8_t bin = 0, bin2 = 0;
	for (uint8_t i = 0; i < sizeof tone_hist / sizeof tone_hist[0]; i++) {
		if (tone_hist[i] > best) {
			next = best;
			bin2 = bin;
			best = tone_hist[i];
			bin = i;
		} else if (tone_hist[i] > next) {
			next = tone_hist[i];
			bin2 = i;
		}
		tone_hist[i] = 0;
	}
	*ksamples = tone_samples / 1000u;
	*tonal = tone_any;
	*top_hz = best != 0 ? (uint32_t)bin * 200u + 100u : 0;
	*second_hz = next != 0 ? (uint32_t)bin2 * 200u + 100u : 0;
	*hi = tone_hi;
	*mark = tone_mark;
	*space = tone_space;
	*run_max = tone_run_max;
	*runs_full = tone_runs_full;
	*dt_ms = burst_dt_ms;
	*len_ms = burst_longest_ms;
	burst_longest_ms = 0;
	tone_samples = 0;
	tone_any = 0;
	tone_hi = 0;
	tone_mark = 0;
	tone_space = 0;
	tone_run_max = 0;
	tone_runs_full = 0;
}

void pkt_screen_note(const char *s)
{
	LOCK();
	scr_line(s);
	UNLOCK();
}

// --- Public: the stations heard ---

uint8_t pkt_heard_count(void)
{
	LOCK();
	uint8_t n = pkt.heard_n;
	UNLOCK();
	return n;
}

bool pkt_heard_get(uint8_t i, pkt_heard_t *out, uint32_t now_ms)
{
	bool ok = false;
	LOCK();
	if (i < pkt.heard_n) {
		memset(out, 0, sizeof(*out));
		memcpy(out->call, pkt.heard[i].text, sizeof out->call);
		out->frames = pkt.heard[i].frames;
		out->age_ms = now_ms - pkt.heard[i].last_ms;
		out->saved = pkt.heard[i].last_ms == 0;	// loaded from the store: heard before this power cycle
		ok = true;
	}
	UNLOCK();
	return ok;
}

void pkt_heard_forget(const char *call)
{
	LOCK();
	for (uint8_t i = 0; i < pkt.heard_n; i++) {
		if (strcmp(pkt.heard[i].text, call) == 0) {
			heard_remove(i);
			break;
		}
	}
	UNLOCK();
}

void pkt_heard_clear(void)
{
	LOCK();
	pkt.heard_n = 0;
	pkt.heard_seq++;
	UNLOCK();
}

uint32_t pkt_heard_seq(void)
{
	return pkt.heard_seq;	// one 32-bit read: the poll only compares it
}

// The list as the settings store keeps it: the calls and their frame counts, newest first
uint8_t pkt_heard_export(char calls[][PKT_HEARD_CALL], uint8_t *frames, uint8_t max)
{
	uint8_t n = 0;

	LOCK();
	for (uint8_t i = 0; i < pkt.heard_n && n < max; i++, n++) {
		memset(calls[n], 0, PKT_HEARD_CALL);
		memcpy(calls[n], pkt.heard[i].text, PKT_HEARD_CALL - 1u);
		frames[n] = pkt.heard[i].frames > 255u ? 255u : (uint8_t)pkt.heard[i].frames;
	}
	UNLOCK();
	return n;
}

// A saved list back at power on. The age is not kept: it starts again from this power cycle
void pkt_heard_import(const char calls[][PKT_HEARD_CALL], const uint8_t *frames, uint8_t n)
{
	LOCK();
	pkt.heard_n = 0;
	for (uint8_t i = n < PKT_HEARD ? n : (uint8_t)PKT_HEARD; i-- > 0;) {	// oldest first: each goes in front
		char text[PKT_HEARD_CALL];

		memcpy(text, calls[i], sizeof text);
		text[sizeof text - 1u] = '\0';
		if (text[0] == '\0') {
			continue;	// an unused entry
		}
		heard_put(text, frames[i], 0);
	}
	pkt.heard_seq = 0;	// what was just loaded is what the store holds: no save for it
	UNLOCK();
}

// --- Public: the mailbox ---

uint8_t pkt_mail_count(void)
{
	LOCK();
	uint8_t n = msg_count(false);
	UNLOCK();
	return n;
}

bool pkt_mail_get(uint8_t i, pkt_msg_t *out)
{
	bool ok = false;
	LOCK();
	uint8_t k = msg_find(i, false);
	if (k < PKT_MAIL) {
		memset(out, 0, sizeof(*out));
		memcpy(out->call, pkt.msg[k].call, sizeof out->call);
		memcpy(out->text, pkt.msg[k].text, sizeof out->text);
		ok = true;
	}
	UNLOCK();
	return ok;
}

void pkt_mail_clear(void)
{
	LOCK();
	for (uint8_t i = pkt.msg_n; i-- > 0;) {
		if (!pkt.msg_out[i]) {
			msg_remove(i);
		}
	}
	UNLOCK();
}

void pkt_mail_forget(uint8_t i)
{
	LOCK();
	uint8_t k = msg_find(i, false);
	if (k < PKT_MAIL) {
		msg_remove(k);
	}
	UNLOCK();
}

bool pkt_mail_forget_match(bool out, const char *call, const char *text)
{
	bool ok = false;
	LOCK();
	for (uint8_t i = 0; i < pkt.msg_n; i++) {
		if (pkt.msg_out[i] == out && strcmp(pkt.msg[i].call, call) == 0 && strcmp(pkt.msg[i].text, text) == 0) {
			msg_remove(i);
			ok = true;
			break;
		}
	}
	UNLOCK();
	return ok;
}

uint32_t pkt_mail_seq(void)
{
	return pkt.mail_seq;	// one 32-bit read: the poll only compares it
}

// The mailbox as the settings store keeps it: the calls, the texts and which box each is in, newest first
uint8_t pkt_mail_export(char calls[][PKT_MAIL_CALL], char texts[][PKT_MAIL_TEXT + 1], uint8_t *outs, uint8_t max)
{
	uint8_t n = 0;
	LOCK();
	for (uint8_t i = 0; i < pkt.msg_n && n < max; i++, n++) {
		memset(calls[n], 0, PKT_MAIL_CALL);
		memcpy(calls[n], pkt.msg[i].call, PKT_MAIL_CALL - 1u);
		memcpy(texts[n], pkt.msg[i].text, PKT_MAIL_TEXT + 1u);
		outs[n] = pkt.msg_out[i] ? 1u : 0u;
	}
	UNLOCK();
	return n;
}

// Saved mail back at power on
void pkt_mail_import(const char calls[][PKT_MAIL_CALL], const char texts[][PKT_MAIL_TEXT + 1], const uint8_t *outs,
		     uint8_t n)
{
	LOCK();
	pkt.msg_n = 0;
	outbox_unmark();
	for (uint8_t i = n < PKT_MAIL ? n : (uint8_t)PKT_MAIL; i-- > 0;) {	// oldest first: each goes in front
		char call[PKT_MAIL_CALL];
		char text[PKT_MAIL_TEXT + 1];
		memcpy(call, calls[i], sizeof call);
		call[sizeof call - 1u] = '\0';
		memcpy(text, texts[i], sizeof text);
		text[sizeof text - 1u] = '\0';	// a full field has no NUL of its own
		if (text[0] == '\0') {
			continue;	// an unused entry
		}
		msg_put(call, text, outs[i] != 0);
	}
	pkt.mail_seq = 0;	// what was just loaded is what the store holds: no save for it
	UNLOCK();
}

// --- Public: the outbox ---

uint8_t pkt_outbox_count(void)
{
	LOCK();
	uint8_t n = msg_count(true);
	UNLOCK();
	return n;
}

bool pkt_outbox_get(uint8_t i, pkt_msg_t *out)
{
	bool ok = false;
	LOCK();
	uint8_t k = msg_find(i, true);
	if (k < PKT_MAIL) {
		memset(out, 0, sizeof(*out));
		memcpy(out->call, pkt.msg[k].call, sizeof out->call);
		memcpy(out->text, pkt.msg[k].text, sizeof out->text);
		out->out = true;
		ok = true;
	}
	UNLOCK();
	return ok;
}

void pkt_outbox_put(const char *call, const char *text)
{
	LOCK();
	msg_put(call, text, true);
	UNLOCK();
}

void pkt_outbox_forget(uint8_t i)
{
	LOCK();
	uint8_t k = msg_find(i, true);
	if (k < PKT_MAIL) {
		msg_remove(k);
	}
	UNLOCK();
}

void pkt_outbox_clear(void)
{
	LOCK();
	for (uint8_t i = pkt.msg_n; i-- > 0;) {
		if (pkt.msg_out[i]) {
			msg_remove(i);
		}
	}
	UNLOCK();
}

void pkt_get_status(pkt_status_t *out)
{
	LOCK();
	memset(out, 0, sizeof(*out));
	out->enabled = pkt.enabled;
	out->state = pkt.link[0].state;
	if (pkt.link[0].state != LNK_FREE) {
		addr_text(&pkt.link[0].peer, out->peer, sizeof out->peer);
	}
	out->node_active = pkt.node_conn;
	out->uptime_ms = pkt.enabled && pkt.enabled_ms != 0 ? pkt_now - pkt.enabled_ms : 0;
	out->rx_frames = pkt.rx_frames;
	out->tx_frames = pkt.tx_frames;
	out->connects = pkt.connects;
	out->retries = pkt.retries;
	UNLOCK();
}

// --- Public: the radio task ---

bool pkt_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	if (!ax25_decode(frame, n, &f) || !ax25_addr_equal(&f.dst, &pkt.me)) {
		return false;
	}
	if (pkt.cfg.tnc_on) {
		return false;	// the USB TNC owns the modem
	}
	bool is_i = (f.control & 0x01u) == 0u;
	bool is_s = (f.control & 0x03u) == 0x01u;
	bool is_u = (f.control & 0x03u) == 0x03u;
	if (is_u && (uint8_t)(f.control & 0xEFu) == PKT_UI) {
		// APRS keeps UI frames, but the station is still heard on the terminal's channel: the connect list keeps it
		if (pkt.enabled) {
			LOCK();
			heard_touch(&f.src, now_ms);
			UNLOCK();
		}
		return false;
	}
	if (!pkt.enabled) {
		return false;
	}
	link_t *l;
	LOCK();			// the link table, before find_peer reads it
	heard_touch(&f.src, now_ms);	// a station that talks to us goes to the top of the connect list
	l = find_peer(&f.src);
	if (is_u) {
		uint8_t kind = (uint8_t)(f.control & 0xEFu);
		if (kind == PKT_SABM) {
			if (l == NULL && pkt.link[0].state == LNK_FREE && pkt.cfg.node_on) {
				l = &pkt.link[0];
				memset(l, 0, sizeof(*l));
				l->peer = f.src;
				l->il2p = pkt.rx_il2p;	// answer in the caller's format: the two ports
				pkt.node_conn = true;
				pkt.cmd_len = 0;
				pkt.mail_len = 0;	// the caller's message starts empty
				pkt.mail[0] = '\0';
				send_u(l, (uint8_t)(PKT_UA | PKT_PF), false);
				connected(l);
				node_landing(now_ms);	// a caller reads a landing page, not a blank screen
			} else if (l == NULL) {
				send_dm(&f.src, pkt.rx_il2p);
			} else if (l->state == LNK_CALLING) {
				// Both sides called each other: the caller's SABM completes the link from our side too
				out_clear();
				pkt.tx_active = false;
				pkt.tx_pos = pkt.tx_len = 0;
				send_u(l, (uint8_t)(PKT_UA | PKT_PF), false);
				connected(l);
			} else if (pkt.node_conn) {
				// A retried SABM from the node caller (our UA or first page frames were lost): answer again and start the page
				// over, so the caller sees the same landing page a new connect gets. Frames still queued for the old link go first
				out_clear();
				pkt.tx_active = false;
				pkt.tx_pos = pkt.tx_len = 0;
				send_u(l, (uint8_t)(PKT_UA | PKT_PF), false);
				link_establish(l);
				pkt.cmd_len = 0;
				pkt.mail_len = 0;	// the caller's message starts empty
				pkt.mail[0] = '\0';
				node_landing(now_ms);
			} else {
				// A retried SABM on the operator's own link: answer it and reset our sequence state
				out_clear();
				pkt.tx_active = false;
				pkt.tx_pos = pkt.tx_len = 0;
				send_u(l, (uint8_t)(PKT_UA | PKT_PF), false);
				link_establish(l);
			}
			UNLOCK();
			return true;
		}
		if (kind == PKT_DISC) {
			if (l != NULL) {
				bool node = pkt.node_conn;
				if (node) {
					scr_line("*** Disconnected");	// an operator session says it in free_link, once
				}
				free_link(l);		// drops queued frames first, then the UA is queued
				send_u(l, (uint8_t)(PKT_UA | PKT_PF), false);
			}
			UNLOCK();
			return true;
		}
		if (kind == PKT_UA) {
			if (l != NULL && l->state == LNK_CALLING) {
				out_clear();	// no retried SABM leaves after the link is up
				connected(l);
			} else if (l != NULL && l->state == LNK_RELEASING) {
				free_link(l);
			}
			UNLOCK();
			return true;
		}
		if (kind == PKT_DM) {
			if (l != NULL) {
				scr_line("*** Busy / refused");
				free_link(l);
			}
			UNLOCK();
			return true;
		}
		UNLOCK();
		return true;
	}

	pkt.rx_frames++;
	if (l == NULL) {
		if (is_i) {
			send_dm(&f.src, pkt.rx_il2p);
		}
		UNLOCK();
		return true;
	}

	if (is_i) {
		if (l->state != LNK_CONNECTED) {
			UNLOCK();
			return true;	// calling or releasing: no data can be taken
		}
		if (page_disc) {
			ack_to(l, i_nr(f.control), now_ms);
			UNLOCK();
			return true;	// closing: take the ACK, ignore the data and send no RR
		}
		uint8_t ns = i_ns(f.control);
		uint8_t nr = i_nr(f.control);
		uint8_t p = pf(f.control);
		ack_to(l, nr, now_ms);
		if (ns == l->vr) {
			if (f.info_len != 0) {
				data_in(f.info, f.info_len, now_ms);
			}
			l->vr = (uint8_t)((l->vr + 1) & 0x07u);
		}
		if (l->state == LNK_CONNECTED && !page_disc) {	// /EX and /BYE start the release inside data_in
			send_s(l, PKT_RR, l->vr, p);
			tx_pump(l, now_ms);	// the incoming frame's nr may have freed a slot for the pending line
		}
		UNLOCK();
		return true;
	}
	if (is_s) {
		ack_to(l, i_nr(f.control), now_ms);
		if (pf(f.control) != 0) {
			send_s(l, PKT_RR, l->vr, 1);
		}
		tx_pump(l, now_ms);
	}
	UNLOCK();
	return true;
}

// The node's ID beacon: a UI frame to BEACON with the operator's text, in the format the terminal uses
static void beacon_send(void)
{
	ax25_addr_t dst;
	if (!ax25_addr_parse("BEACON", 6, &dst)) {
		return;
	}
	size_t n = strlen(pkt.cfg.beacon_text);
	if (n > PKT_BEACON_TEXT) {
		n = PKT_BEACON_TEXT;
	}
	uint8_t frame[AX25_FRAME_MAX];
	size_t len = enc(&dst, &pkt.me, PKT_UI, PKT_PID_NONE, (const uint8_t *)pkt.cfg.beacon_text, n, true, frame,
			 sizeof frame);
	if (len != 0) {
		queue_frame(frame, len, pkt.cfg.il2p);
	}
}

void pkt_tick(uint32_t now_ms)
{
	pkt_now = now_ms;
	if (!pkt.enabled) {
		return;
	}
	LOCK();
	if (pkt.enabled_ms == 0) {
		pkt.enabled_ms = now_ms;
		pkt.beacon_ms = now_ms + (uint32_t)pkt.cfg.beacon_min * 60000u;
	}
	if (pkt.cfg.tnc_on) {
		UNLOCK();
		return;	// the USB TNC has the air: no link timers, page or beacon from here
	}
	if (!pkt.stopping) {
		for (uint8_t i = 0; i < PKT_LINKS; i++) {
			link_t *l = &pkt.link[i];
			if (l->state == LNK_FREE || !l->t1_armed) {
				continue;
			}
			if ((int32_t)(now_ms - l->t1_ms) < 0) {
				continue;
			}
			l->retries++;
			pkt.retries++;
			if (l->retries > pkt.cfg.n2) {
				scr_line("*** Link timeout");
				free_link(l);
				continue;
			}
			if (l->state == LNK_CALLING || l->state == LNK_RELEASING) {
				if (l->u_len != 0) {
					queue_frame(l->u, l->u_len, l->il2p);
				}
			} else {
				for (uint8_t k = 0; k < l->nslots; k++) {
					queue_frame(l->unacked[k].data, l->unacked[k].len, l->il2p);
				}
			}
			l->t1_ms = now_ms + PKT_T1_MS;
		}
		node_pump(now_ms);	// the node's page: the next line goes when the window has room
		tx_pump(&pkt.link[0], now_ms);	// and the rest of an operator's line
		if (pkt.cfg.beacon_on && pkt.cfg.beacon_min != 0 && (int32_t)(now_ms - pkt.beacon_ms) >= 0) {
			beacon_send();
			pkt.beacon_ms = now_ms + (uint32_t)pkt.cfg.beacon_min * 60000u;
		}
	}
	UNLOCK();
}

// A frame is still waiting in the packet send queue (not yet handed to the modem)
bool pkt_out_pending(void)
{
	LOCK();
	bool p = pkt.out_n != 0 || pkt.out_held;
	UNLOCK();
	return p;
}

// The radio poll takes one assembled frame per pass for the APRS engine. The front frame stays in the ring until the
// next call: the ring does not shift under the pointer the caller was given, and a frame queued meanwhile goes behind
// it. The next take lets it go; a retry just marks it as still waiting at the front
bool pkt_out_take(const uint8_t **frame, size_t *n, bool *il2p)
{
	bool any = false;
	LOCK();
	if (pkt.out_held) {
		// The frame handed out last time reached the engine: it leaves the ring now
		for (uint8_t i = 1; i < pkt.out_n; i++) {
			memmove(pkt.out[i - 1], pkt.out[i], pkt.out_len[i]);
			pkt.out_len[i - 1] = pkt.out_len[i];
			pkt.out_il2p[i - 1] = pkt.out_il2p[i];
		}
		pkt.out_n--;
		pkt.out_held = false;
	}
	if (pkt.out_n != 0) {
		*frame = pkt.out[0];
		*n = pkt.out_len[0];
		*il2p = pkt.out_il2p[0];
		pkt.out_held = true;
		any = true;
	}
	UNLOCK();
	return any;
}

// It did not reach the engine this time (its queue was full): keep it at the front for the next poll. If its link went
// away meanwhile (free_link cleared the ring), the frame is dropped alongside the rest of that link's frames
void pkt_out_retry(const uint8_t *frame, size_t n, bool il2p)
{
	(void)n;
	(void)il2p;
	LOCK();
	if (pkt.out_held && pkt.out_n != 0 && frame == pkt.out[0]) {
		pkt.out_held = false;	// it never left the front
	}
	UNLOCK();
}

// The receive path says which format the frame came in (aprs_ax25.c and packet_il2p.c)
void pkt_rx_format(bool il2p)
{
	pkt.rx_il2p = il2p;
}

#endif
