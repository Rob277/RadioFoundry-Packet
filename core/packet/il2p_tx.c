// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The IL2P transmission as tone bits (il2p_tx.h): the preamble, the sync word and the encoded frame, with a short tail.
//
// The tail is not in the protocol: it is twelve 0x55 bits after the last packet bit. The demodulator emits a bit when
// its clock wraps, so the final bit of a packet is only decided once there is still audio after it. AX.25 has the same
// need and answers it with its closing flags; IL2P ends by byte count, so three more bytes carry the last bit out.
#include "config.h"

#if CONFIG_PACKET

#include <string.h>
#include "packet/il2p_tx.h"

#define TONES_MAX_BITS(tone_bytes) ((uint32_t)(tone_bytes) * 8u)

// Bytes go in most significant bit first: IL2P sends a 1 as a mark tone and a 0 as a space, with no NRZI to flip them
static bool put(uint8_t *tones, uint32_t *n, uint32_t max_bits, const uint8_t *b, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		for (int k = 7; k >= 0; k--) {
			if (*n >= max_bits) {
				return false;
			}
			if ((b[i] >> k) & 1u) {
				tones[*n >> 3] |= (uint8_t)(1u << (*n & 7u));
			}
			(*n)++;
		}
	}
	return true;
}

size_t il2p_tx_build(const uint8_t *ax25, size_t n, uint8_t *tones, size_t tone_bytes, uint8_t preamble_bytes)
{
	static uint8_t body[IL2P_TX_BODY_MAX];
	uint8_t sync[3] = { (uint8_t)(IL2P_SYNC_WORD >> 16), (uint8_t)(IL2P_SYNC_WORD >> 8), (uint8_t)IL2P_SYNC_WORD };
	uint8_t pre = IL2P_PREAMBLE_BYTE;
	uint8_t tail[IL2P_TX_TAIL];
	uint32_t max = TONES_MAX_BITS(tone_bytes);
	uint32_t nbits = 0;

	if (ax25 == NULL || tones == NULL || n == 0) {
		return 0;
	}
	memset(tones, 0, tone_bytes);
	memset(tail, IL2P_PREAMBLE_BYTE, sizeof(tail));
	// 0x55 bytes first: the receiver's clock locks on their transitions before any data arrives
	for (uint8_t i = 0; i < preamble_bytes; i++) {
		if (!put(tones, &nbits, max, &pre, 1)) {
			return 0;
		}
	}
	if (!put(tones, &nbits, max, sync, sizeof(sync))) {
		return 0;
	}
	size_t len = il2p_encode(ax25, n, body, sizeof(body));
	if (len == 0 || !put(tones, &nbits, max, body, len)) {
		return 0;
	}
	if (!put(tones, &nbits, max, tail, sizeof(tail))) {
		return 0;
	}
	return nbits;
}

#endif
