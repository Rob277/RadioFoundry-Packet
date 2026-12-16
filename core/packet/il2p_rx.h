// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The IL2P receiver (il2p_rx.c): the bit decisions of the 1200 baud demodulator in, AX.25 frames out, which is the
// half the encoder (il2p.h) leaves to the modem. The demodulator hands one bit at a time, the most significant bit of
// a byte first, 1 for a mark tone: the order the encoder writes.
//
// The state is in the caller's struct so the demodulator can hold two of them, one for each polarity, with no
// allocation. IL2P has no NRZI, so a receiver whose audio is wired the other way up sees every bit inverted: the
// second instance is exactness, not luck (il2p_rx_set_inverted).
#ifndef RFOUNDRY_IL2P_RX_H
#define RFOUNDRY_IL2P_RX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "packet/il2p.h"

// The longest AX.25 frame the encoder makes is 328 bytes (il2p.c), so this holds any frame it can send, with room
// over for a frame from another implementation
#define IL2P_RX_FRAME_MAX 330u
// Its header and payload blocks, with the 0.6 layout's worst case for a payload of that size: two blocks of 165 bytes
// with sixteen parity symbols each, and the four CRC bytes
#define IL2P_RX_PACKET_MAX 384u
// The bytes of a dropped packet kept for the debug link: enough for the header of any packet and the whole of a short
// one, which is what a station whose packets never decode is asked about
#define IL2P_RX_TAP 24u

typedef void (*il2p_rx_frame_fn)(const uint8_t *ax25, size_t n, void *ctx);

typedef enum { IL2P_RX_SYNC, IL2P_RX_HEADER, IL2P_RX_PAYLOAD } il2p_rx_state_t;

typedef struct il2p_rx_t {
	il2p_rx_frame_fn fn;
	void *ctx;
	uint8_t pkt[IL2P_RX_PACKET_MAX];	// the bytes received since the sync word
	uint16_t have;				// bytes of pkt filled
	uint16_t want;				// the longest packet the header's count allows (0.6, with the CRC)
	uint16_t want_short;			// the shortest (0.5, no CRC): a packet is tried at each length
	uint32_t window;			// the last 24 bits, the newest in the lowest bit
	uint32_t syncs;				// sync words matched (counters for the debug link)
	uint32_t frames;			// frames delivered
	uint32_t drops;				// packets that never decoded
	uint8_t last[IL2P_RX_TAP];		// the packet dropped last, as it was collected
	uint8_t last_len;
	uint8_t last_reason;			// why it was dropped: 1 header, 2 fields, 3 length, 4 body
	uint16_t last_have;			// bytes collected when it was dropped
	uint8_t out[IL2P_RX_FRAME_MAX];		// the AX.25 frame handed to fn
	uint8_t state;				// il2p_rx_state_t
	uint8_t cur;				// the byte being assembled, most significant bit first
	uint8_t cur_bits;
	bool inverted;				// the audio is the other way up: invert every bit
} il2p_rx_t;

void il2p_rx_init(il2p_rx_t *r, il2p_rx_frame_fn fn, void *ctx);
// Back to the sync search with everything else as it is (the counters, the callback, the polarity)
void il2p_rx_reset(il2p_rx_t *r);
// One bit decision: true for a mark tone. Never blocks and never allocates, so the demodulator can call it from the
// audio path
void il2p_rx_bit(il2p_rx_t *r, bool mark);
// The signal arrives inverted (IL2P sends no NRZI, so polarity matters): every bit is taken the other way round
void il2p_rx_set_inverted(il2p_rx_t *r, bool inverted);

#endif
