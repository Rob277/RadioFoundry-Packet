// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// Improved Layer 2 Protocol (il2p.h): an AX.25 frame to the bytes the modem sends, and back. Reed-Solomon FEC,
// packet synchronous scrambling, a sync word instead of flags, so a damaged frame is corrected instead of dropped.
//
// It sends the 0.5 max-FEC form — 239 byte blocks with sixteen parity symbols and no trailing CRC, which QtSoundModem
// and other 0.5-era receivers read — and it receives that form, the plain 0.5 form and the 0.6 form with its CRC, so a
// station with older firmware or with the CRC switched off is still heard.
//
// Nothing here is a table: the Galois field is multiplied eight shifts at a time, which is cheaper in RAM than the
// 768 byte log and antilog tables would be on a radio with almost none left, and a block arrives at 1200 baud so the
// time is there. The published test frames of the specification are in the host test beside the packet ones.
//
// Two places where the published text and the implementations in the field differ, followed here as the field does
// them (NinoTNC, Dire Wolf), because a frame has to be heard by those stations:
//   - the scrambler restarts for the header and for every payload block, not once for the packet
//   - a U frame whose two command bits are the same (both clear) goes out as a command, since one bit cannot carry
//     two: a decoder rebuilds it as command, which is why the second example frame of the specification does not
//     come back byte for byte in its destination address, only one bit of it
#include <string.h>
#include "packet/il2p.h"

#define AX25_ADDR		7u	// six characters shifted left, then the SSID byte
#define AX25_ADDRS		2u	// destination and source: a Type 1 header carries no digipeaters
#define AX25_HDR		(AX25_ADDR * AX25_ADDRS)
#define AX25_FRAME_MAX		328u	// 2 addresses, control, PID and 256 bytes of information (aprs/ax25.h)
#define BLOCK_MAX		255u	// the longest Reed-Solomon block, its parity included
#define PARITY_MAX		16u	// 0.5 used 2, 4, 6 or 8; 0.6 always 16, so eight symbols correctable
#define SYND_MAX		16u	// syndromes of a block: one per parity symbol
#define ERR_MAX			8u	// the positions a 16 parity block can put right
#define PARITY_06		16u
#define BLOCK_06		239u	// 0.6 payload bytes a block, its parity still inside 255
#define CRC_BYTES		4u	// the trailing CRC: four Hamming codewords

// --- Galois field, x^8 + x^4 + x^3 + x^2 + 1 ---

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

// The field's generator is 2, as in every Reed-Solomon code of the specification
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

// --- Reed-Solomon, first root zero, systematic ---

// The generator polynomial, x^nsym + g[nsym-1] x^(nsym-1) + ... + g[0], the product of (x - a^i) for i < nsym
static void rs_generator(unsigned nsym, uint8_t *g)
{
	unsigned len = 0;

	memset(g, 0, PARITY_MAX + 1u);
	g[0] = 1;
	len = 1;
	for (unsigned i = 0; i < nsym; i++) {
		uint8_t root = gf_pow(2, i);

		// (x + root) times what there is: the highest coefficient first
		for (unsigned j = len; j > 0; j--) {
			g[j] = (uint8_t)(g[j - 1] ^ gf_mul(g[j], root));
		}
		g[0] = gf_mul(g[0], root);
		len++;
	}
	// g[0..nsym] now holds the polynomial lowest power first, its top coefficient 1
}

static void rs_encode(const uint8_t *data, size_t len, unsigned nsym, uint8_t *parity)
{
	uint8_t g[PARITY_MAX + 1u];
	uint8_t rem[PARITY_MAX];

	rs_generator(nsym, g);
	memset(rem, 0, nsym);
	for (size_t i = 0; i < len; i++) {
		uint8_t f = (uint8_t)(data[i] ^ rem[0]);

		if (nsym > 1) {
			memmove(rem, rem + 1, nsym - 1u);
		}
		rem[nsym - 1u] = 0;
		for (unsigned j = 0; j < nsym; j++) {
			// g holds the polynomial lowest power first: the coefficient of x^(nsym-1-j) is g[nsym-1-j]
			rem[j] ^= gf_mul(g[nsym - 1u - j], f);
		}
	}
	memcpy(parity, rem, nsym);
}

// The received block's value at a^i
static uint8_t rs_eval(const uint8_t *blk, size_t len, unsigned root)
{
	uint8_t x = gf_pow(2, root);
	uint8_t v = 0;

	for (size_t i = 0; i < len; i++) {
		v = (uint8_t)(gf_mul(v, x) ^ blk[i]);
	}
	return v;
}

// The error locator's degree from the syndromes: Berlekamp and Massey's walk, for any nsym up to a block's parity
static unsigned rs_locator(const uint8_t *s, unsigned nsym, uint8_t *loc)
{
	uint8_t c[SYND_MAX + 1u], b[SYND_MAX + 1u], t[SYND_MAX + 1u];
	unsigned l = 0, m = 1;
	uint8_t last = 1;

	memset(c, 0, sizeof c);
	memset(b, 0, sizeof b);
	c[0] = 1;
	b[0] = 1;
	for (unsigned k = 0; k < nsym; k++) {
		uint8_t d = s[k];

		for (unsigned i = 1; i <= l; i++) {
			d ^= gf_mul(c[i], s[k - i]);
		}
		if (d == 0) {
			m++;
			continue;
		}
		uint8_t coef = gf_mul(d, gf_inv(last));

		memcpy(t, c, sizeof c);
		for (unsigned i = 0; i + m <= nsym; i++) {
			c[i + m] ^= gf_mul(coef, b[i]);
		}
		if (2u * l <= k) {
			l = k + 1u - l;
			memcpy(b, t, sizeof b);
			last = d;
			m = 1;
		} else {
			m++;
		}
	}
	memcpy(loc, c, nsym + 1u);
	return l;
}

// One symbol in each of the positions found, magnitudes from the first syndromes: the linear system
// S[k] = sum e[i] X[i]^k, solved by elimination in the field (at most eight unknowns)
static bool rs_magnitudes(const uint8_t *s, const uint8_t *x, unsigned n, uint8_t *e)
{
	uint8_t a[ERR_MAX][ERR_MAX + 1u];

	for (unsigned i = 0; i < n; i++) {
		uint8_t v = 1;		// the powers of this error's position, one row each

		for (unsigned k = 0; k < n; k++) {
			a[k][i] = v;
			v = gf_mul(v, x[i]);
		}
	}
	for (unsigned k = 0; k < n; k++) {
		a[k][n] = s[k];
	}
	for (unsigned col = 0; col < n; col++) {
		unsigned pivot = col;

		while (pivot < n && a[pivot][col] == 0) {
			pivot++;
		}
		if (pivot == n) {
			return false;
		}
		if (pivot != col) {
			for (unsigned j = col; j <= n; j++) {
				uint8_t tmp = a[col][j];

				a[col][j] = a[pivot][j];
				a[pivot][j] = tmp;
			}
		}
		uint8_t inv = gf_inv(a[col][col]);

		for (unsigned j = col; j <= n; j++) {
			a[col][j] = gf_mul(a[col][j], inv);
		}
		for (unsigned row = 0; row < n; row++) {
			if (row != col && a[row][col] != 0) {
				uint8_t f = a[row][col];

				for (unsigned j = col; j <= n; j++) {
					a[row][j] ^= gf_mul(f, a[col][j]);
				}
			}
		}
	}
	for (unsigned i = 0; i < n; i++) {
		e[i] = a[i][n];
	}
	return true;
}

// Correct what the block's parity can carry and say whether it is sound afterwards. True with nothing changed when
// the block was already good, so a caller can tell the two apart with its own counters
static bool rs_correct(uint8_t *blk, size_t len, unsigned nsym)
{
	uint8_t s[SYND_MAX];
	uint8_t loc[SYND_MAX + 1u];
	unsigned errors;

	for (unsigned i = 0; i < nsym; i++) {
		s[i] = rs_eval(blk, len, i);
	}
	bool clean = true;

	for (unsigned i = 0; i < nsym; i++) {
		if (s[i] != 0) {
			clean = false;
		}
	}
	if (clean) {
		return true;
	}
	errors = rs_locator(s, nsym, loc);
	if (errors == 0 || 2u * errors > nsym) {
		return false;
	}
	// The positions: an error at byte j has X = a^(len - 1 - j), and the locator is zero at 1/X
	uint8_t x[ERR_MAX];
	size_t pos[ERR_MAX];
	unsigned found = 0;

	for (size_t j = 0; j < len && found < errors; j++) {
		unsigned power = (unsigned)(len - 1u - j) % 255u;
		uint8_t xinv = gf_pow(2, (255u - power) % 255u);
		uint8_t v = loc[errors];

		for (unsigned i = errors; i > 0; i--) {
			v = (uint8_t)(gf_mul(v, xinv) ^ loc[i - 1u]);
		}
		if (v == 0) {
			pos[found] = j;
			x[found] = gf_pow(2, power);
			found++;
		}
	}
	if (found != errors) {
		return false;
	}
	uint8_t e[ERR_MAX];

	if (!rs_magnitudes(s, x, errors, e)) {
		return false;
	}
	for (unsigned i = 0; i < errors; i++) {
		blk[pos[i]] ^= e[i];
	}
	for (unsigned i = 0; i < nsym; i++) {
		if (rs_eval(blk, len, i) != 0) {
			return false;
		}
	}
	return true;
}

// --- The scrambler, x^9 + x^4 + 1 in Galois form ---
// A multiplicative scrambler with the state read five bits late, so five bits of the register are still to come out
// when the data ends: they are flushed as zeros. Both directions start from a fixed state, never from free-running
// noise, so one bit error stays one bit error.

static void scramble(const uint8_t *in, uint8_t *out, size_t len)
{
	unsigned state = 0x00Fu;
	bool skip = true;	// the register's five bit delay
	size_t ob = 0;
	uint8_t om = 0x80u;

	memset(out, 0, len);
	for (size_t ib = 0; ib < len; ib++) {
		for (unsigned im = 0x80u; im != 0; im >>= 1) {
			unsigned bit = (in[ib] & im) ? 1u : 0u;
			unsigned s = ((state >> 4) ^ state) & 1u;

			state = ((((bit ^ state) & 1u) << 9) | (state ^ ((state & 1u) << 4))) >> 1;
			if (ib == 0 && im == 0x04u) {
				skip = false;
			}
			if (!skip) {
				if (s && ob < len) {
					out[ob] |= om;
				}
				om >>= 1;
				if (om == 0) {
					om = 0x80u;
					ob++;
				}
			}
		}
	}
	for (unsigned k = 0; k < 5; k++) {
		unsigned s = ((state >> 4) ^ state) & 1u;

		state = ((((0u ^ state) & 1u) << 9) | (state ^ ((state & 1u) << 4))) >> 1;
		if (ob < len) {
			if (s) {
				out[ob] |= om;
			}
			om >>= 1;
			if (om == 0) {
				om = 0x80u;
				ob++;
			}
		}
	}
}

static void unscramble(const uint8_t *in, uint8_t *out, size_t len)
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

// --- The header's fields ---
// Bit numbering as the specification draws it: bit 0 is the least significant bit of a byte, and a field that spans
// bytes is written with its least significant bit in the last of them

static void field_put(uint8_t *h, unsigned bit, unsigned last, unsigned width, unsigned v)
{
	for (unsigned i = 0; i < width; i++) {
		if ((v >> i) & 1u) {
			h[last - i] |= (uint8_t)(1u << bit);
		}
	}
}

static unsigned field_get(const uint8_t *h, unsigned bit, unsigned last, unsigned width)
{
	unsigned v = 0;

	for (unsigned i = 0; i < width; i++) {
		v = (v << 1) | ((h[last - (width - 1u - i)] >> bit) & 1u);
	}
	return v;
}

// A callsign as DEC SIXBIT: printable character less 0x20, and only what a callsign may hold, so a decoder can tell a
// damaged header from a good one
static bool call_ok(const uint8_t *addr)
{
	bool pad = false;

	for (unsigned i = 0; i < 6; i++) {
		uint8_t c = (uint8_t)(addr[i] >> 1);

		if (c == ' ') {
			pad = true;
		} else if (pad || !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
			return false;
		}
	}
	return true;
}

static int pid_code(uint8_t pid)
{
	switch (pid) {
	case 0x20: return 0x2;	// AX.25 layer 3
	case 0x01: return 0x3;	// ISO 8208
	case 0x06: return 0x4;	// compressed TCP/IP
	case 0x07: return 0x5;	// uncompressed TCP/IP
	case 0x08: return 0x6;	// segmentation fragment
	case 0xCC: return 0xB;	// ARPA internet
	case 0xCD: return 0xC;	// ARPA address resolution
	case 0xCE: return 0xD;	// FlexNet
	case 0xCF: return 0xE;	// TheNET
	case 0xF0: return 0xF;	// no layer 3
	default: return -1;
	}
}

static uint8_t pid_ax25(unsigned code)
{
	static const uint8_t table[16] = { 0xF0, 0xF0, 0x20, 0x01, 0x06, 0x07, 0x08, 0x08,
					   0x08, 0x08, 0x08, 0xCC, 0xCD, 0xCE, 0xCF, 0xF0 };

	return table[code & 0x0Fu];
}

// The AX.25 control byte of each U frame the Type 1 header can carry, the three bits it keeps and the two it implies
static const uint8_t u_ax25[8] = { 0x2F, 0x43, 0x0F, 0x63, 0x87, 0x03, 0xAF, 0xE3 };
#define U_UI		5u	// the one with a PID

static bool header_type1(const uint8_t *f, size_t n, uint8_t *hdr, size_t *info_len)
{
	if (n < AX25_HDR + 1u) {
		return false;
	}
	// Two addresses: the destination's extension bit clear, the source's set (no digipeaters, no modulo 128)
	if ((f[6] & 0x01u) != 0 || (f[13] & 0x01u) == 0) {
		return false;
	}
	if (!call_ok(f) || !call_ok(f + AX25_ADDR)) {
		return false;
	}
	unsigned dest_ssid = (f[6] >> 1) & 0x0Fu;
	unsigned src_ssid = (f[13] >> 1) & 0x0Fu;
	bool dest_c = (f[6] & 0x80u) != 0;
	bool src_c = (f[13] & 0x80u) != 0;
	uint8_t control = f[AX25_HDR];
	unsigned pid;
	unsigned coded;
	bool ui = false;

	if ((control & 0x01u) == 0) {			// I frame: always a command, N(R) and N(S)
		if (n < AX25_HDR + 2u) {
			return false;
		}
		int p = pid_code(f[AX25_HDR + 1u]);

		if (p < 0) {
			return false;
		}
		pid = (unsigned)p;
		unsigned ns = (control >> 1) & 0x07u, pf = (control >> 4) & 0x01u;
		unsigned nr = (control >> 5) & 0x07u;

		coded = (pf << 6) | (nr << 3) | ns;
		*info_len = n - (AX25_HDR + 2u);
	} else if ((control & 0x03u) == 0x01u) {	// S frame: one bit for the command, N(R), the two bit opcode
		if (dest_c == src_c) {
			return false;			// one bit cannot carry both clear or both set: transparent instead
		}
		unsigned opcode = (control >> 2) & 0x03u, pf = (control >> 4) & 0x01u;
		unsigned nr = (control >> 5) & 0x07u;

		pid = 0;
		coded = (pf << 6) | (nr << 3) | ((dest_c ? 1u : 0u) << 2) | opcode;
		*info_len = n - (AX25_HDR + 1u);
	} else {					// U frame: three bits of opcode, the command bit, P/F
		unsigned op = 8;

		for (unsigned i = 0; i < 8; i++) {
			if ((uint8_t)(control & ~0x10u) == u_ax25[i]) {
				op = i;
			}
		}
		if (op == 8) {
			return false;			// SABME and the rest of the long opcodes
		}
		unsigned pf = (control >> 4) & 0x01u;
		// One bit for the command bit of the two addresses: the destination's, as the specification's own example
		// frame has it. A frame with both bits clear comes back as a response (its source bit set), the one change
		// IL2P's header makes to a frame and the reason the specification's second example differs by one bit
		bool cmd = dest_c;

		ui = op == U_UI;
		if (ui) {
			if (n < AX25_HDR + 2u) {
				return false;
			}
			int p = pid_code(f[AX25_HDR + 1u]);

			if (p < 0) {
				return false;
			}
			pid = (unsigned)p;
			*info_len = n - (AX25_HDR + 2u);
		} else {
			pid = 1;			// "a U frame that is not UI"
			*info_len = n - (AX25_HDR + 1u);
		}
		coded = (pf << 6) | (op << 3) | ((cmd ? 1u : 0u) << 2);
	}
	if (*info_len > IL2P_MAX_PAYLOAD) {
		return false;
	}
	memset(hdr, 0, IL2P_HEADER);
	for (unsigned i = 0; i < 6; i++) {
		hdr[i] = (uint8_t)((f[i] >> 1) - 0x20u);		// destination
		hdr[6u + i] = (uint8_t)((f[AX25_ADDR + i] >> 1) - 0x20u);	// source
	}
	hdr[12] = (uint8_t)((src_ssid & 0x0Fu) | ((dest_ssid & 0x0Fu) << 4));
	if (ui) {
		hdr[0] |= 0x40u;
	}
	field_put(hdr, 6, 4, 4, pid);
	field_put(hdr, 6, 11, 7, coded);
	field_put(hdr, 7, 11, 10, (unsigned)*info_len);
	hdr[1] |= 0x80u;	// Type 1
	return true;
}

static void header_type0(size_t frame_len, uint8_t *hdr)
{
	memset(hdr, 0, IL2P_HEADER);
	field_put(hdr, 7, 11, 10, (unsigned)frame_len);
}

bool il2p_header_build(const uint8_t *ax25, size_t n, uint8_t *hdr)
{
	size_t info;

	if (ax25 == NULL || hdr == NULL || n == 0 || n > IL2P_MAX_PAYLOAD) {
		return false;
	}
	if (header_type1(ax25, n, hdr, &info)) {
		return true;
	}
	header_type0(n, hdr);
	return false;
}

bool il2p_header_parse(const uint8_t *hdr, bool *type1, size_t *payload_len)
{
	if (hdr == NULL) {
		return false;
	}
	bool t1 = (hdr[1] & 0x80u) != 0;
	size_t count = field_get(hdr, 7, 11, 10);

	if (count > IL2P_MAX_PAYLOAD) {
		return false;
	}
	if (t1) {
		// A Type 1 header's addresses must be callsigns: noise that passed the parity has none
		for (unsigned i = 0; i < 12; i++) {
			uint8_t c = (uint8_t)((hdr[i] & 0x3Fu) + 0x20u);

			if (c != ' ' && !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
				return false;
			}
		}
	}
	if (type1 != NULL) {
		*type1 = t1;
	}
	if (payload_len != NULL) {
		*payload_len = count;
	}
	return true;
}

// The AX.25 header a Type 1 header stands for: 15 bytes, 16 with a PID
static bool header_expand(const uint8_t *hdr, uint8_t *f, size_t max, size_t *hlen, size_t *info_len)
{
	unsigned coded = field_get(hdr, 6, 11, 7);
	unsigned pid = field_get(hdr, 6, 4, 4);
	bool ui = (hdr[0] & 0x40u) != 0;
	unsigned dest_ssid = (hdr[12] >> 4) & 0x0Fu;
	unsigned src_ssid = hdr[12] & 0x0Fu;
	bool cmd;

	if (pid == 0) {				// S frame: P/F N(R) C S S
		cmd = (coded & 0x04u) != 0;
	} else if (pid == 1) {			// U frame without a PID
		cmd = (coded & 0x04u) != 0;
	} else {				// I frame, or UI: with a PID
		cmd = ui ? ((coded & 0x04u) != 0) : true;
	}
	for (unsigned i = 0; i < 6; i++) {
		// SIXBIT back to ASCII, then the AX.25 shift: a space pads a short callsign
		f[i] = (uint8_t)(((uint8_t)(hdr[i] & 0x3Fu) + 0x20u) << 1);
		f[AX25_ADDR + i] = (uint8_t)(((uint8_t)(hdr[6u + i] & 0x3Fu) + 0x20u) << 1);
	}
	f[6] = (uint8_t)(0x60u | (cmd ? 0x80u : 0u) | ((dest_ssid & 0x0Fu) << 1));
	f[13] = (uint8_t)(0x61u | (cmd ? 0u : 0x80u) | ((src_ssid & 0x0Fu) << 1));
	unsigned control;

	if (pid == 0) {
		unsigned nr = (coded >> 3) & 0x07u, pf = (coded >> 6) & 0x01u;

		control = (nr << 5) | (pf << 4) | ((coded & 0x03u) << 2) | 0x01u;
	} else if (pid == 1) {
		unsigned op = (coded >> 3) & 0x07u, pf = (coded >> 6) & 0x01u;

		if (op >= 8) {
			return false;
		}
		control = (uint8_t)(u_ax25[op] | (pf << 4));
		if ((control & 0xEFu) == 0x03u) {
			return false;			// UI carries a PID: pid 1 with it never happens
		}
	} else if (ui) {
		unsigned pf = (coded >> 6) & 0x01u;

		control = 0x03u | (pf << 4);
	} else {
		unsigned ns = coded & 0x07u, nr = (coded >> 3) & 0x07u, pf = (coded >> 6) & 0x01u;

		control = (ns << 1) | (nr << 5) | (pf << 4);
	}
	if (max < AX25_HDR + 1u) {
		return false;
	}
	f[AX25_HDR] = (uint8_t)control;
	if (pid != 0 && pid != 1) {
		if (max < AX25_HDR + 2u) {
			return false;
		}
		f[AX25_HDR + 1u] = pid_ax25(pid);
		*hlen = AX25_HDR + 2u;
	} else {
		*hlen = AX25_HDR + 1u;
	}
	*info_len = field_get(hdr, 7, 11, 10);
	return true;
}

// --- Payload blocks ---

typedef struct {
	size_t count, blocks, small, large, large_count, small_count, parity;
} payload_t;

// The 0.6 block arithmetic, which this codec sends in the max-FEC form: blocks of 239 payload bytes at most, sixteen
// parity symbols each.
// The large blocks, one byte more, come first as the specification lays them out
static bool payload_compute(payload_t *p, size_t count)
{
	p->count = count;
	if (count == 0) {
		memset(p, 0, sizeof *p);
		return true;
	}
	p->blocks = (count + BLOCK_06 - 1u) / BLOCK_06;
	p->small = count / p->blocks;
	p->large = p->small + 1u;
	p->large_count = count - p->blocks * p->small;
	p->small_count = p->blocks - p->large_count;
	p->parity = PARITY_06;
	return p->blocks <= 5u;
}

// The 0.5 arithmetic: two, four, six or eight parity symbols a block of 247 bytes at most. The receiver still takes
// these, because a station with the older codec, or with the CRC switched off, sends them
static bool payload_compute_legacy(payload_t *p, size_t count)
{
	p->count = count;
	if (count == 0) {
		memset(p, 0, sizeof *p);
		return true;
	}
	p->blocks = (count + 246u) / 247u;
	p->small = count / p->blocks;
	p->large = p->small + 1u;
	p->large_count = count - p->blocks * p->small;
	p->small_count = p->blocks - p->large_count;
	if (p->small <= 61u) {
		p->parity = 2;
	} else if (p->small <= 123u) {
		p->parity = 4;
	} else if (p->small <= 185u) {
		p->parity = 6;
	} else if (p->small <= 247u) {
		p->parity = 8;
	} else {
		return false;
	}
	return p->blocks <= 5u;
}

static size_t payload_encoded(const payload_t *p)
{
	return p->small_count * (p->small + p->parity) + p->large_count * (p->large + p->parity);
}

static size_t payload_encode(const uint8_t *payload, const payload_t *p, uint8_t *out)
{
	static uint8_t scr[BLOCK_MAX];		// one block scrambled, before its parity
	uint8_t parity[PARITY_MAX];
	size_t o = 0;
	const uint8_t *in = payload;

	for (size_t b = 0; b < p->large_count; b++) {
		scramble(in, scr, p->large);
		rs_encode(scr, p->large, (unsigned)p->parity, parity);
		memcpy(out + o, scr, p->large);
		memcpy(out + o + p->large, parity, p->parity);
		in += p->large;
		o += p->large + p->parity;
	}
	for (size_t b = 0; b < p->small_count; b++) {
		scramble(in, scr, p->small);
		rs_encode(scr, p->small, (unsigned)p->parity, parity);
		memcpy(out + o, scr, p->small);
		memcpy(out + o + p->small, parity, p->parity);
		in += p->small;
		o += p->small + p->parity;
	}
	return o;
}

static bool payload_decode(const uint8_t *in, const payload_t *p, uint8_t *out, size_t max)
{
	static uint8_t blk[BLOCK_MAX];
	size_t i = 0;
	uint8_t *o = out;

	// The room needed is the payload's own: the parity symbols are read from `in`, never written here
	if (p->count > max) {
		return false;
	}
	for (size_t b = 0; b < p->large_count; b++) {
		memcpy(blk, in + i, p->large + p->parity);
		if (!rs_correct(blk, p->large + p->parity, (unsigned)p->parity)) {
			return false;
		}
		unscramble(blk, o, p->large);	// the parity symbols stay behind: they are not data
		o += p->large;
		i += p->large + p->parity;
	}
	for (size_t b = 0; b < p->small_count; b++) {
		memcpy(blk, in + i, p->small + p->parity);
		if (!rs_correct(blk, p->small + p->parity, (unsigned)p->parity)) {
			return false;
		}
		unscramble(blk, o, p->small);
		o += p->small;
		i += p->small + p->parity;
	}
	return true;
}

// --- The trailing CRC of 0.6 ("IL2P+CRC", a NinoTNC's IL2Pc) ---
// CRC-16-CCITT over the whole AX.25 frame before any IL2P work, the same calculation as the frame's own FCS. It is sent
// after the last payload block, outside the Reed-Solomon part, so it is protected on its own: a (7,4) Hamming code over
// each 4-bit nibble, the high nibble first, each codeword with a zero in its top bit.

static uint16_t crc16(const uint8_t *p, size_t n)
{
	uint16_t crc = 0xFFFFu;

	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) {
			crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
		}
	}
	return (uint16_t)~crc;
}

// The specification's decode table, indexed by the 7-bit codeword: the nearest nibble, so a damaged bit is put right
static const uint8_t hamming_rx[128] = {
	0x0, 0x0, 0x0, 0x3, 0x0, 0x5, 0xe, 0x7, 0x0, 0x9, 0xe, 0xb, 0xe, 0xd, 0xe, 0xe,
	0x0, 0x3, 0x3, 0x3, 0x4, 0xd, 0x6, 0x3, 0x8, 0xd, 0xa, 0x3, 0xd, 0xd, 0xe, 0xd,
	0x0, 0x5, 0x2, 0xb, 0x5, 0x5, 0x6, 0x5, 0x8, 0xb, 0xb, 0xb, 0xc, 0x5, 0xe, 0xb,
	0x8, 0x1, 0x6, 0x3, 0x6, 0x5, 0x6, 0x6, 0x8, 0x8, 0x8, 0xb, 0x8, 0xd, 0x6, 0xf,
	0x0, 0x9, 0x2, 0x7, 0x4, 0x7, 0x7, 0x7, 0x9, 0x9, 0xa, 0x9, 0xc, 0x9, 0xe, 0x7,
	0x4, 0x1, 0xa, 0x3, 0x4, 0x4, 0x4, 0x7, 0xa, 0x9, 0xa, 0xa, 0x4, 0xd, 0xa, 0xf,
	0x2, 0x1, 0x2, 0x2, 0xc, 0x5, 0x2, 0x7, 0xc, 0x9, 0x2, 0xb, 0xc, 0xc, 0xc, 0xf,
	0x1, 0x1, 0x2, 0x1, 0x4, 0x1, 0x6, 0xf, 0x8, 0x1, 0xa, 0xf, 0xc, 0xf, 0xf, 0xf,
};

static uint16_t crc_get(const uint8_t *in)
{
	return (uint16_t)(((uint16_t)hamming_rx[in[0] & 0x7Fu] << 12) | ((uint16_t)hamming_rx[in[1] & 0x7Fu] << 8) |
			  ((uint16_t)hamming_rx[in[2] & 0x7Fu] << 4) | hamming_rx[in[3] & 0x7Fu]);
}

// --- The whole frame ---

// The most an AX.25 frame of n bytes takes: a Type 0 header carries the whole frame, a Type 1 one less, so this bound
// holds for either and the modem can size its buffer once. The max-FEC form has no trailing CRC
size_t il2p_encoded_size(size_t n)
{
	payload_t p;

	if (n == 0 || n > AX25_FRAME_MAX || !payload_compute(&p, n)) {
		return 0;
	}
	return IL2P_HEADER_ENCODED + payload_encoded(&p);
}

size_t il2p_encode(const uint8_t *ax25, size_t n, uint8_t *out, size_t max)
{
	uint8_t hdr[IL2P_HEADER];
	size_t info = 0;
	bool type1;
	payload_t p;
	const uint8_t *payload;
	size_t plen;
	size_t enc;

	if (ax25 == NULL || out == NULL || n == 0 || n > AX25_FRAME_MAX) {
		return 0;
	}
	type1 = header_type1(ax25, n, hdr, &info);
	if (type1) {
		payload = ax25 + (n - info);
		plen = info;
	} else {
		header_type0(n, hdr);
		payload = ax25;
		plen = n;
	}
	if (!payload_compute(&p, plen)) {
		return 0;
	}
	enc = payload_encoded(&p);
	if (IL2P_HEADER_ENCODED + enc > max) {
		return 0;
	}
	// 0.5's FEC level bit means "max FEC": sixteen parity symbols a block, which is the layout this codec sends. 0.6
	// reserved the bit and always sends sixteen, so a 0.6 receiver reads the blocks the same either way; a 0.5-era
	// receiver takes the parity count from it, and without it reads our sixteen parity symbols as the baseline two,
	// four, six or eight and never finds the end of the block. QtSoundModem's IL2P is that receiver: with the bit
	// clear it decoded every frame without a payload and none with one
	hdr[0] |= 0x80u;
	scramble(hdr, out, IL2P_HEADER);		// the header is scrambled, then its parity covers the scrambled bytes
	rs_encode(out, IL2P_HEADER, IL2P_HEADER_PARITY, out + IL2P_HEADER);
	if (plen != 0) {
		payload_encode(payload, &p, out + IL2P_HEADER_ENCODED);
	}
	// Max FEC carries no trailing CRC: the 0.5 receivers that need the bit set read the blocks and stop there
	return IL2P_HEADER_ENCODED + enc;
}

// The AX.25 frame a header and a payload layout stand for: the address and control bytes from the IL2P header, then the
// payload blocks. True when every block decodes and the frame fits
static bool frame_build(const uint8_t *in, const payload_t *p, bool type1, const uint8_t *hdr, uint8_t *ax25,
			size_t max, size_t *out_len)
{
	size_t hlen = 0;

	if (type1) {
		size_t info;

		if (!header_expand(hdr, ax25, max, &hlen, &info) || info != p->count) {
			return false;
		}
	}
	if (hlen + p->count > max) {
		return false;
	}
	if (p->count != 0 && !payload_decode(in + IL2P_HEADER_ENCODED, p, ax25 + hlen, max - hlen)) {
		return false;
	}
	*out_len = hlen + p->count;
	return true;
}

// The bytes after the sync word back to an AX.25 frame. Three layouts are tried: the max-FEC form this codec sends
// (0.5's bit set, sixteen parity symbols a block, no CRC), the 0.6 form with its trailing CRC, and the plain 0.5 form.
// A 0.6 packet whose CRC is there and does not check is refused
bool il2p_decode(const uint8_t *in, size_t n, uint8_t *ax25, size_t max, size_t *out_len)
{
	static uint8_t blk[IL2P_HEADER_ENCODED];
	uint8_t hdr[IL2P_HEADER];
	bool type1;
	size_t count;
	payload_t p06, p05;
	size_t got = 0;

	if (in == NULL || ax25 == NULL || n < IL2P_HEADER_ENCODED) {
		return false;
	}
	memcpy(blk, in, IL2P_HEADER_ENCODED);
	if (!rs_correct(blk, IL2P_HEADER_ENCODED, IL2P_HEADER_PARITY)) {
		return false;
	}
	unscramble(blk, hdr, IL2P_HEADER);
	if (!il2p_header_parse(hdr, &type1, &count)) {
		return false;
	}
	// 0.5's FEC level bit: 0.6 reserved it, but the 0.5 encoders in the field set it to mean "max FEC", sixteen parity
	// symbols a block, which is the block arithmetic 0.6 uses anyway (payload_compute). Such a packet carries no
	// trailing CRC, so it is decoded without one. QtSoundModem's IL2P sends this form
	bool max_fec = (hdr[0] & 0x80u) != 0;
	if (!payload_compute(&p06, count) || !payload_compute_legacy(&p05, count)) {
		return false;
	}
	if (max_fec) {
		// Max FEC: sixteen parity symbols a block and no CRC. The body is the 0.6 block layout without the last four
		// bytes, so it is decoded by the same arithmetic, and the CRC test below does not apply
		if (n >= IL2P_HEADER_ENCODED + payload_encoded(&p06) &&
		    frame_build(in, &p06, type1, hdr, ax25, max, &got)) {
			if (out_len != NULL) {
				*out_len = got;
			}
			return true;
		}
		return false;
	}
	// 0.6 is always the longer form (more parity, plus the CRC), so a 0.5 packet is never taken for one
	if (n >= IL2P_HEADER_ENCODED + payload_encoded(&p06) + CRC_BYTES) {
		if (frame_build(in, &p06, type1, hdr, ax25, max, &got)) {
			if (crc_get(in + IL2P_HEADER_ENCODED + payload_encoded(&p06)) == crc16(ax25, got)) {
				if (out_len != NULL) {
					*out_len = got;
				}
				return true;
			}
			return false;		// present and wrong: a damaged packet, not a plain one
		}
		return false;		// enough bytes for the 0.6 form: do not take a damaged one as 0.5
	}
	if (n >= IL2P_HEADER_ENCODED + payload_encoded(&p05) && frame_build(in, &p05, type1, hdr, ax25, max, &got)) {
		if (out_len != NULL) {
			*out_len = got;
		}
		return true;
	}
	return false;
}
