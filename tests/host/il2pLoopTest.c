// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The IL2P modem path, end to end and without a radio: the firmware's own tone builder (core/packet/il2p_tx.c), the
// AFSK modulator, the demodulator's bit decisions, and the IL2P receivers. A packet that fails here cannot arrive on
// the air, so this is the test that says whether IL2P works at all.
//
// Then the codec itself against the published frames of both specifications: the max-FEC form this codec sends (0.5's
// bit set, sixteen parity symbols, no trailing CRC) must come out byte for byte, and the 0.6 form with its CRC and the
// plain 0.5 form another station still sends must still decode. One comparison cannot be byte exact: IL2P carries one
// command bit for two AX.25 addresses, so a frame whose two addresses agree on it comes back with the other setting.
// Those two address bytes are compared with the command bit masked.
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "aprs/afsk.h"
#include "aprs/hdlc.h"
#include "packet/il2p.h"
#include "packet/il2p_tx.h"
#include "packet/il2p_rx.h"
#include "packet/packet.h"

#define TONE_BYTES 512u
#define CMD_BIT 0x80u	// the command bit of an AX.25 address byte

static il2p_rx_t rx[2][2];	// [path][polarity]: as the demodulator has them in the radio
static uint8_t got[400];
static size_t got_len;
static int frames;
static int failures;

static void on_frame(const uint8_t *f, size_t n, void *ctx)
{
	(void)ctx;
	if (n <= sizeof(got)) {
		memcpy(got, f, n);
		got_len = n;
	}
	frames++;
}

static void bits(bool mark, uint8_t path, void *ctx)
{
	(void)ctx;
	if (path > 1u) {
		return;
	}
	il2p_rx_bit(&rx[path][0], mark);
	il2p_rx_bit(&rx[path][1], mark);
}

// A pointer-to-member is not needed: the two address end bytes are at offset 6 and 13 in every frame with
// two addresses, which is what this test sends
static bool same_frame(const uint8_t *a, const uint8_t *b, size_t n, bool exact)
{
	for (size_t i = 0; i < n; i++) {
		uint8_t x = a[i], y = b[i];

		if (!exact && (i == 6u || i == 13u)) {
			x &= (uint8_t)~CMD_BIT;
			y &= (uint8_t)~CMD_BIT;
		}
		if (x != y) {
			return false;
		}
	}
	return true;
}

// The modem path: IL2P bits, the modulator's audio, the demodulator's bit decisions, the receivers
static void on_the_air(const char *name, const uint8_t *frame, size_t len)
{
	uint8_t tones[TONE_BYTES];
	int16_t pcm[512];
	afsk_mod_t m;
	afsk_demod_t d;

	size_t nbits = il2p_tx_build(frame, len, tones, sizeof(tones), 40);
	if (nbits == 0) {
		printf("FAIL %s: the tone builder refused the frame\n", name);
		failures++;
		return;
	}
	for (int p = 0; p < 2; p++) {
		for (int k = 0; k < 2; k++) {
			il2p_rx_init(&rx[p][k], on_frame, NULL);
			il2p_rx_set_inverted(&rx[p][k], k != 0);
		}
	}
	frames = 0;
	got_len = 0;

	afsk_mod_init(&m, 8000);
	if (!afsk_demod_init(&d, 8000, NULL, NULL)) {
		printf("FAIL %s: the demodulator refused the rate\n", name);
		failures++;
		return;
	}
	afsk_demod_set_bits(&d, bits, NULL);
	for (;;) {
		size_t s = afsk_mod(&m, tones, nbits, 16000, pcm, sizeof(pcm) / sizeof(pcm[0]));
		if (s == 0) {
			break;
		}
		afsk_demod(&d, pcm, s);
	}
	if (frames == 0) {
		printf("FAIL %s: no frame came back\n", name);
		failures++;
		return;
	}
	if (got_len != len || memcmp(got, frame, len) != 0) {
		printf("FAIL %s: came back %u bytes, wanted %u\n", name, (unsigned)got_len, (unsigned)len);
		failures++;
		return;
	}
	printf("PASS %s: %u bytes, %u bits on the air, %d receiver(s) heard it\n", name, (unsigned)len, (unsigned)nbits, frames);
}

// The max-FEC form: what this codec sends must be the 0.6 payload bytes without the trailing CRC, and the published
// 0.6 frame with its CRC must decode back
// The 13 header bytes of an encoded packet, unscrambled: the specification's receive LFSR, as il2p_rx.c has it
static void unscramble_header(const uint8_t *in, uint8_t *out)
{
	unsigned state = 0x1F0u;

	memset(out, 0, IL2P_HEADER);
	for (size_t b = 0; b < IL2P_HEADER; b++) {
		for (unsigned m = 0x80u; m != 0; m >>= 1) {
			unsigned bit = (in[b] & m) ? 1u : 0u;
			unsigned d = (bit ^ state) & 1u;

			state = ((state >> 1) | (bit << 8)) ^ (bit << 3);
			if (d) {
				out[b] |= (uint8_t)m;
			}
		}
	}
}

static void spec06(const char *name, const uint8_t *ax, size_t axn, const uint8_t *want, size_t wantn)
{
	uint8_t out[600];
	uint8_t back[400];
	uint8_t hdr_ours[IL2P_HEADER], hdr_want[IL2P_HEADER];
	size_t n = il2p_encode(ax, axn, out, sizeof(out));
	size_t body = wantn - IL2P_CRC_BYTES;	// the published frame without its trailing CRC
	size_t bn = 0;
	bool same = n == body;

	if (same) {
		// The header's 13 fields, unscrambled, and the payload: this codec sets the 0.5 FEC level bit
		// (il2p_encode), which the published 0.6 examples have clear, so that one bit is compared with the bit off.
		// The 13 bytes are compared unscrambled because the scrambler turns that bit into every byte of them
		unscramble_header(out, hdr_ours);
		unscramble_header(want, hdr_want);
		hdr_ours[0] &= 0x7Fu;
		hdr_want[0] &= 0x7Fu;
		same = memcmp(hdr_ours, hdr_want, sizeof hdr_ours) == 0 &&
		       memcmp(out + IL2P_HEADER_ENCODED, want + IL2P_HEADER_ENCODED, n - IL2P_HEADER_ENCODED) == 0;
	}
	if (!same) {
		printf("FAIL %s: encoded %u bytes, not the max-FEC form's %u\n", name, (unsigned)n, (unsigned)body);
		failures++;
		return;
	}
	if (!il2p_decode(want, wantn, back, sizeof(back), &bn) || bn != axn || !same_frame(back, ax, axn, true)) {
		printf("FAIL %s: the specification's bytes do not decode back\n", name);
		failures++;
		return;
	}
	printf("PASS %s: %u bytes, byte for byte, and back to %u\n", name, (unsigned)n, (unsigned)bn);
}

// The 0.5 form, from the older specification: still decoded, so a station without the CRC is still heard
static void spec05(const char *name, const uint8_t *il, size_t iln, const uint8_t *ax, size_t axn)
{
	uint8_t back[400];
	size_t bn = 0;

	if (!il2p_decode(il, iln, back, sizeof(back), &bn) || bn != axn || !same_frame(back, ax, axn, false)) {
		printf("FAIL %s: the plain IL2P packet does not decode\n", name);
		failures++;
		return;
	}
	printf("PASS %s: %u bytes of plain IL2P back to %u\n", name, (unsigned)iln, (unsigned)bn);
}

// The receiver's own length arithmetic: it must be ready for either layout, so a plain packet must arrive through the
// bit stream too, not only through the decoder
static void receiver_bits(const char *name, const uint8_t *pkt, size_t n, size_t want)
{
	uint8_t pre = 0x55, sync[3] = { 0xf1, 0x5e, 0x48 }, tail = 0x55;

	frames = 0;
	got_len = 0;
	il2p_rx_init(&rx[0][0], on_frame, NULL);
	for (int i = 0; i < 40; i++) {
		for (int k = 7; k >= 0; k--) {
			il2p_rx_bit(&rx[0][0], ((pre >> k) & 1u) != 0);
		}
	}
	for (unsigned i = 0; i < sizeof(sync); i++) {
		for (int k = 7; k >= 0; k--) {
			il2p_rx_bit(&rx[0][0], ((sync[i] >> k) & 1u) != 0);
		}
	}
	for (size_t i = 0; i < n; i++) {
		for (int k = 7; k >= 0; k--) {
			il2p_rx_bit(&rx[0][0], ((pkt[i] >> k) & 1u) != 0);
		}
	}
	for (int i = 0; i < (int)IL2P_TX_TAIL; i++) {
		for (int k = 7; k >= 0; k--) {
			il2p_rx_bit(&rx[0][0], ((tail >> k) & 1u) != 0);
		}
	}
	if (frames != 1 || got_len != want) {
		printf("FAIL %s: the receiver gave %d frame(s) of %u bytes, wanted %u\n", name, frames, (unsigned)got_len,
		       (unsigned)want);
		failures++;
		return;
	}
	printf("PASS %s: through the receiver, %u bytes\n", name, (unsigned)got_len);
}

// Eight damaged symbols in one block are put right (sixteen parity symbols carry it); nine are refused
static void eight_symbols(void)
{
	uint8_t ax[180], pkt[600], bad[600], back[400];
	static const uint8_t head[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x65, 0xb8, 0xcf };
	size_t pn, bn = 0;

	memcpy(ax, head, sizeof(head));
	for (size_t i = sizeof(head); i < sizeof(ax); i++) {
		ax[i] = (uint8_t)('A' + (i % 26u));
	}
	pn = il2p_encode(ax, sizeof(ax), pkt, sizeof(pkt));
	if (pn == 0) {
		printf("FAIL eight symbols: the encoder refused the frame\n");
		failures++;
		return;
	}
	memcpy(bad, pkt, pn);
	for (unsigned i = 0; i < 8; i++) {
		bad[IL2P_HEADER_ENCODED + 5u + i * 20u] ^= 0x5Au;	// one symbol each, spread through the payload block
	}
	if (!il2p_decode(bad, pn, back, sizeof(back), &bn) || bn != sizeof(ax) || memcmp(back, ax, bn) != 0) {
		printf("FAIL eight symbols: not corrected\n");
		failures++;
		return;
	}
	printf("PASS eight symbols corrected\n");
	bad[IL2P_HEADER_ENCODED + 5u + 8u * 20u] ^= 0x5Au;
	if (il2p_decode(bad, pn, back, sizeof(back), &bn)) {
		printf("FAIL nine symbols: accepted\n");
		failures++;
		return;
	}
	printf("PASS nine symbols refused\n");
}

// The engine's packet switch gates the IL2P receiver: with packet off none of the four receivers runs, and with it on
// one IL2P frame reaches the engine once (the four copies are deduplicated)
static int gate_frames;
void aprs_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)frame;
	(void)n;
	(void)now_ms;
	gate_frames++;
}
uint32_t hal_millis(void)
{
	return 0;
}

static void packet_gate(void)
{
	static const uint8_t ax[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x6f, 0x81 };
	uint8_t tones[TONE_BYTES];

	pkt_init();
	pkt_il2p_set(true);
	size_t nbits = il2p_tx_build(ax, sizeof(ax), tones, sizeof(tones), 40);
	if (nbits == 0) {
		printf("FAIL packet gate: the tone builder refused the frame\n");
		failures++;
		return;
	}
	gate_frames = 0;
	for (size_t i = 0; i < nbits; i++) {
		pkt_il2p_rx_bit(0, hdlc_tone_bit(tones, i));
	}
	uint32_t f, s, d;
	pkt_il2p_stats(&f, &s, &d);
	if (f != 0 || s != 0 || gate_frames != 0) {
		printf("FAIL packet gate: the receivers ran while packet was off (%u frames, %u syncs, %d calls)\n",
		       (unsigned)f, (unsigned)s, gate_frames);
		failures++;
		return;
	}
	pkt_cfg_t c;
	pkt_cfg_defaults(&c);
	strcpy(c.call, "N0TST");
	c.freq_hz = 145100000u;
	pkt_set_config(&c, 0);
	if (!pkt_set_enabled(true)) {
		printf("FAIL packet gate: the terminal did not come on\n");
		failures++;
		return;
	}
	for (size_t i = 0; i < nbits; i++) {
		pkt_il2p_rx_bit(0, hdlc_tone_bit(tones, i));
	}
	pkt_il2p_stats(&f, &s, &d);
	if (f != 1 || gate_frames != 1) {
		printf("FAIL packet gate: the enabled receiver gave %u frame(s), %d call(s)\n", (unsigned)f, gate_frames);
		failures++;
		return;
	}
	pkt_set_enabled(false);
	printf("PASS packet gate: the IL2P receiver is silent while packet is off and gives one frame while it is on\n");
}

int main(void)
{
	// The 0.6 specification's example packets: they include the trailing CRC and lack only the sync word
	static const uint8_t ax06_1[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x6f, 0x81 };
	static const uint8_t il06_1[] = { 0x26, 0x57, 0x4d, 0x57, 0xf1, 0xd2, 0xa8, 0xf0, 0x6a, 0xf2, 0x7b, 0xad, 0x23, 0xbd, 0xc0,
		0x7f, 0x00, 0x1d, 0x2b };
	static const uint8_t ax06_2[] = { 0x86, 0xa2, 0x40, 0x40, 0x40, 0x40, 0x60, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0xff, 0x03, 0xf0 };
	static const uint8_t il06_2[] = { 0x6a, 0xea, 0x9c, 0xc2, 0x01, 0x11, 0xfc, 0x14, 0x1f, 0xda, 0x6e, 0xf2, 0x53, 0x91, 0xbd,
		0x47, 0x6c, 0x54, 0x54 };
	static const uint8_t ax06_3[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x65, 0xb8, 0xcf,
		0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 };
	static const uint8_t il06_3[] = { 0x26, 0x13, 0x6d, 0x02, 0x8c, 0xfe, 0xfb, 0xe8, 0xaa, 0x94, 0x2d, 0x6a, 0x34, 0x43, 0x35, 0x3c,
		0x69, 0x9f, 0x0c, 0x75, 0x5a, 0x38, 0xa1, 0x7f, 0xa5, 0xda, 0xd8, 0xf6, 0xea, 0x57, 0x37, 0x3d, 0xb1, 0x2a, 0xb0, 0xde,
		0x44, 0xa8, 0x20, 0xd0, 0x1d, 0x5a, 0x2b, 0x38 };
	// The 0.5 specification's examples, which carry no CRC
	static const uint8_t ax05_1[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x6f, 0xb1 };
	static const uint8_t il05_1[] = { 0x26, 0x57, 0x4d, 0x57, 0xf1, 0x96, 0xcc, 0x85, 0x42, 0xe7, 0x24, 0xf7, 0x2e, 0x8a, 0x97 };
	static const uint8_t ax05_2[] = { 0x86, 0xa2, 0x40, 0x40, 0x40, 0x40, 0x60, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x7f, 0x03, 0xf0 };
	static const uint8_t il05_2[] = { 0x6a, 0xea, 0x9c, 0xc2, 0x01, 0x11, 0xfc, 0x14, 0x1f, 0xda, 0x6e, 0xf2, 0x53, 0x91, 0xbd };
	static const uint8_t ax05_3[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x65, 0xb8, 0xcf,
		0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38 };
	static const uint8_t il05_3[] = { 0x26, 0x13, 0x6d, 0x02, 0x8c, 0xfe, 0xfb, 0xe8, 0xaa, 0x94, 0x2d, 0x6a, 0x34, 0x43, 0x35, 0x3c,
		0x69, 0x9f, 0x0c, 0x75, 0x5a, 0x38, 0xa1, 0x7f, 0xf3, 0xfc };
	// A packet-terminal frame of the size a QSO uses
	uint8_t big[180];
	static const uint8_t head[] = { 0x96, 0x82, 0x64, 0x88, 0x8a, 0xae, 0xe4, 0x96, 0x96, 0x68, 0x90, 0x8a, 0x94, 0x65, 0xb8, 0xcf };

	spec06("IL2P+CRC S frame", ax06_1, sizeof(ax06_1), il06_1, sizeof(il06_1));
	spec06("IL2P+CRC U frame", ax06_2, sizeof(ax06_2), il06_2, sizeof(il06_2));
	spec06("IL2P+CRC I frame", ax06_3, sizeof(ax06_3), il06_3, sizeof(il06_3));
	spec05("plain IL2P S frame", il05_1, sizeof(il05_1), ax05_1, sizeof(ax05_1));
	spec05("plain IL2P U frame", il05_2, sizeof(il05_2), ax05_2, sizeof(ax05_2));
	spec05("plain IL2P I frame", il05_3, sizeof(il05_3), ax05_3, sizeof(ax05_3));
	receiver_bits("plain IL2P S frame", il05_1, sizeof(il05_1), 15);
	receiver_bits("IL2P+CRC S frame", il06_1, sizeof(il06_1), 15);
	receiver_bits("IL2P+CRC I frame", il06_3, sizeof(il06_3), 25);
	// The longest frame the modem sends: two payload blocks, so 363 bytes on the air, which the receiver's buffers and
	// the decoder's room check must both hold
	{
		uint8_t maxf[328], pkt[600];
		size_t pn;

		memcpy(maxf, head, sizeof(head));
		for (size_t i = sizeof(head); i < sizeof(maxf); i++) {
			maxf[i] = (uint8_t)(i * 7u);
		}
		pn = il2p_encode(maxf, sizeof(maxf), pkt, sizeof(pkt));
		receiver_bits("328 byte I frame", pkt, pn, sizeof(maxf));
	}
	eight_symbols();
	packet_gate();

	on_the_air("S frame", ax06_1, sizeof(ax06_1));
	on_the_air("U frame", ax06_2, sizeof(ax06_2));
	on_the_air("I frame", ax06_3, sizeof(ax06_3));
	memcpy(big, head, sizeof(head));
	for (size_t i = sizeof(head); i < sizeof(big); i++) {
		big[i] = (uint8_t)('A' + (i % 26u));
	}
	on_the_air("128 byte I frame", big, sizeof(big));

	printf(failures == 0 ? "il2pLoopTest PASSED\n" : "il2pLoopTest FAILED, %d check(s)\n", failures);
	return failures != 0;
}
