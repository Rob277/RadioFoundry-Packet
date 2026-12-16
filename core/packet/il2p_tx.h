// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// IL2P on the modem's tone sequence (il2p_tx.c): an AX.25 frame becomes the bits the AFSK modulator plays, which is the
// transmitter's half of what il2p_rx.c receives. Kept apart from the APRS engine so the same code builds a packet in
// the firmware and in the loop test that sends it through the modulator and back through the demodulator.
#ifndef RFOUNDRY_IL2P_TX_H
#define RFOUNDRY_IL2P_TX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "packet/il2p.h"

#define IL2P_TX_BODY_MAX	400u	// the longest encoded frame the codec makes, with room over
#define IL2P_TX_TAIL		3u	// 0x55 bytes after the packet: the demodulator's last bit needs audio after it

// Tone bits for one packet: preamble_bytes of 0x55, the sync word, the encoded frame and the tail. Writes into tones
// (tone_bytes, cleared first) and returns the bit count, 0 when the frame or the buffer cannot take it. Bit i of the
// sequence is bit i % 8 of byte i / 8, as aprs/hdlc.h reads the demodulator's tones
size_t il2p_tx_build(const uint8_t *ax25, size_t n, uint8_t *tones, size_t tone_bytes, uint8_t preamble_bytes);

#endif
