// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// IL2P on the packet station (packet.h): the receiver instances the AFSK demodulator feeds, and the check that keeps
// four of them from delivering one packet four times.
//
// The demodulator decides a tone per bit on two paths (the audio as received and high passed), and each path is fed
// twice: as it arrives and upside down, because IL2P sends no NRZI, so a receiver whose audio is wired in reverse sees
// every bit inverted. Correcting errors is the codec's work (il2p_rx.c); this file only feeds it and hands what it
// finds to the engine's receive path, which is where the terminal, the node and the USB TNC already listen.
#include "config.h"

#if CONFIG_PACKET

#include <string.h>
#include "packet/packet.h"
#include "packet/il2p_rx.h"
#include "aprs/aprs.h"
#include "hal_time.h"

#define RX_PATHS	2u	// aprs/afsk.h AFSK_PATHS: the audio as received, and high passed
#define RX_POLS		2u	// as it arrives, and inverted
#define DUP_MS		400u	// a copy of the same frame from another path or polarity, this soon after it

static il2p_rx_t rx[RX_PATHS][RX_POLS];
static bool on;			// IL2P is the station's on-air format
static bool ready;		// the receivers have been set up (they run for both ports)
static uint32_t delivered;	// frames handed to the engine, once each (the debug link)
// The receiver whose packet was dropped last, and its drop count as it was then: the bytes it collected are the whole
// evidence for a station that is heard and never decoded, so the debug link can show them
static const il2p_rx_t *last_drop;
static uint32_t last_drop_count[RX_PATHS][RX_POLS];
static uint8_t last[IL2P_RX_FRAME_MAX];	// the frame last delivered, for the copies to compare against
static size_t last_len;
static uint32_t last_ms;

// A frame the codec decoded: the same packet reaches up to four receivers, so a copy is dropped by its bytes
static void frame_in(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
	uint32_t now = hal_millis();

	if (n == 0 || n > sizeof(last)) {
		return;
	}
	if (n == last_len && memcmp(frame, last, n) == 0 && (uint32_t)(now - last_ms) < DUP_MS) {
		return;
	}
	memcpy(last, frame, n);
	last_len = n;
	last_ms = now;
	delivered++;
	pkt_rx_format(true);		// this frame came from an IL2P station
#if CONFIG_APRS_RX
	aprs_rx_frame(frame, n, now);	// the terminal, the node and the USB TNC decide what it is
#endif
}

// The format changed (the operator's "On air" row): the receivers start over, so a packet half received in the other
// format cannot be finished in this one
void pkt_il2p_set(bool enable)
{
	if (ready && enable == on) {
		return;
	}
	on = enable;
	ready = true;
	for (uint8_t p = 0; p < RX_PATHS; p++) {
		for (uint8_t k = 0; k < RX_POLS; k++) {
			il2p_rx_init(&rx[p][k], frame_in, NULL);
			il2p_rx_set_inverted(&rx[p][k], k != 0);
		}
	}
	last_len = 0;
	last_drop = NULL;
}

bool pkt_il2p(void)
{
	return on;
}

// The four receivers' counters side by side, for a station whose packets do or do not arrive: a sync word matched means
// the tones were heard, a frame delivered means the header and every block decoded
void pkt_il2p_stats(uint32_t *frames, uint32_t *syncs, uint32_t *drops)
{
	uint32_t s = 0, d = 0;

	for (uint8_t p = 0; p < RX_PATHS; p++) {
		for (uint8_t k = 0; k < RX_POLS; k++) {
			s += rx[p][k].syncs;
			d += rx[p][k].drops;
		}
	}
	*frames = delivered;
	*syncs = s;
	*drops = d;
}

// The bytes of the packet dropped last, as the receiver collected them after the sync word: a station that is heard
// (syncs and drops rising) and never decoded can be compared with what the codec expects, which is the whole diagnosis
const uint8_t *pkt_il2p_last(size_t *n)
{
	if (last_drop == NULL) {
		*n = 0;
		return NULL;
	}
	*n = last_drop->last_len;
	return last_drop->last;
}

// Why that packet was dropped and how much of it arrived: a body that failed with every byte in is a different fault
// from a packet that stopped short, and the two want different work
void pkt_il2p_last_info(uint8_t *reason, uint16_t *have)
{
	if (last_drop == NULL) {
		*reason = 0;
		*have = 0;
		return;
	}
	*reason = last_drop->last_reason;
	*have = last_drop->last_have;
}

// One bit from a demodulator path (aprs_ax25.c's receive path, through afsk.c's bit hook). Every receiver sees every
// bit: which path and which polarity the packet arrives on is not known in advance. The receivers run even when IL2P is
// not the operator's transmit format, so an IL2P caller can reach the node while the terminal sends AX.25
void pkt_il2p_rx_bit(uint8_t path, bool mark)
{
	if (!pkt_enabled() || path >= RX_PATHS) {
		return;	// packet is off: no receiver has audio to decode, and none of the four runs per bit
	}
	for (uint8_t k = 0; k < RX_POLS; k++) {
		il2p_rx_bit(&rx[path][k], mark);
		if (rx[path][k].drops != last_drop_count[path][k]) {
			last_drop_count[path][k] = rx[path][k].drops;
			last_drop = &rx[path][k];
		}
	}
}

#endif
