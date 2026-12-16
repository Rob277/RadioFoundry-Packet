// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
/*
 * Host test for the packet terminal's engine (core/packet/packet.c, docs/spec/packet.md): connected-mode AX.25 over the
 * radio. The far station is played here: the test builds AX.25 frames with an encoder of its own, so a fault in the
 * engine's encoder cannot hide itself, and feeds them to pkt_rx_frame.
 *
 * Covered: a connect (SABM, UA), a window of I frames (k = 2, and the third line refused), a retransmit when T1 runs
 * out, a received frame shown on the terminal screen with its RR answer, an ack that opens the window again, a
 * disconnect (DISC, UA), the stations heard behind the connect list, and the node's landing page and mailbox.
 *
 *   make -C tests/host packetTest && ./packetTest
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include "packet/packet.h"
#include "aprs/ax25.h"
#include "aprs/hdlc.h"

// The IL2P wiring needs the modem and the engine, which this test does not build (packet_il2p.c): the format stays
// AX.25 here and the frames are the ones the engine queues
void pkt_il2p_set(bool enable) { (void)enable; }
bool pkt_il2p(void) { return false; }

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

#define ME "N0TST-1"
#define PEER "PEER-2"

// The settings store's copy (packet_radio.c has the real one): it must hear every change
static pkt_cfg_t stored;
static bool store_called;

static void store(const pkt_cfg_t *c, uint32_t now_ms)
{
	(void)now_ms;
	stored = *c;
	store_called = true;
}

typedef struct {
	uint8_t b[AX25_FRAME_MAX];
	size_t n;
} sent_t;

static sent_t sent[8];
static bool sent_il2p[8];
static int sent_n;

static void drain(void)
{
	const uint8_t *f;
	size_t n;
	sent_n = 0;
	bool il2p;
	while (sent_n < (int)(sizeof sent / sizeof sent[0]) && pkt_out_take(&f, &n, &il2p)) {
		memcpy(sent[sent_n].b, f, n);
		sent[sent_n].n = n;
		sent_il2p[sent_n] = il2p;
		sent_n++;
	}
}

// Address 14 has the control byte, 15 the PID of an I frame, 16 the first information byte
static uint8_t ctl(int i) { return sent[i].b[14]; }

// --- The far station's encoder ---

static void put_addr(uint8_t *out, const char *call, bool last, bool command)
{
	char base[6] = { ' ', ' ', ' ', ' ', ' ', ' ' };
	const char *dash = strchr(call, '-');
	size_t n = dash != NULL ? (size_t)(dash - call) : strlen(call);
	if (n > sizeof base) {
		n = sizeof base;
	}
	memcpy(base, call, n);
	unsigned ssid = dash != NULL ? (unsigned)atoi(dash + 1) : 0u;
	for (unsigned i = 0; i < sizeof base; i++) {
		out[i] = (uint8_t)((uint8_t)base[i] << 1);
	}
	out[6] = (uint8_t)(0x60u | ((ssid & 15u) << 1) | (command ? 0x80u : 0u) | (last ? 1u : 0u));
}

static size_t frame(uint8_t *out, const char *dst, const char *src, uint8_t control, bool pid, const char *info)
{
	size_t n = strlen(info);
	put_addr(out, dst, false, true);  // a command frame: the destination has C, the source is last
	put_addr(out + AX25_ADDR_BYTES, src, true, false);
	out[2 * AX25_ADDR_BYTES] = control;
	size_t k = 2u * AX25_ADDR_BYTES + 1u;
	if (pid) {
		out[k++] = 0xF0u;
	}
	memcpy(out + k, info, n);
	return k + n;
}

static uint8_t i_ctrl(unsigned ns, unsigned nr) { return (uint8_t)(((nr & 7u) << 5) | ((ns & 7u) << 1)); }

// A supervisory frame is 17 bytes: two addresses, a control and an FCS, with no PID. The decoder wanted 18 and dropped it
// before the FCS was read, so every UA the node answered a SABM with was thrown away and a connect over the air never came
// up (the terminal said "Link timeout" while the node's UA was on the air). The same 17 bytes through our own encoder and
// our own decoder, which is what the radio's receiver does with the audio
static void test_hdlc_supervisory(void)
{
	static uint8_t tones[(2u * AX25_ADDR_BYTES + 1u + 2u + 16u) * 8u];
	uint8_t f[2u * AX25_ADDR_BYTES + 1u];
	put_addr(f, ME, false, false);
	put_addr(f + AX25_ADDR_BYTES, PEER, true, false);
	f[2u * AX25_ADDR_BYTES] = 0x73u;	// UA, final
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof tones);
	CHECK(hdlc_enc_flags(&e, 4), "the flags fit");
	CHECK(hdlc_enc_frame(&e, f, sizeof f), "the 17-byte frame fits");
	CHECK(hdlc_enc_flags(&e, 2), "the tail flags fit");
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	size_t got = 0, nbytes = 0;
	for (uint32_t i = 0; i < e.nbits; i++) {
		size_t r = hdlc_dec_bit(&d, hdlc_tone_bit(tones, i));
		if (r != 0) {
			got++;
			nbytes = r;
		}
	}
	CHECK(got == 1, "one supervisory frame comes back (%zu)", got);
	CHECK(nbytes == sizeof f, "with its addresses and control only (%zu bytes)", nbytes);
	CHECK(d.fcs_errors == 0, "and no FCS error (%u)", (unsigned)d.fcs_errors);
}

int main(void)
{
	static uint8_t f[AX25_FRAME_MAX];
	pkt_cfg_t cfg;

	test_hdlc_supervisory();
	pkt_status_t st;
	size_t n;

	// The placeholder is not a callsign: nothing goes on the air under it
	{
		pkt_cfg_t d;
		pkt_cfg_defaults(&d);
		CHECK(!pkt_cfg_valid(&d), "the default callsign is refused");
		pkt_cfg_normalize(&d);
		CHECK(d.txdelay == PKT_TXDELAY && d.paclen == PKT_INFO_MAX && d.n2 == PKT_N2,
		      "TX delay, paclen and retries take the defaults (%u %u %u)", d.txdelay, d.paclen, d.n2);
	}

	pkt_cfg_defaults(&cfg);
	strcpy(cfg.call, "N0TST");
	cfg.ssid = 1;
	cfg.freq_hz = 145100000u;
	pkt_init();
	pkt_set_store(store);
	CHECK(!store_called, "no store write before a setting changes");
	pkt_set_config(&cfg, 0);
	CHECK(store_called, "a setting change reaches the store");
	CHECK(strcmp(stored.call, "N0TST") == 0 && stored.ssid == 1 && stored.freq_hz == cfg.freq_hz,
	      "with the callsign, SSID and channel (%s-%u)", stored.call, stored.ssid);
	CHECK(!pkt_enabled(), "the terminal starts off");
	CHECK(pkt_set_enabled(true), "it can be turned on");

	// --- A connect: SABM out, UA in ---
	drain();
	CHECK(sent_n == 0, "nothing goes out unasked (%d)", sent_n);
	CHECK(pkt_connect(PEER, 1000), "connect accepted");
	drain();
	CHECK(sent_n == 1, "one frame for the connect (%d)", sent_n);
	CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x2Fu, "it is a SABM (%02x)", sent_n ? ctl(0) : 0);
	CHECK(sent_n == 1 && sent[0].n == 2u * AX25_ADDR_BYTES + 1u, "and it has no PID (%zu bytes)", sent_n ? sent[0].n : 0);
	pkt_get_status(&st);
	CHECK(st.state == 1, "calling (%u)", st.state);
	CHECK(strcmp(st.peer, PEER) == 0, "peer %s", st.peer);

	pkt_tick(1000 + PKT_T1_MS - 1u);
	drain();
	CHECK(sent_n == 0, "no retransmit before T1 (%d)", sent_n);
	pkt_tick(1000 + PKT_T1_MS);
	drain();
	CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x2Fu, "the SABM again at T1 (%d)", sent_n);
	pkt_get_status(&st);
	CHECK(st.retries == 1, "the retry is counted (%u)", st.retries);

	n = frame(f, ME, PEER, 0x63u, false, ""); // UA
	CHECK(pkt_rx_frame(f, n, 1100), "the UA is taken by the terminal");
	pkt_get_status(&st);
	CHECK(st.state == 2, "connected (%u)", st.state);
	CHECK(st.connects == 1, "one connect (%u)", st.connects);

	// --- A window of I frames: two go out, the third waits ---
	CHECK(pkt_send_line("A", 1, 2000), "the first line");
	drain();
	CHECK(sent_n == 1, "one I frame (%d)", sent_n);
	CHECK(sent_n == 1 && ctl(0) == i_ctrl(0, 0), "ns 0 (%02x)", sent_n ? ctl(0) : 0);
	CHECK(sent_n == 1 && sent[0].n == 2u * AX25_ADDR_BYTES + 4u && sent[0].b[15] == 0xF0u,
	      "a PID, the line and its CR (%zu)", sent_n ? sent[0].n : 0);
	CHECK(sent_n == 1 && sent[0].b[16] == 'A', "the byte is A");
	CHECK(sent_n == 1 && sent[0].b[17] == '\r', "and a CR ends the line (%02x)", sent_n ? sent[0].b[17] : 0);
	CHECK(pkt_send_line("B", 1, 2000), "the second line");
	drain();
	CHECK(sent_n == 1 && ctl(0) == i_ctrl(1, 0), "ns 1 (%02x)", sent_n ? ctl(0) : 0);
	CHECK(!pkt_send_line("C", 1, 2000), "the third line waits: k = %d", PKT_WINDOW);
	drain();
	CHECK(sent_n == 0, "and nothing goes out for it (%d)", sent_n);

	// --- T1: both unacked frames again ---
	pkt_tick(2000 + PKT_T1_MS - 1u);
	drain();
	CHECK(sent_n == 0, "nothing at T1 - 1 ms (%d)", sent_n);
	pkt_tick(2000 + PKT_T1_MS);
	drain();
	CHECK(sent_n == 2, "both frames again at T1 (%d)", sent_n);
	CHECK(sent_n == 2 && ctl(0) == i_ctrl(0, 0) && ctl(1) == i_ctrl(1, 0),
	      "the same sequence numbers (%02x %02x)", sent_n > 0 ? ctl(0) : 0, sent_n > 1 ? ctl(1) : 0);
	pkt_get_status(&st);
	CHECK(st.retries == 2, "two retries counted (%u)", st.retries);

	// --- A frame in, shown on the terminal's screen, answered with RR ---
	n = frame(f, ME, PEER, i_ctrl(0, 0), true, "HI");
	CHECK(pkt_rx_frame(f, n, 6000), "the I frame is taken");
	{
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen(screen, sizeof screen);
		CHECK(strstr(screen, "HI") != NULL, "it is on the terminal's screen");
	}
	drain();
	CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0x0Fu) == 0x01u, "an RR answers it (%02x)", sent_n ? ctl(0) : 0);
	pkt_get_status(&st);
	CHECK(st.rx_frames == 1, "one frame received (%u)", st.rx_frames);

	// --- An ack frees the first slot: the waiting line goes out ---
	n = frame(f, ME, PEER, (uint8_t)((1u << 5) | 0x01u), false, ""); // RR, nr 1
	CHECK(pkt_rx_frame(f, n, 7000), "the RR is taken");
	CHECK(pkt_send_line("C", 1, 7000), "the acked slot is free again");
	drain();
	CHECK(sent_n == 1 && ctl(0) == i_ctrl(2, 1), "ns 2, nr 1 (%02x)", sent_n ? ctl(0) : 0);	// nr: the next we expect
	CHECK(sent_n == 1 && sent[0].b[16] == 'C', "the byte is C");

	// --- An ack outside the window is ignored: it cannot free a frame we never sent ---
	n = frame(f, ME, PEER, (uint8_t)((4u << 5) | 0x01u), false, ""); // RR, nr 4: va is 1, two frames are out
	CHECK(pkt_rx_frame(f, n, 7000), "the out-of-range RR is taken");
	CHECK(!pkt_send_line("D", 1, 7000), "it did not free a slot");
	n = frame(f, ME, PEER, (uint8_t)((3u << 5) | 0x01u), false, ""); // RR, nr 3: both frames
	CHECK(pkt_rx_frame(f, n, 7000), "the valid RR is taken");
	CHECK(pkt_send_line("D", 1, 7000), "both slots are free");
	drain();
	CHECK(sent_n == 1 && ctl(0) == i_ctrl(3, 1), "ns 3, nr 1 (%02x)", sent_n ? ctl(0) : 0);

	// --- A disconnect: DISC out, UA in ---
	pkt_disconnect(9000);
	drain();
	CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x43u, "a DISC (%02x)", sent_n ? ctl(0) : 0);
	pkt_get_status(&st);
	CHECK(st.state == 3, "releasing (%u)", st.state);
	CHECK(!pkt_send_line("X", 1, 9000), "no line goes out while the link closes");
	n = frame(f, ME, PEER, 0x63u, false, "");
	CHECK(pkt_rx_frame(f, n, 9100), "the UA is taken");
	pkt_get_status(&st);
	CHECK(st.state == 0, "idle again (%u)", st.state);
	{
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen(screen, sizeof screen);
		CHECK(strstr(screen, "*** Disconnected") != NULL, "the screen says the session ended");
	}
	CHECK(st.peer[0] == '\0', "no peer left (%s)", st.peer);
	CHECK(!pkt_send_line("X", 1, 9200), "nothing can be sent now");

	// --- Paclen: a long line goes out as more than one frame ---
	cfg.paclen = 32;
	pkt_set_config(&cfg, 9300);
	CHECK(pkt_connect(PEER, 9400), "connect again");
	drain();
	n = frame(f, ME, PEER, 0x63u, false, "");
	CHECK(pkt_rx_frame(f, n, 9500), "connected again");
	{
		char line[60];
		memset(line, 'x', sizeof line);
		CHECK(pkt_send_line(line, sizeof line, 9600), "a 60 byte line");
		drain();
		CHECK(sent_n == 2, "two frames at paclen 32 (%d)", sent_n);
		CHECK(sent_n == 2 && sent[0].n == 2u * AX25_ADDR_BYTES + 2u + 32u,
		      "the first holds 32 bytes (%zu)", sent_n > 0 ? sent[0].n : 0);
		CHECK(sent_n == 2 && sent[1].n == 2u * AX25_ADDR_BYTES + 2u + 28u + 1u,
		      "the second the rest and its CR (%zu)", sent_n > 1 ? sent[1].n : 0);
		// A line longer than the window carries waits for an ack, as typing always has: paclen sets the frame, k the
		// frames on the air at once
		CHECK(!pkt_send_line(line, 70, 9700), "70 bytes wait for an ack at k = %d", PKT_WINDOW);
	}

	// --- Word wrap: a full row breaks at its last space, so a word stays whole on one row ---
	{
		pkt_screen_clear();
		n = frame(f, ME, PEER, i_ctrl(0, 2), true, "the quick brown fox jumps over the lazy dog and the node says 73");
		CHECK(pkt_rx_frame(f, n, 9800), "a long line is taken");
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen(screen, sizeof screen);
		const size_t w = PKT_SCREEN_COLS + 1u;
		CHECK(strncmp(screen, "the quick brown fox jumps", 25) == 0, "row 0 ends at a space: %.27s", screen);
		CHECK(strncmp(screen + w, "over the lazy dog and the", 25) == 0, "the word goes on row 1: %.27s", screen + w);
		CHECK(strncmp(screen + 2u * w, "node says 73", 12) == 0, "and the rest on row 2: %.27s", screen + 2u * w);
	}

	// --- A line end: a node sends a CR alone, and a CR LF is still one break ---
	{
		pkt_screen_clear();
		n = frame(f, ME, PEER, i_ctrl(1, 2), true, "one\rtwo\r\nthree");
		CHECK(pkt_rx_frame(f, n, 9900), "a line ended with a CR is taken");
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen(screen, sizeof screen);
		const size_t w = PKT_SCREEN_COLS + 1u;
		CHECK(strncmp(screen, "one", 3) == 0, "the first line: %.27s", screen);
		CHECK(strncmp(screen + w, "two", 3) == 0, "the CR alone ends it: %.27s", screen + w);
		CHECK(strncmp(screen + 2u * w, "three", 5) == 0, "a CR LF is one break: %.27s", screen + 2u * w);
	}

	// --- An empty line: its CR goes out, so a node's prompt answers it ---
	{
		drain();
		CHECK(pkt_send_line("", 0, 9950), "an empty line is sent");
		drain();
		CHECK(sent_n == 1 && sent[0].n == 2u * AX25_ADDR_BYTES + 3u && sent[0].b[16] == '\r',
		      "one frame with a CR alone (%zu)", sent_n ? sent[0].n : 0);
	}

	// --- The screen's history: a long answer is read by scrolling back, and new text returns to the newest ---
	{
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		const size_t w = PKT_SCREEN_COLS + 1u;
		pkt_screen_clear();
		for (char c = 'A'; c <= 'L'; c++) {
			char one[2] = {c, '\0'};
			pkt_screen_note(one);	// twelve lines, one per row, each ended with a CR
		}
		pkt_screen(screen, sizeof screen);
		CHECK(pkt_screen_view() == 0 && screen[0] == 'F', "the newest lines are the view (%.27s)", screen);
		pkt_screen_scroll(2);
		pkt_screen(screen, sizeof screen);
		CHECK(pkt_screen_view() == 2 && screen[0] == 'D', "two lines back: %.27s", screen);
		pkt_screen_scroll(20);	// past the oldest line the screen keeps: it stops there
		pkt_screen(screen, sizeof screen);
		CHECK(pkt_screen_view() == 5 && screen[0] == 'A', "the oldest the screen has: %.27s", screen);
		pkt_screen_note("M");
		pkt_screen(screen, sizeof screen);
		CHECK(pkt_screen_view() == 0 && screen[0] == 'G' && strncmp(screen + 6u * w, "M", 1) == 0,
		      "new text goes back to the newest: %.27s", screen);
	}

	// --- A long list (a BBS's whole help) is kept: the first line is still there after 40 more ---
	{
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen_clear();
		for (int i = 1; i <= 40; i++) {
			char line[8];
			snprintf(line, sizeof line, "L%02d", i);
			pkt_screen_note(line);
		}
		pkt_screen_scroll(40);	// all the way back: it stops at the oldest line kept
		pkt_screen(screen, sizeof screen);
		CHECK(strncmp(screen, "L01", 3) == 0 && pkt_screen_view() == 33, "the first of 40 lines is still there (%s, %u)",
		      screen, pkt_screen_view());
		pkt_screen_scroll(-40);
		pkt_screen(screen, sizeof screen);
		CHECK(pkt_screen_view() == 0, "and the newest is one call away (%u)", pkt_screen_view());
		CHECK(memcmp(screen + 6u * (PKT_SCREEN_COLS + 1u), "L40", 3) == 0, "the last line is at the bottom: %.27s",
		      screen + 6u * (PKT_SCREEN_COLS + 1u));
	}

	// --- The far end drops the link: the screen says it once ---
	{
		pkt_screen_clear();
		n = frame(f, ME, PEER, 0x43u, false, "");	// DISC, final
		CHECK(pkt_rx_frame(f, n, 10100), "the DISC is taken");
		pkt_get_status(&st);
		CHECK(st.state == 0, "the link is gone (%u)", st.state);
		char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
		pkt_screen(screen, sizeof screen);
		int seen = 0;
		for (const char *p = screen; (p = strstr(p, "*** Disconnected")) != NULL; p++) {
			seen++;
		}
		CHECK(seen == 1, "the screen says it once (%d)", seen);
		drain();
		CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x63u,
		      "and a UA goes back after the queued frames are cleared (%d, %02x)", sent_n, sent_n > 0 ? ctl(0) : 0);
	}

	// --- The stations heard: the connect list keeps who we called and who called us, newest first ---
	{
		pkt_heard_t h;
		CHECK(pkt_heard_count() == 1 && pkt_heard_get(0, &h, 9800) && strcmp(h.call, PEER) == 0,
		      "the station we called is kept (%u)", pkt_heard_count());
		CHECK(pkt_heard_get(0, &h, 9800) && h.frames != 0, "with the frames taken from it (%u)", h.frames);
		n = frame(f, ME, "OTHER-4", 0x3Fu, false, ""); // SABM, final
		CHECK(pkt_rx_frame(f, n, 9850), "a connect from another station is taken");
		drain();
		CHECK(pkt_heard_count() == 2, "two kept (%u)", pkt_heard_count());
		CHECK(pkt_heard_get(0, &h, 9900) && strcmp(h.call, "OTHER-4") == 0, "the newest is first (%s)", h.call);
		CHECK(pkt_heard_get(1, &h, 9900) && strcmp(h.call, PEER) == 0, "the older one follows (%s)", h.call);
		pkt_heard_forget("OTHER-4");
		CHECK(pkt_heard_count() == 1, "one forgotten (%u)", pkt_heard_count());
		pkt_heard_clear();
		CHECK(pkt_heard_count() == 0, "the list cleared (%u)", pkt_heard_count());

		// A UI frame stays APRS's, but the station that sent it is heard on the channel: the list keeps it too
		{
			char calls[PKT_HEARD][PKT_HEARD_CALL];
			uint8_t frames[PKT_HEARD];
			pkt_heard_t h2;

			n = frame(f, ME, "UI-7", 0x03u, true, "beacon");	// UI with a PID
			CHECK(!pkt_rx_frame(f, n, 9950), "a UI frame is left to APRS");
			CHECK(pkt_heard_count() == 1 && pkt_heard_get(0, &h2, 9950) && strcmp(h2.call, "UI-7") == 0,
			      "but its station is kept (%u)", pkt_heard_count());
			// The list as the settings store keeps it: out and back
			uint8_t k = pkt_heard_export(calls, frames, PKT_HEARD);
			CHECK(k == 1 && strcmp(calls[0], "UI-7") == 0, "exported (%u, %s)", k, calls[0]);
			pkt_heard_clear();
			pkt_heard_import(calls, frames, k);
			CHECK(pkt_heard_count() == 1 && pkt_heard_get(0, &h2, 9960) && strcmp(h2.call, "UI-7") == 0,
			      "imported back (%u)", pkt_heard_count());
			pkt_heard_clear();
		}
	}

	// --- The node: a caller reads a landing page and leaves one message in the mailbox ---
	{
		pkt_cfg_t nc = cfg;
		nc.node_on = true;
		nc.paclen = PKT_INFO_MAX;
		pkt_mail_clear();
		pkt_set_config(&nc, 20000);
		pkt_set_enabled(true);
		drain();
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 20100), "a caller's SABM is taken");
		pkt_get_status(&st);
		CHECK(st.state == 2 && st.node_active, "the caller has the link (%u, %u)", st.state, st.node_active);
		drain();
		// The UA, then the first two lines of the landing page: the window holds two I frames
		CHECK(sent_n == 3, "a UA and two lines of the landing page (%d)", sent_n);
		CHECK(sent_n == 3 && (uint8_t)(ctl(0) & 0xEFu) == 0x63u, "the UA comes first (%02x)", sent_n ? ctl(0) : 0);
		CHECK(sent_n == 3 && strncmp((const char *)sent[1].b + 16, "*** N0TST-1 mailbox", 19) == 0,
		      "the page names the box: %.19s", sent_n > 1 ? (const char *)sent[1].b + 16 : "");
		CHECK(sent_n == 3 && strncmp((const char *)sent[2].b + 16, "Welcome CALLER-5.", 17) == 0,
		      "and the caller: %.17s", sent_n > 2 ? (const char *)sent[2].b + 16 : "");
		// An ack frees both slots: the rest of the page follows
		n = frame(f, ME, "CALLER-5", (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 20200), "the caller's RR is taken");
		pkt_tick(20200);
		drain();
		// The RR has no poll bit, so it is not answered: the two lines are all that goes out
		CHECK(sent_n == 2, "the rest of the landing page (%d)", sent_n);
		CHECK(sent_n == 2 && strncmp((const char *)sent[0].b + 16, "Type HELP for commands.", 23) == 0,
		      "what to type: %.23s", sent_n > 0 ? (const char *)sent[0].b + 16 : "");
		CHECK(sent_n == 2 && strncmp((const char *)sent[1].b + 16, "Type a message. EX sends.", 25) == 0,
		      "and how to send: %.25s", sent_n > 1 ? (const char *)sent[1].b + 16 : "");
		// A line of the message: only its ack comes back
		n = frame(f, ME, "CALLER-5", i_ctrl(0, 4), true, "hello\r");
		CHECK(pkt_rx_frame(f, n, 20300), "the caller types a line");
		pkt_tick(20300);
		drain();
		CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0x0Fu) == 0x01u, "only the RR comes back (%d)", sent_n);
		// /EX ends it: the message is kept, and the link goes after the answer
		n = frame(f, ME, "CALLER-5", i_ctrl(1, 4), true, "/EX\r");
		CHECK(pkt_rx_frame(f, n, 20400), "the caller types /EX");
		pkt_tick(20400);
		drain();
		CHECK(sent_n == 2, "the answer and the DISC, with no RR after it (%d)", sent_n);
		CHECK(sent_n == 2 && strncmp((const char *)sent[0].b + 16, "*** Saved. 73", 13) == 0, "the answer: %.13s",
		      sent_n > 0 ? (const char *)sent[0].b + 16 : "");
		CHECK(sent_n == 2 && (uint8_t)(ctl(1) & 0xEFu) == 0x43u, "then the DISC (%02x)", sent_n > 1 ? ctl(1) : 0);
		{
			pkt_msg_t m;
			memset(&m, 0, sizeof m);
			CHECK(pkt_mail_count() == 1 && pkt_mail_get(0, &m), "one message kept (%u)", pkt_mail_count());
			CHECK(strcmp(m.call, "CALLER-5") == 0 && strcmp(m.text, "hello") == 0, "from the caller: %s / %s",
			      m.call, m.text);
			char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
			pkt_screen(screen, sizeof screen);
			CHECK(strstr(screen, "*** Mail CALLER-5: hello") != NULL, "the operator reads it on the screen");
		}
		// The caller's UA ends the release
		n = frame(f, ME, "CALLER-5", 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 20500), "the caller's UA is taken");
		pkt_get_status(&st);
		CHECK(st.state == 0 && !st.node_active, "the link is gone (%u)", st.state);
		// A message left over RF is read when the terminal comes on, days later too
		pkt_set_enabled(false);
		pkt_set_enabled(true);
		{
			char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
			pkt_screen(screen, sizeof screen);
			CHECK(strstr(screen, "*** Mail waiting: 1") != NULL && strstr(screen, "CALLER-5: hello") != NULL,
			      "the terminal shows the mail when it comes on");
		}
		pkt_mail_clear();
	}

	// --- The outbox: mail for a station, handed over when that station calls the node ---
	{
		pkt_cfg_t nc = cfg;
		nc.node_on = true;
		pkt_mail_clear();
		pkt_outbox_clear();
		pkt_set_config(&nc, 30000);
		pkt_set_enabled(true);
		drain();
		pkt_outbox_put("CALLER-5", "your answer");
		pkt_outbox_put("OTHER-9", "not yours");
		CHECK(pkt_outbox_count() == 2 && pkt_mail_count() == 0, "the mail waits in the outbox (%u)",
		      pkt_outbox_count());
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 30100), "the caller's SABM is taken");
		drain();
		CHECK(sent_n == 3, "a UA and two lines of the page (%d)", sent_n);
		// The landing page is short now: ack it, and the mail stays in the box
		uint8_t nr = 2;
		n = frame(f, ME, "CALLER-5", (uint8_t)((nr << 5) | 0x01u), false, "");
		CHECK(pkt_rx_frame(f, n, 30200), "the caller's RR is taken");
		pkt_tick(30200);
		drain();
		CHECK(pkt_outbox_count() == 2, "the landing page leaves the mail in the box (%u)", pkt_outbox_count());
		// MAIL: the caller asks for mail, and the node hands it over
		nr = 4;
		n = frame(f, ME, "CALLER-5", i_ctrl(0, nr), true, "MAIL\r");
		CHECK(pkt_rx_frame(f, n, 30250), "the caller asks for mail");
		pkt_tick(30250);
		drain();
		for (int i = 0; i < sent_n; i++) {
			if ((ctl(i) & 0x01u) == 0) {
				nr = (uint8_t)((nr + 1) & 7u);
			}
		}
		for (uint8_t step = 0; step < 8 && pkt_outbox_count() != 1; step++) {
			n = frame(f, ME, "CALLER-5", (uint8_t)((nr << 5) | 0x01u), false, "");
			CHECK(pkt_rx_frame(f, n, 30300 + step), "the caller's RR is taken");
			pkt_tick(30300 + step);
			drain();
			for (int i = 0; i < sent_n; i++) {
				if ((ctl(i) & 0x01u) == 0) {
					nr = (uint8_t)((nr + 1) & 7u);
				}
			}
		}
		CHECK(pkt_outbox_count() == 1, "the message to this station leaves the box (%u)", pkt_outbox_count());
		{
			pkt_msg_t m;
			CHECK(pkt_outbox_get(0, &m) && strcmp(m.call, "OTHER-9") == 0,
			      "the message for another station stays (%s)", m.call);
		}
		{
			char screen[PKT_SCREEN_BYTES + PKT_SCREEN_ROWS + 1u];
			pkt_screen(screen, sizeof screen);
			CHECK(strstr(screen, "*** Mail for you:") != NULL, "the page says there is mail");
			CHECK(strstr(screen, "your answer") != NULL, "and carries it");
			CHECK(strstr(screen, "not yours") == NULL, "but not another station's");
			CHECK(strstr(screen, "*** End of mail") != NULL, "and its end");
		}
		pkt_outbox_clear();
	}

	// --- The two ports: an IL2P caller gets IL2P answers ---
	{
		pkt_cfg_t nc = cfg;
		nc.node_on = true;
		pkt_set_config(&nc, 40000);
		pkt_set_enabled(false);	// the outbox caller's link from the last case ends here
		pkt_set_enabled(true);
		drain();
		pkt_rx_format(true);
		n = frame(f, ME, "IL2P-1", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 40100), "an IL2P caller's SABM is taken");
		drain();
		CHECK(sent_n >= 1 && sent_il2p[0], "the UA goes out as IL2P");
		CHECK(sent_n >= 2 && sent_il2p[1], "and the landing page too");
		pkt_rx_format(false);
	}

	pkt_set_enabled(false);
	CHECK(!pkt_enabled(), "the terminal goes off");

	// --- Settings changes: links stay unless the identity or format changes ---
	{
		pkt_init();
		pkt_set_store(store);
		pkt_set_config(&cfg, 50000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the settings checks");
		drain();
		CHECK(pkt_connect(PEER, 50100), "connect for the settings checks");
		drain();
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 50200), "the link is up for the settings checks");
		pkt_get_status(&st);
		CHECK(st.state == 2, "connected before the settings change (%u)", st.state);
		pkt_cfg_t nc = cfg;
		nc.paclen = 64;
		nc.node_on = true;
		nc.beacon_on = true;
		nc.beacon_min = 30;
		pkt_set_config(&nc, 50300);
		pkt_get_status(&st);
		CHECK(st.state == 2 && strcmp(st.peer, PEER) == 0,
		      "a non-identity setting keeps the link (%u, %s)", st.state, st.peer);
		nc.freq_hz += 25000u;
		pkt_set_config(&nc, 50350);
		pkt_get_status(&st);
		CHECK(st.state == 0, "a channel change drops the link (%u)", st.state);
		CHECK(pkt_connect(PEER, 50360), "connect on the new channel");
		drain();
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 50370), "the link is up again");
		nc.il2p = !nc.il2p;
		pkt_set_config(&nc, 50400);
		pkt_get_status(&st);
		CHECK(st.state == 0, "a format change drops the link (%u)", st.state);
		pkt_set_enabled(false);
	}

	// --- Turn off waits for frames in the send queue; stopping blocks new retries and beacons ---
	{
		pkt_init();
		pkt_set_store(store);
		pkt_cfg_t qc = cfg;
		qc.beacon_on = true;
		qc.beacon_min = 1;
		pkt_set_config(&qc, 60000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the queue checks");
		drain();
		CHECK(pkt_connect(PEER, 60100), "connect for the queue checks");
		CHECK(pkt_out_pending(), "a queued frame shows as pending");
		drain();
		CHECK(sent_n == 1 && !pkt_out_pending(), "the radio takes it and nothing is pending");
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 60200), "the link is up for the queue checks");
		CHECK(pkt_send_line("Q", 1, 60300), "a connected-mode frame is queued");
		CHECK(pkt_out_pending(), "the connected-mode frame is pending");
		pkt_set_stopping(true);	// Turn off starts while the frame is queued
		drain();
		CHECK(sent_n == 1, "the queued frame still goes out after Turn off starts (%d)", sent_n);
		CHECK(!pkt_out_pending(), "and the queue is then empty");
		pkt_tick(60300 + PKT_T1_MS);
		drain();
		CHECK(sent_n == 0, "while stopping, T1 does not queue a retry (%d)", sent_n);
		pkt_tick(180000);	// the beacon is due too
		drain();
		CHECK(sent_n == 0, "while stopping, the beacon does not queue (%d)", sent_n);
		pkt_set_enabled(false);
	}

	// --- A full information field still ends its line with a CR; a line longer than the window continues after an ack ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.paclen = PKT_INFO_MAX;
		pkt_init();
		pkt_set_config(&tc, 70000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the line checks");
		drain();
		CHECK(pkt_connect(PEER, 70100), "connect for the line checks");
		drain();
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 70200), "the link is up for the line checks");
		drain();
		char line[PKT_INFO_MAX];
		memset(line, 'x', sizeof line);
		CHECK(pkt_send_line(line, sizeof line, 70300), "a 128 byte line at paclen 128 goes out");
		drain();
		CHECK(sent_n == 2, "the full frame and its CR frame (%d)", sent_n);
		CHECK(sent_n == 2 && sent[0].n == 2u * AX25_ADDR_BYTES + 2u + PKT_INFO_MAX,
		      "the first frame holds the whole information field (%zu)", sent_n > 0 ? sent[0].n : 0);
		CHECK(sent_n == 2 && sent[1].n == 2u * AX25_ADDR_BYTES + 2u + 1u && sent[1].b[16] == '\r',
		      "the second holds its CR (%zu, %02x)", sent_n > 1 ? sent[1].n : 0, sent_n > 1 ? sent[1].b[16] : 0);
		n = frame(f, ME, PEER, (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 70400), "the RR freeing both frames is taken");
		tc.paclen = 32;
		pkt_set_config(&tc, 70500);
		char line70[70];
		memset(line70, 'y', sizeof line70);
		drain();
		CHECK(pkt_send_line(line70, sizeof line70, 70600), "a 70 byte line at paclen 32 is accepted");
		drain();
		CHECK(sent_n == 2 && ctl(0) == i_ctrl(2, 0) && ctl(1) == i_ctrl(3, 0),
		      "two frames go now (%d, %02x %02x)", sent_n, sent_n > 0 ? ctl(0) : 0, sent_n > 1 ? ctl(1) : 0);
		CHECK(sent_n == 2 && sent[0].n == 2u * AX25_ADDR_BYTES + 2u + 32u &&
		      sent[1].n == 2u * AX25_ADDR_BYTES + 2u + 32u,
		      "each holds 32 bytes (%zu, %zu)", sent_n > 0 ? sent[0].n : 0, sent_n > 1 ? sent[1].n : 0);
		n = frame(f, ME, PEER, (uint8_t)((4u << 5) | 0x01u), false, "");	// RR, nr 4: frees ns 2 and 3
		CHECK(pkt_rx_frame(f, n, 70700), "the RR that frees the window is taken");
		drain();
		CHECK(sent_n == 1 && ctl(0) == i_ctrl(4, 0), "the rest goes after the ack (%d, %02x)", sent_n,
		      sent_n > 0 ? ctl(0) : 0);
		CHECK(sent_n == 1 && sent[0].n == 2u * AX25_ADDR_BYTES + 2u + 6u + 1u && sent[0].b[16 + 6u] == '\r',
		      "six bytes and the CR (%zu, %02x)", sent_n > 0 ? sent[0].n : 0, sent_n > 0 ? sent[0].b[22] : 0);
		pkt_set_enabled(false);
	}

	// --- A retried SABM from a node caller is answered again with the landing page ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.node_on = true;
		pkt_init();
		pkt_set_config(&tc, 80000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the SABM retry check");
		drain();
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 80100), "the node caller connects");
		pkt_get_status(&st);
		uint32_t connects = st.connects;
		CHECK(st.state == 2 && st.node_active, "the node link is up (%u, %u)", st.state, st.node_active);
		drain();
		CHECK(sent_n == 3 && (uint8_t)(ctl(0) & 0xEFu) == 0x63u, "UA and two landing lines (%d)", sent_n);
		n = frame(f, ME, "CALLER-5", (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 80150), "the landing page's first lines are acked");
		pkt_tick(80150);
		// The last two landing lines stay queued: the retry must drop them before its UA
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// the UA or page was lost: SABM again
		CHECK(pkt_rx_frame(f, n, 80200), "the retried SABM is taken");
		drain();
		CHECK(sent_n == 3 && (uint8_t)(ctl(0) & 0xEFu) == 0x63u, "UA and the landing page again (%d)", sent_n);
		CHECK(sent_n == 3 && ctl(1) == i_ctrl(0, 0) && ctl(2) == i_ctrl(1, 0),
		      "the page starts again at ns 0 (%02x %02x)", sent_n > 1 ? ctl(1) : 0, sent_n > 2 ? ctl(2) : 0);
		pkt_get_status(&st);
		CHECK(st.state == 2 && st.node_active && st.connects == connects,
		      "the link is up and counted once (%u, %u, %u)", st.state, st.node_active, st.connects);
		pkt_set_enabled(false);
	}

	// --- A retried SABM clears a pending operator line; stopping refuses and holds one ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.paclen = 32;
		pkt_init();
		pkt_set_config(&tc, 75000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the pending line checks");
		drain();
		CHECK(pkt_connect(PEER, 75100), "connect for the pending line checks");
		drain();
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 75200), "the link is up for the pending line checks");
		drain();
		char line70[70];
		memset(line70, 'z', sizeof line70);
		CHECK(pkt_send_line(line70, sizeof line70, 75300), "a pending line starts");
		drain();
		CHECK(sent_n == 2 && ctl(0) == i_ctrl(0, 0) && ctl(1) == i_ctrl(1, 0),
		      "two frames go, the rest waits (%d)", sent_n);
		n = frame(f, ME, PEER, 0x3Fu, false, "");	// a retried SABM from the peer
		CHECK(pkt_rx_frame(f, n, 75400), "the retried operator SABM is taken");
		drain();
		CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x63u,
		      "only its UA goes; the pending line is dropped (%d)", sent_n);
		pkt_tick(75500);
		drain();
		CHECK(sent_n == 0, "the old line does not continue (%d)", sent_n);
		n = frame(f, ME, PEER, (uint8_t)((0u << 5) | 0x01u), false, "");	// RR, nr 0
		CHECK(pkt_rx_frame(f, n, 75600), "an ack after the reset is taken");
		drain();
		CHECK(sent_n == 0, "and still no old remainder (%d)", sent_n);
		CHECK(pkt_send_line(line70, sizeof line70, 75700), "a line starts before stopping");
		drain();
		CHECK(sent_n == 2, "its first two frames go (%d)", sent_n);
		pkt_set_stopping(true);
		CHECK(!pkt_send_line("no", 2, 75800), "a line is refused while stopping");
		n = frame(f, ME, PEER, (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 75900), "an ack during stopping is taken");
		drain();
		CHECK(sent_n == 0, "the pending line waits while stopping (%d)", sent_n);
		pkt_tick(75950);
		drain();
		CHECK(sent_n == 0, "a tick while stopping sends no pending line (%d)", sent_n);
		pkt_set_stopping(false);
		pkt_tick(76000);
		drain();
		CHECK(sent_n == 1 && ctl(0) == i_ctrl(2, 0), "the rest goes after stopping (%d, %02x)", sent_n,
		      sent_n > 0 ? ctl(0) : 0);
		CHECK(sent_n == 1 && sent[0].n == 2u * AX25_ADDR_BYTES + 2u + 7u && sent[0].b[16 + 6u] == '\r',
		      "six bytes and the CR (%zu, %02x)", sent_n > 0 ? sent[0].n : 0, sent_n > 0 ? sent[0].b[22] : 0);
		pkt_set_enabled(false);
	}

	// --- Mail put in the outbox while a delivery page goes out keeps the delivered marks aligned ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.node_on = true;
		pkt_init();
		pkt_set_config(&tc, 90000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the mail-page check");
		drain();
		pkt_outbox_clear();
		pkt_mail_clear();
		pkt_outbox_put("CALLER-5", "m1");
		pkt_outbox_put("CALLER-5", "m2");
		pkt_outbox_put("OTHER-9", "o1");
		CHECK(pkt_outbox_count() == 3, "three outbox messages (%u)", pkt_outbox_count());
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 90100), "the caller connects for mail");
		drain();
		n = frame(f, ME, "CALLER-5", (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 90200), "the landing page's first lines are acked");
		pkt_tick(90200);
		drain();
		CHECK(sent_n == 2, "the rest of the landing page (%d)", sent_n);
		uint8_t nr = 4;
		n = frame(f, ME, "CALLER-5", i_ctrl(0, nr), true, "MAIL\r");
		CHECK(pkt_rx_frame(f, n, 90300), "the caller asks for mail");
		pkt_tick(90300);
		drain();
		CHECK(sent_n >= 2, "the mail page starts (%d)", sent_n);
		pkt_outbox_put("CALLER-5", "m3");	// the list moves while the page is on its way
		CHECK(pkt_outbox_count() == 4, "four messages now (%u)", pkt_outbox_count());
		for (int i = 0; i < sent_n; i++) {
			if ((ctl(i) & 0x01u) == 0) {
				nr = (uint8_t)((nr + 1u) & 7u);
			}
		}
		for (uint8_t step = 0; step < 8 && pkt_outbox_count() != 2; step++) {
			n = frame(f, ME, "CALLER-5", (uint8_t)((nr << 5) | 0x01u), false, "");
			CHECK(pkt_rx_frame(f, n, 90400 + step), "an ack during the mail page (%u)", step);
			pkt_tick(90400 + step);
			drain();
			for (int i = 0; i < sent_n; i++) {
				if ((ctl(i) & 0x01u) == 0) {
					nr = (uint8_t)((nr + 1u) & 7u);
				}
			}
		}
		CHECK(pkt_outbox_count() == 2, "the delivered mail leaves the box (%u)", pkt_outbox_count());
		pkt_msg_t m;
		CHECK(pkt_outbox_get(0, &m) && strcmp(m.call, "CALLER-5") == 0 && strcmp(m.text, "m3") == 0,
		      "the new mail to this caller stays first (%s: %s)", m.call, m.text);
		CHECK(pkt_outbox_get(1, &m) && strcmp(m.call, "OTHER-9") == 0 && strcmp(m.text, "o1") == 0,
		      "and the other station's mail stays (%s: %s)", m.call, m.text);
		pkt_set_enabled(false);
	}

	// --- The USB TNC owns the modem: no on-radio link, send, retry or beacon while it is on ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.beacon_on = true;
		tc.beacon_min = 1;
		pkt_init();
		pkt_set_config(&tc, 97000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the TNC checks");
		drain();
		CHECK(pkt_connect(PEER, 97050), "connect before the TNC takes over");
		drain();
		n = frame(f, ME, PEER, 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 97060), "the link is up before the TNC takes over");
		tc.tnc_on = true;
		pkt_set_config(&tc, 97100);	// the UI does this before pkt_tnc_set(true)
		pkt_get_status(&st);
		CHECK(st.state == 0, "the on-radio link drops when the TNC owns the modem (%u)", st.state);
		CHECK(!pkt_connect(PEER, 97150), "connect is refused while the TNC is on");
		CHECK(!pkt_send_line("x", 1, 97200), "terminal send is refused while the TNC is on");
		n = frame(f, ME, PEER, 0x3Fu, false, "");	// a caller's SABM
		CHECK(!pkt_rx_frame(f, n, 97250), "the engine does not answer frames while the TNC is on");
		pkt_tick(97100 + 60001);	// the beacon would be due too
		drain();
		CHECK(sent_n == 0, "no retry, answer or beacon goes out while the TNC is on (%d)", sent_n);
		tc.tnc_on = false;
		pkt_set_config(&tc, 150000);
		CHECK(pkt_connect(PEER, 150100), "the terminal can connect again after the TNC is off");
		drain();
		CHECK(sent_n == 1 && (uint8_t)(ctl(0) & 0xEFu) == 0x2Fu,
		      "its SABM goes out again (%d, %02x)", sent_n, sent_n > 0 ? ctl(0) : 0);
		pkt_set_enabled(false);
	}

	// --- A full window delays /EX: the answer waits for a slot and DISC follows it ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		tc.node_on = true;
		pkt_init();
		pkt_set_config(&tc, 98000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the full-window release check");
		drain();
		n = frame(f, ME, "CALLER-5", 0x3Fu, false, "");	// SABM, final
		CHECK(pkt_rx_frame(f, n, 98100), "the node caller connects with a full page");
		drain();
		CHECK(sent_n == 3, "a UA and two landing lines fill the window (%d)", sent_n);
		n = frame(f, ME, "CALLER-5", i_ctrl(0, 0), true, "/EX\r");	// no ack yet: window is full
		CHECK(pkt_rx_frame(f, n, 98200), "the caller types /EX with the window full");
		pkt_tick(98200);
		drain();
		CHECK(sent_n == 0, "no RR and no DISC before the answer has a slot (%d)", sent_n);
		n = frame(f, ME, "CALLER-5", (uint8_t)((2u << 5) | 0x01u), false, "");	// RR, nr 2
		CHECK(pkt_rx_frame(f, n, 98300), "the caller acks the landing page");
		pkt_tick(98300);
		drain();
		CHECK(sent_n == 2, "the answer and DISC go once a slot is free (%d)", sent_n);
		CHECK(sent_n == 2 && strncmp((const char *)sent[0].b + 16, "*** Nothing sent. 73", 20) == 0,
		      "the answer first: %.20s", sent_n > 0 ? (const char *)sent[0].b + 16 : "");
		CHECK(sent_n == 2 && (uint8_t)(ctl(1) & 0xEFu) == 0x43u, "then the DISC (%02x)", sent_n > 1 ? ctl(1) : 0);
		n = frame(f, ME, "CALLER-5", 0x63u, false, "");	// UA
		CHECK(pkt_rx_frame(f, n, 98400), "the caller's UA ends the release");
		pkt_get_status(&st);
		CHECK(st.state == 0, "the link is gone (%u)", st.state);
		pkt_set_enabled(false);
	}

	// --- Saved stations keep their order, and frames from the top station do not bump the save counter ---
	{
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.ssid = 1;
		tc.freq_hz = 145100000u;
		pkt_init();
		pkt_set_config(&tc, 95000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the heard checks");
		drain();
		const char calls2[3][PKT_HEARD_CALL] = { "NEW-1", "MID-2", "OLD-3" };
		const uint8_t frames2[3] = { 5, 3, 1 };
		pkt_heard_import(calls2, frames2, 3);
		pkt_heard_t h;
		CHECK(pkt_heard_count() == 3, "three stations imported (%u)", pkt_heard_count());
		CHECK(pkt_heard_get(0, &h, 100) && strcmp(h.call, "NEW-1") == 0 && h.frames == 5 && h.saved,
		      "the newest is still first (%s, %u)", h.call, h.frames);
		CHECK(pkt_heard_get(1, &h, 100) && strcmp(h.call, "MID-2") == 0 && h.frames == 3,
		      "the middle follows (%s, %u)", h.call, h.frames);
		CHECK(pkt_heard_get(2, &h, 100) && strcmp(h.call, "OLD-3") == 0 && h.frames == 1,
		      "and the oldest last (%s, %u)", h.call, h.frames);
		char ecalls[PKT_HEARD][PKT_HEARD_CALL];
		uint8_t eframes[PKT_HEARD];
		CHECK(pkt_heard_export(ecalls, eframes, PKT_HEARD) == 3 && strcmp(ecalls[1], "MID-2") == 0,
		      "export keeps the order (%s)", ecalls[1]);
		uint32_t seq0 = pkt_heard_seq();
		n = frame(f, ME, "TOP-1", 0x03u, true, "beacon");	// UI with a PID
		CHECK(!pkt_rx_frame(f, n, 95100), "a UI frame from a new station is left to APRS");
		uint32_t seq1 = pkt_heard_seq();
		CHECK(seq1 != seq0, "a new station bumps the save counter (%u)", seq1);
		CHECK(pkt_heard_count() == 4 && pkt_heard_get(0, &h, 95200) && strcmp(h.call, "TOP-1") == 0 && h.frames == 1,
		      "the new station is first with one frame (%s, %u)", h.call, h.frames);
		n = frame(f, ME, "TOP-1", 0x03u, true, "beacon");
		CHECK(!pkt_rx_frame(f, n, 95300), "a second UI frame from it is left to APRS");
		CHECK(pkt_heard_seq() == seq1, "the top station's next frame does not bump the save counter (%u, %u)",
		      seq1, pkt_heard_seq());
		CHECK(pkt_heard_get(0, &h, 95400) && h.frames == 2, "its frame count still rises (%u)", h.frames);
		pkt_set_enabled(false);
	}

	// --- Receive diagnostics leave the audio alone while packet is off ---
	{
		pkt_init();
		const int16_t *rb;
		uint32_t rp0, rp1, rp2;
		pkt_rx_rec(&rb, &rp0);
		int16_t pcm[2000];
		memset(pcm, 0, sizeof pcm);
		pkt_rx_audio(pcm, sizeof pcm / sizeof pcm[0]);
		pkt_rx_rec(&rb, &rp1);
		uint32_t ks, tonal, top, second, hi, mark, space, run_max, runs_full, dt, len;
		pkt_rx_census(&ks, &tonal, &top, &second, &hi, &mark, &space, &run_max, &runs_full, &dt, &len);
		CHECK(rp1 == rp0 && ks == 0 && tonal == 0,
		      "audio is ignored while packet is off (%u, %u, %u)", (unsigned)(rp1 - rp0), ks, tonal);
		pkt_cfg_t tc;
		pkt_cfg_defaults(&tc);
		strcpy(tc.call, "N0TST");
		tc.freq_hz = 145100000u;
		pkt_set_config(&tc, 96000);
		CHECK(pkt_set_enabled(true), "the terminal comes on for the receive diagnostic check");
		pkt_tick(96100);
		pkt_rx_audio(pcm, sizeof pcm / sizeof pcm[0]);
		pkt_rx_rec(&rb, &rp2);
		pkt_rx_census(&ks, &tonal, &top, &second, &hi, &mark, &space, &run_max, &runs_full, &dt, &len);
		CHECK(rp2 == rp1 + 2000 && ks == 2,
		      "enabled audio is recorded and counted (%u, %u)", (unsigned)(rp2 - rp1), ks);
		pkt_set_enabled(false);
	}

	// --- The mail read page deletes by what it showed, not by a moved index ---
	{
		pkt_init();
		pkt_outbox_put("A-1", "one");
		pkt_outbox_put("B-2", "two");
		CHECK(pkt_mail_forget_match(true, "A-1", "one"), "the matching outbox message is found");
		pkt_msg_t m;
		CHECK(pkt_outbox_count() == 1 && pkt_outbox_get(0, &m) && strcmp(m.call, "B-2") == 0,
		      "and only it is removed (%u, %s)", pkt_outbox_count(), m.call);
		CHECK(!pkt_mail_forget_match(true, "A-1", "one"), "the same message is not found twice");
		CHECK(!pkt_mail_forget_match(false, "B-2", "two"), "an outbox message is not found as inbox mail");
		const char mc[1][PKT_MAIL_CALL] = { "C-3" };
		const char mt[1][PKT_MAIL_TEXT + 1] = { "hello" };
		const uint8_t mo[1] = { 0 };
		pkt_mail_import(mc, mt, mo, 1);
		CHECK(pkt_mail_count() == 1 && pkt_mail_forget_match(false, "C-3", "hello"),
		      "the matching inbox message is found");
		CHECK(pkt_mail_count() == 0, "and removed (%u)", pkt_mail_count());
	}

	if (failures != 0) {
		printf("# FAILED packetTest: %d check(s)\n", failures);
		return 1;
	}
	printf("# PASSED packetTest: connect, window of %d, retransmit, receive, ack, disconnect, stations heard, the\n"
	       "# node's landing page, its mailbox and its outbox\n", PKT_WINDOW);
	return 0;
}
