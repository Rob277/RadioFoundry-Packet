// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Rob277
// The Tools menu keys on the trimmed build (no USB network, SFR, roaming or Zone Share; YSF and Packet built), with
// Zone Share for the waiting offer's shared key 0, and on the full build with Packet (no key when 1-9 are filled)
// (docs/spec/ui.md 2).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "sim/ui_sim.h"
#include "config.h"
#include "packet/packet.h"

#if CONFIG_PACKET
// Host UI test stubs: the test links the packet engine, but no modem, TNC or IL2P codec.
void pkt_il2p_set(bool enable) { (void)enable; }
void pkt_radio_apply(const pkt_cfg_t *c, uint32_t now_ms) { (void)c; (void)now_ms; }
void pkt_radio_stop(uint32_t now_ms) { (void)now_ms; }
bool pkt_rx_listening(void) { return false; }
bool pkt_radio_busy(void) { return false; }
bool pkt_tnc_on(void) { return false; }
void pkt_tnc_set(bool enable) { (void)enable; }
#endif

static int fails;

static void check(const char *name, const char *setup, const char *script, const char *expect)
{
	char err[300];
	sim_reset(sim_geom_find("240x320"), SIM_MAP_K);
	if (setup != NULL && !sim_run(setup, err, sizeof err)) {
		printf("FAIL %s setup: %s\n", name, err);
		fails++;
		return;
	}
	if (!sim_run(script, err, sizeof err)) {
		printf("FAIL %s: %s\n", name, err);
		fails++;
		return;
	}
	if (!sim_run(expect, err, sizeof err)) {
		printf("FAIL %s: %s\n", name, err);
		fails++;
	}
}

int main(void)
{
#if defined(UI_TOOLS_FULL)
	const char *build = "full + Packet";

	// Scan 1, Position 2, Hotspot 3, USB network 4, Single-freq repeater 5, Roaming 6, Diagnostics 7, APRS 8,
	// Satellite 9, Packet no key, Rooms 0 (and the waiting offer 0)
	check("full Tools: fixed keys and hint", "dlmode:ysf", "ok 6",
	      "expect:screen=tools expect:shows=0-9_open expect:shows=Back expect:shows=USB_network "
	      "expect:shows=Single-freq_repeater expect:shows=Roaming expect:shows=Diagnostics expect:shows=APRS "
	      "expect:shows=Satellite expect:shows=Packet expect:shows=Rooms expect:hides=Zones/Chs_Received");
	check("full Tools: Rooms is 0", "dlmode:ysf", "ok 6 0", "expect:screen=rooms expect:shows=Node");
	check("full Tools: Packet has no key, 7 is Diagnostics", "dlmode:ysf", "ok 6 7",
	      "expect:screen=diag expect:hides=Terminal");
	check("full Tools: 8 is APRS", "dlmode:ysf", "ok 6 8", "expect:screen=aprs");
	check("full Tools: 9 is Satellite", "dlmode:ysf", "ok 6 9",
	      "expect:screen=satellite-passes expect:shows=Next_passes");
	check("full Tools: waiting zone offer is 0", "zoneoffer:9991234", "ok 6 0",
	      "expect:banner=none expect:shows=Import expect:shows=Preview");
#else
	const char *build;
#if CONFIG_ZONE_SHARE
	build = "trimmed + Zone Share";
#else
	build = "trimmed";
#endif

	// Scan 1, Position 2, Hotspot 3, Diagnostics 4, APRS 5, Satellite 6, Packet 7, Rooms 0
	check("trimmed Tools: fixed keys and hint", "dlmode:ysf", "ok 6",
	      "expect:screen=tools expect:shows=0-7_open expect:shows=Back expect:shows=Scan expect:shows=Position "
	      "expect:shows=Hotspot expect:shows=Diagnostics expect:shows=APRS expect:shows=Satellite "
	      "expect:shows=Packet expect:shows=Rooms expect:hides=USB_network "
	      "expect:hides=Single-freq_repeater expect:hides=Roaming expect:hides=Zones/Chs_Received");
	check("trimmed Tools: Rooms is 0", "dlmode:ysf", "ok 6 0",
	      "expect:screen=rooms expect:shows=Node");
	check("trimmed Tools: Packet is 7", "dlmode:ysf", "ok 6 7",
	      "expect:screen=packet-cfg expect:shows=Packet_menu expect:shows=Terminal expect:shows=Status "
	      "expect:shows=OK_change expect:shows=Back");
	check("trimmed Tools: no key 8", "dlmode:ysf", "ok 6 8",
	      "expect:screen=tools expect:toast=No_item_with_that_number");

#if CONFIG_ZONE_SHARE
	// While the zone offer waits: Zones/Chs Received is 0, Rooms has no key, Packet stays 7.
	check("zone offer waits: fixed keys", "zoneoffer:9991234", "ok 6",
	      "expect:screen=tools expect:shows=0-7_open expect:shows=Back expect:shows=Zones/Chs_Received "
	      "expect:shows=Rooms expect:shows=Packet expect:hides=USB_network "
	      "expect:hides=Single-freq_repeater expect:hides=Roaming");
	check("zone offer waits: 0 opens the offer", "zoneoffer:9991234", "ok 6 0",
	      "expect:banner=none expect:shows=Import expect:shows=Preview");
	check("zone offer waits: Packet is still 7", "zoneoffer:9991234", "ok 6 7",
	      "expect:screen=packet-cfg expect:shows=Packet_menu expect:shows=Terminal");
	check("zone offer waits: no key 9", "zoneoffer:9991234", "ok 6 9",
	      "expect:screen=tools expect:toast=No_item_with_that_number");
	check("zone offer ends: Rooms is 0 again", "zoneoffer:9991234 zoneexpire dlmode:ysf", "ok 6 0",
	      "expect:screen=rooms expect:shows=Node");
#endif
#endif

	if (fails != 0) {
		printf("%s: %d failures\n", build, fails);
		return 1;
	}
	printf("%s: ok\n", build);
	return 0;
}
