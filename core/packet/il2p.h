// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// Improved Layer 2 Protocol (IL2P) for the 1200 baud packet channel: an AX.25 frame in, the bytes the modem sends as
// bits out (docs/spec/packet.md). Reed-Solomon forward error correction instead of a frame check, a packet
// synchronous scrambler instead of bit stuffing, and a sync word instead of flags, so a frame the AX.25 receiver
// would have thrown away can still be corrected.
//
// What this file does not do: the preamble (0x55 bytes) and the sync word (0xF15E48) are the modem's, added around
// the bytes here. IL2P sends those bits as they are, without NRZI: a 1 is a mark tone, a 0 is a space tone.
//
// The AX.25 frame has no flags and no FCS, exactly what a KISS host frame carries, so the terminal, the node and the
// USB TNC keep speaking AX.25 and the format changes under them (the operator's "On air" setting).
#ifndef RFOUNDRY_IL2P_H
#define RFOUNDRY_IL2P_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define IL2P_SYNC_WORD		0xF15E48u	// 24 bits, most significant bit first
#define IL2P_PREAMBLE_BYTE	0x55u
#define IL2P_HEADER		13u		// control and addressing, before its parity
#define IL2P_HEADER_PARITY	2u		// Reed-Solomon symbols on the header
#define IL2P_HEADER_ENCODED	(IL2P_HEADER + IL2P_HEADER_PARITY)
#define IL2P_MAX_PAYLOAD	1023u		// the header's 10 bit byte count
#define IL2P_CRC_BYTES		4u		// the trailing CRC of 0.6, Hamming encoded

// A frame to the bytes after the sync word, in the 0.5 max-FEC form: the header with its parity and each payload block
// with its sixteen parity symbols, with no trailing CRC. Returns the byte count, or 0 when the frame does not fit in max
// (or is empty). A frame a Type 1 header cannot translate goes out as a Type 0 one, the whole AX.25 frame as the payload
size_t il2p_encode(const uint8_t *ax25, size_t n, uint8_t *out, size_t max);

// The bytes after the sync word back to an AX.25 frame, correcting what the Reed-Solomon blocks can. Takes the max-FEC
// form this file sends, the 0.6 form with its trailing CRC, and the plain 0.5 form; a 0.6 packet whose CRC does not check
// is refused. False when a block cannot be decoded or the frame does not fit
bool il2p_decode(const uint8_t *in, size_t n, uint8_t *ax25, size_t max, size_t *out_len);

// The 13 header bytes before scrambling, for tests and for the payload count: true when the AX.25 frame can use a
// Type 1 header (two addresses, no digipeaters, modulo 8, SIXBIT callsigns, a known PID), false when the caller must
// build a Type 0 one instead
bool il2p_header_build(const uint8_t *ax25, size_t n, uint8_t *hdr);
// The 13 header bytes back: false when they are not a header this codec can use (unknown type, bad count)
bool il2p_header_parse(const uint8_t *hdr, bool *type1, size_t *payload_len);

// How many bytes an encoded frame takes for an AX.25 frame of n bytes, without encoding it (the max-FEC form has no
// trailing CRC): the modem and the receiver size their buffers with this (0 when it cannot be encoded)
size_t il2p_encoded_size(size_t n);

#endif
