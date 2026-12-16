// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The IL2P receiver (il2p_rx.h): a bit stream from the demodulator to an AX.25 frame.
//
// The work is in two halves. The first finds the sync word, puts the header right and reads the payload byte count
// from it, since the length of the packet depends on that count; the second collects the rest and hands the whole
// packet to the encoder's decoder (il2p_decode), which corrects every Reed-Solomon block, unscrambles and rebuilds
// the AX.25 frame. So the Reed-Solomon and scrambler code exists once: what this file repeats is the header's own
// single symbol correction, which is all two parity symbols can carry, and the block arithmetic, which only says how
// many bits to wait for.
#include <string.h>
#include "packet/il2p_rx.h"

#define SYNC_MASK 0xFFFFFFu	// the 24 bits of the sync word
#define SYNC_ALLOWED 1u		// one bit may be wrong, as the specification recommends

// --- Galois field, x^8 + x^4 + x^3 + x^2 + 1, as il2p.c has it ---
// Eight shifts a byte rather than the 512 byte log and antilog tables: the field is used for the 15 header bytes
// only, so the time costs nothing and the RAM is needed elsewhere.

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;

	for (unsigned i = 0; i < 8; i++) {
		if (b & 1u) {
			r ^= a;
		}
		b >>= 1;
		uint8_t carry = (uint8_t)(a & 0x80u);

		a = (uint8_t)(a << 1);
		if (carry) {
			a ^= 0x1Du;
		}
	}
	return r;
}

static uint8_t gf_pow(uint8_t a, unsigned e)
{
	uint8_t r = 1;

	while (e != 0) {
		if (e & 1u) {
			r = gf_mul(r, a);
		}
		a = gf_mul(a, a);
		e >>= 1;
	}
	return r;
}

static uint8_t gf_inv(uint8_t a)
{
	return a == 0 ? 0 : gf_pow(a, 254);	// a^255 = 1 in the field
}

// The block's value at a^root: block[0] is the highest power, as the encoder writes it
static uint8_t rs_eval(const uint8_t *blk, size_t len, unsigned root)
{
	uint8_t x = gf_pow(2, root);
	uint8_t v = 0;

	for (size_t i = 0; i < len; i++) {
		v = (uint8_t)(gf_mul(v, x) ^ blk[i]);
	}
	return v;
}

// The header's parity is two symbols, so at most one symbol can be put right: for one error of size e at the position
// whose field element is X the syndromes are e and e X, which gives both back. A header that stays unsound after this
// is a packet this receiver cannot use: the specification discards it and searches again
static bool header_fix(uint8_t *blk, size_t len)
{
	uint8_t s0 = rs_eval(blk, len, 0);
	uint8_t s1 = rs_eval(blk, len, 1);

	if (s0 == 0 && s1 == 0) {
		return true;
	}
	if (s0 == 0) {
		return false;			// one error always moves s0
	}
	uint8_t x = gf_mul(s1, gf_inv(s0));	// the error's position: s1 / s0

	for (size_t j = 0; j < len; j++) {
		if (gf_pow(2, (unsigned)(len - 1u - j)) != x) {
			continue;
		}
		blk[j] ^= s0;			// e is s0, since the first root is zero
		return rs_eval(blk, len, 0) == 0 && rs_eval(blk, len, 1) == 0;
	}
	return false;
}

// The header as the encoder scrambled it, undone: the same register and start state as il2p.c's unscramble
static void descramble(const uint8_t *in, uint8_t *out, size_t len)
{
	unsigned state = 0x1F0u;

	memset(out, 0, len);
	for (size_t b = 0; b < len; b++) {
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

// How many bytes the payload blocks take for a payload of count bytes, in the 0.6 arithmetic: sixteen parity symbols a
// block of 239 bytes at most. It must agree with il2p.c's, since it decides how many bits are waited for
static bool payload_bytes_06(size_t count, size_t *out)
{
	size_t blocks, small, large, large_count, small_count;

	if (count == 0) {
		*out = 0;
		return true;
	}
	blocks = (count + 238u) / 239u;
	if (blocks > 5u) {
		return false;
	}
	small = count / blocks;
	large = small + 1u;
	large_count = count - blocks * small;
	small_count = blocks - large_count;
	*out = small_count * (small + 16u) + large_count * (large + 16u);
	return true;
}

// The same for the 0.5 arithmetic (two, four, six or eight parity symbols a block), which a station without the CRC
// still sends: the receiver waits for both lengths and takes whichever packet decodes
static bool payload_bytes_05(size_t count, size_t *out)
{
	size_t blocks, small, large, large_count, small_count, parity;

	if (count == 0) {
		*out = 0;
		return true;
	}
	blocks = (count + 246u) / 247u;
	if (blocks > 5u) {
		return false;
	}
	small = count / blocks;
	large = small + 1u;
	large_count = count - blocks * small;
	small_count = blocks - large_count;
	if (small <= 61u) {
		parity = 2;
	} else if (small <= 123u) {
		parity = 4;
	} else if (small <= 185u) {
		parity = 6;
	} else if (small <= 247u) {
		parity = 8;
	} else {
		return false;
	}
	*out = small_count * (small + parity) + large_count * (large + parity);
	return true;
}

// --- Sync word search ---

static unsigned ones24(uint32_t v)
{
	unsigned n = 0;

	v &= SYNC_MASK;
	while (v != 0) {
		v &= v - 1u;
		n++;
	}
	return n;
}

static bool sync_match(uint32_t window)
{
	return ones24(window ^ IL2P_SYNC_WORD) <= SYNC_ALLOWED;
}

// --- State changes ---

static void sync_search(il2p_rx_t *r);

// A packet that will not decode: its bytes are kept (the first of them, which is the header) for the debug link, and the
// search for the next sync starts again
static void drop(il2p_rx_t *r, uint8_t reason)
{
	r->drops++;
	r->last_reason = reason;
	r->last_have = r->have;
	r->last_len = (uint8_t)(r->have < sizeof(r->last) ? r->have : sizeof(r->last));
	memcpy(r->last, r->pkt, r->last_len);
	sync_search(r);
}

static void sync_search(il2p_rx_t *r)
{
	r->state = IL2P_RX_SYNC;
	r->have = 0;
	r->want = 0;
	r->want_short = 0;
	r->window = 0;
	r->cur = 0;
	r->cur_bits = 0;
}

void il2p_rx_reset(il2p_rx_t *r)
{
	if (r == NULL) {
		return;
	}
	sync_search(r);
}

void il2p_rx_init(il2p_rx_t *r, il2p_rx_frame_fn fn, void *ctx)
{
	if (r == NULL) {
		return;
	}
	memset(r, 0, sizeof(*r));
	r->fn = fn;
	r->ctx = ctx;
	sync_search(r);
}

void il2p_rx_set_inverted(il2p_rx_t *r, bool inverted)
{
	if (r != NULL) {
		r->inverted = inverted;
	}
}

// The header is in: put its one correctable symbol right, read the payload count and work out how long the packet is
// in either layout. The 0.6 form is always the longer one, its parity and CRC being more than the 0.5 form's
static void header_ready(il2p_rx_t *r)
{
	uint8_t blk[IL2P_HEADER_ENCODED];
	uint8_t hdr[IL2P_HEADER];
	bool type1 = false;
	size_t count = 0;
	size_t enc06 = 0, enc05 = 0;
	size_t len06, len05;

	memcpy(blk, r->pkt, sizeof(blk));
	if (!header_fix(blk, sizeof(blk))) {
		// The header does not repair. Its 13 bytes are unscrambled anyway and kept for the debug link: six readable
		// callsigns there mean the bits are right and only the parity is hurt; nonsense means the bits are wrong,
		// which is a different fault and a different fix (packet_il2p.c, pkt_il2p_last)
		descramble(blk, r->last, IL2P_HEADER);
		r->last_len = IL2P_HEADER;
		r->last_reason = 1;
		r->last_have = r->have;
		r->drops++;
		sync_search(r);
		return;
	}
	descramble(blk, hdr, sizeof(hdr));
	if (!il2p_header_parse(hdr, &type1, &count)) {
		// The parity repaired but the fields make no sense: keep the 13 bytes as they decoded, so the callsigns show
		// whether the bits are right (packet_il2p.c, pkt_il2p_last)
		memcpy(r->last, hdr, sizeof(hdr));
		r->last_len = (uint8_t)sizeof(hdr);
		r->last_reason = 2;
		r->last_have = r->have;
		r->drops++;
		sync_search(r);
		return;
	}
	// The top bit of the first header byte was 0.5's FEC level (a destination character holds six bits, then the UI
	// flag). 0.6 reserved it, but the 0.5 encoders set it for "max FEC": sixteen parity symbols a block, the same
	// block arithmetic 0.6 uses, and no trailing CRC. QtSoundModem's IL2P sends that form (il2p.c il2p_decode)
	bool max_fec = (hdr[0] & 0x80u) != 0;
	if (count > IL2P_RX_FRAME_MAX || !payload_bytes_06(count, &enc06) || !payload_bytes_05(count, &enc05)) {
		drop(r, 3);	// a count no packet can carry
		return;
	}
	len06 = IL2P_HEADER_ENCODED + enc06 + (max_fec ? 0u : IL2P_CRC_BYTES);
	len05 = IL2P_HEADER_ENCODED + enc05;
	if (len06 > IL2P_RX_PACKET_MAX) {
		drop(r, 3);	// longer than the buffer
		return;
	}
	// The corrected header goes back into the packet: the decoder then has nothing left to mend there, and the
	// parity symbols after it are the ones that arrived, which match it
	memcpy(r->pkt, blk, IL2P_HEADER);
	r->want = (uint16_t)len06;
	r->want_short = (uint16_t)(len05 < len06 ? len05 : len06);
	r->state = IL2P_RX_PAYLOAD;
}

// The bytes in so far: let the decoder correct and unscramble them. A packet that does not decode yet is kept while
// more bytes could still arrive (the 0.5 length first, then the 0.6 one); once all are in, it is dropped and the search
// starts again (the sender's retry brings it back)
static void packet_ready(il2p_rx_t *r)
{
	size_t n = 0;

	if (il2p_decode(r->pkt, r->have, r->out, sizeof(r->out), &n)) {
		r->frames++;
		if (r->fn != NULL) {
			r->fn(r->out, n, r->ctx);
		}
		sync_search(r);
	} else if (r->have >= r->want) {
		drop(r, 4);	// the header was sound and the body did not decode
	}
}

// One bit into the packet: bytes are assembled most significant bit first, and the byte that completes it is stored
// unless the packet buffer is full (which the length checks above have already ruled out)
static void take_bit(il2p_rx_t *r, bool bit)
{
	r->cur = (uint8_t)((r->cur << 1) | (bit ? 1u : 0u));
	if (++r->cur_bits < 8u) {
		return;
	}
	r->cur_bits = 0;
	if (r->have < IL2P_RX_PACKET_MAX) {
		r->pkt[r->have++] = r->cur;
	}
	r->cur = 0;
	if (r->state == IL2P_RX_HEADER && r->have == IL2P_HEADER_ENCODED) {
		header_ready(r);
	}
	// A packet is tried at the 0.5 length as soon as it could be one, then at every byte until the 0.6 length: the
	// layout that decodes is the one it was sent in
	if (r->state == IL2P_RX_PAYLOAD && r->have >= r->want_short) {
		packet_ready(r);
	}
}

void il2p_rx_bit(il2p_rx_t *r, bool mark)
{
	if (r == NULL) {
		return;
	}
	bool bit = mark != r->inverted;

	if (r->state == IL2P_RX_SYNC) {
		r->window = ((r->window << 1) | (bit ? 1u : 0u)) & SYNC_MASK;
		if (sync_match(r->window)) {
			r->syncs++;
			r->state = IL2P_RX_HEADER;
			r->have = 0;
			r->want = 0;
			r->cur = 0;
			r->cur_bits = 0;
		}
		return;
	}
	take_bit(r, bit);
}
