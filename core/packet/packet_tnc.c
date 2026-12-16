// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The radio as a modem for a station on the USB port (packet.h): a KISS data frame from the host goes out over the air
// as it is, and every frame the receiver hears goes back to the host. Nothing here keeps a session, answers a connect
// or acks a frame: the phone's BBS or node does that, which is what a TNC is.
//
// The pieces are the ones the terminal already uses. The KISS codec is the APRS engine's (core/aprs/kiss.h); the modem
// is the borrowed AFSK one, so a frame from the host waits in aprs_queue_packet_frame()'s queue with the same keying,
// TX delay and carrier sense as a beacon; and a received frame arrives in aprs_rx_frame() before APRS looks at it (the
// hook there gives it to this file first). One program has the modem: while this is on the on-radio terminal hears
// nothing, and the node does not answer.
#include "config.h"

#if CONFIG_PACKET

#include "packet/packet.h"

#if CONFIG_HOSTLINK
#include <string.h>
#include "aprs/aprs.h"
#include "aprs/aprs_host.h"
#include "aprs/kiss.h"
#include "hostlink/hostlink.h"

#define TNC_RING	1024u	// bytes waiting for the host: a few frames, so a host that reads a moment late loses none
#define TNC_ENCODED	(2u * KISS_FRAME_MAX + 2u)	// one frame as KISS escapes it, worst case

static bool on;
static kiss_dec_t dec;
static uint8_t ring[TNC_RING];
static volatile uint16_t r_head, r_tail;	// the radio task writes at r_head, the host link task reads at r_tail
static uint8_t enc_buf[TNC_ENCODED];	// the radio task's receive path encodes here, then copies into the ring
static uint32_t lost;		// frames the host was not reading in time
static uint32_t in_frames, tx_frames, drop_frames;	// from the host, queued to the modem, refused (the debug link)

// One frame from the host. KISS data (command 0) carries an AX.25 frame without its FCS: it goes to the modem as it is.
// TXDELAY, persistence and the slot time are the radio's own settings, as for an APRS frame (aprs.md 9)
static void host_frame(const uint8_t *f, size_t n)
{
	in_frames++;
	if (n < 2 || (f[0] >> 4) != 0) {
		drop_frames++;	// a frame for another port, or a command with nothing after it
		return;
	}
	if ((f[0] & 0x0Fu) == KISS_CMD_DATA) {
		bool ok = pkt_il2p() ? aprs_queue_packet_frame_il2p(f + 1, n - 1) : aprs_queue_packet_frame(f + 1, n - 1);
		if (ok) {
			tx_frames++;
		} else {
			drop_frames++;	// the engine is not ready or its queue is full: the host's T1 retries it
		}
	}
}

static bool claims(uint8_t b)
{
	return on && b == KISS_FEND;
}

static bool in_frame(void)
{
	return !kiss_dec_idle(&dec);
}

static void feed(const uint8_t *buf, size_t len, uint32_t now_ms)
{
	(void)now_ms;
	for (size_t i = 0; i < len; i++) {
		size_t n = kiss_dec_byte(&dec, buf[i]);
		if (n != 0) {
			host_frame(dec.buf, n);
		}
	}
}

static size_t output(uint8_t *buf, size_t max)
{
	size_t n = 0;
	while (n < max && r_tail != r_head) {
		buf[n++] = ring[r_tail];
		r_tail = (uint16_t)((r_tail + 1u) % TNC_RING);
	}
	return n;
}

static const hostlink_tnc_t tnc = {
	.claims = claims,
	.feed = feed,
	.in_frame = in_frame,
	.output = output,
};

bool pkt_tnc_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)now_ms;
	if (!on || frame == NULL || n == 0) {
		return false;
	}
	size_t len = kiss_encode(KISS_CMD_DATA, frame, n, enc_buf, sizeof enc_buf);
	if (len == 0) {
		return true;	// too long for KISS: nothing APRS would want either
	}
	// Check the room for the whole frame first: a partly written KISS frame is worse than a dropped one
	uint16_t tail = r_tail;
	size_t used = (size_t)((r_head + TNC_RING - tail) % TNC_RING);
	if (len > (size_t)(TNC_RING - 1u) - used) {
		lost++;			// the host is not reading: keep what is there, drop this frame
		return true;
	}
	for (size_t i = 0; i < len; i++) {
		ring[r_head] = enc_buf[i];
		r_head = (uint16_t)((r_head + 1u) % TNC_RING);
	}
	return true;
}

bool pkt_tnc_on(void)
{
	return on;
}

uint32_t pkt_tnc_lost(void)
{
	return lost;
}

void pkt_tnc_stats(uint32_t *in, uint32_t *tx, uint32_t *drop)
{
	*in = in_frames;
	*tx = tx_frames;
	*drop = drop_frames;
}

// The host port's TNC, or APRS's again. The terminal's channel must be taken already (pkt_radio_apply): this file
// changes nothing about the radio
void pkt_tnc_set(bool enable)
{
	if (enable == on) {
		return;
	}
	on = enable;
	kiss_dec_init(&dec);
	r_head = r_tail = 0;
	lost = 0;
	if (on) {
		hostlink_set_tnc(&tnc);
	} else {
		aprs_host_start();	// KISS on USB is APRS's again
	}
}

#else	// !CONFIG_HOSTLINK: no host port for the USB TNC; the terminal and node still run

bool pkt_tnc_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)frame;
	(void)n;
	(void)now_ms;
	return false;
}

bool pkt_tnc_on(void)
{
	return false;
}

uint32_t pkt_tnc_lost(void)
{
	return 0;
}

void pkt_tnc_stats(uint32_t *in, uint32_t *tx, uint32_t *drop)
{
	*in = 0;
	*tx = 0;
	*drop = 0;
}

void pkt_tnc_set(bool enable)
{
	(void)enable;
}

#endif	// CONFIG_HOSTLINK

#endif
