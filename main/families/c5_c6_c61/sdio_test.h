/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Speed test of the SDIO link to the ESP32-P4 (profile esp32c5-wtdkp4c5-s1-sdiotest, commands on UART0):
 *   SDIOCFG <bytes> <n>      n send buffers (= test blocks) of <bytes>, 512..4092, multiple of 4
 *   SDIORUN <s> [<parlio>]   test blocks as fast as the link takes them; parlio 1: with the PARLIO receiver at
 *                            40 MS/s, every word of it read once as PRUN does (PSTAT? afterwards)
 *   SDIOVFM <0|1|2|3>        the frames of VFM (and STREAM...) go to UART0, SDIO, nowhere, or SDIO with a word sum
 *                            instead of the CRC-32 in those of VFM; replies stay on UART0
 *   SDIO?                    link state, free heap and memory of the last VFM run
 * The P4 side is p4/, the sweep is tools/sdio_speed.py, the procedure docs/sdio-speed-test.md. */
#pragma once
#include "sdio_link.h"
#include "sdio_test_proto.h"

static bool sdt_ready;                            /* the slave came up at boot */
static uint32_t sdt_crc[SDIO_LINK_SLOTS_MAX];     /* CRC of the payload of each buffer, fixed for a run */
typedef struct { uint32_t seq; uint64_t bytes; } sdt_t;

/* A different pseudo-random payload in every buffer */
static void sdt_fill(void) {
    const uint32_t n = sdio_link_buf_size() - SDT_HDR;
    for (unsigned s = 0; s < sdio_link_slots(); s++) {
        uint32_t *w = (uint32_t *)(sdio_link_buf(s) + SDT_HDR), x = 0x9e3779b9u * (s + 1);
        for (unsigned j = 0; j < n / 4; j++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; w[j] = x; }
        sdt_crc[s] = crcf(0, (const uint8_t *)w, n);
    }
}

/* Queue every free buffer (at most one round, so that the PARLIO loop gets its turn). */
static void sdt_feed(sdt_t *t) {
    const uint32_t size = sdio_link_buf_size();
    for (unsigned k = sdio_link_slots(); k--; ) {
        const int s = sdio_link_acquire();
        if (s < 0) return;
        *(sdt_hdr_t *)sdio_link_buf((unsigned)s) = sdt_hdr(t->seq, size - SDT_HDR, sdt_crc[s]);
        if (!sdio_link_commit((unsigned)s, size)) return;
        t->seq++; t->bytes += size;
    }
}

/* One PARLIO block: feed the link while waiting for it, then read it.  false: capture timeout. */
static bool sdt_parlio_block(pe_t *e, sdt_t *t, uint32_t *x) {
    const int64_t lim = esp_timer_get_time() + 100000;
    while ((uint32_t)(pc_rx.prod - e->cons) < PE_BLK && esp_timer_get_time() < lim) sdt_feed(t);
    uint32_t gap; int64_t t16;
    const uint32_t *w = (const uint32_t *)pe_next(e, &gap, &t16);
    if (!w) return false;
    const uint32_t c0 = esp_cpu_get_cycle_count();
    for (unsigned j = 0; j < PE_BLK / 4; j++) *x ^= w[j];
    pe_done(e);
    sdt_feed(t);
    e->work_cyc += esp_cpu_get_cycle_count() - c0;
    return true;
}

static void sdt_run(unsigned seconds, bool parlio) {
    static pe_t e; sdt_t t = {0}; uint32_t x = 0, last_seq = 0; char h[160];
    sdt_fill();
    if (parlio && pe_start(&e)) { reply("ERR sdio_parlio\n"); return; }
    snprintf(h, sizeof(h), "OK SDIORUN %u %u %u %u\n", seconds, parlio, (unsigned)sdio_link_buf_size(), sdio_link_slots());
    reply(h);
    const int64_t t0 = esp_timer_get_time(), end = t0 + (int64_t)seconds * 1000000;
    int64_t now = t0, moved = t0; const char *why = "limit";
    while (now < end) {
        if (!parlio) sdt_feed(&t);
        else if (!sdt_parlio_block(&e, &t, &x)) { why = "capture_error"; break; }
        now = esp_timer_get_time();
        if (t.seq != last_seq) { last_seq = t.seq; moved = now; }
        if (now - moved > 2000000) { why = "stalled"; break; }          /* the P4 does not read */
        if (pc_poll_stop()) { why = "stop"; break; }
    }
    if (parlio) pe_stop(&e);
    const int64_t lim = esp_timer_get_time() + 500000;
    while (sdio_link_pending() && esp_timer_get_time() < lim) sdio_link_poll();
    snprintf(h, sizeof(h), "END SDIORUN blocks %" PRIu32 " bytes %" PRIu64 " us %" PRId64 " pending %u xor %08" PRIx32 " %s\n", t.seq, t.bytes, now - t0,
             sdio_link_pending(), x, why);
    reply(h);
}

static bool sdio_test_command(const char *line) {
    unsigned a, b = 0; char c; int m;
    if (!strcmp(line, "SDIO?")) {
        char h[200]; snprintf(h, sizeof(h), "SDIO ready %u bytes %u buffers %u pending %u heap %u largest %u vfm_bs %u vfm_lp %u vfm_heap %u vfm_largest %u\n", sdt_ready, (unsigned)sdio_link_buf_size(), sdio_link_slots(),
                              sdt_ready ? sdio_link_pending() : 0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                              vfm_mem.bs, vfm_mem.lp, vfm_mem.heap, vfm_mem.largest);
        reply(h); return true;
    }
    if (strncmp(line, "SDIO", 4)) return false;
    if (!sdt_ready) { reply("ERR sdio_not_ready\n"); return true; }
    if (sscanf(line, "SDIOCFG %u %u %c", &a, &b, &c) == 2 && a >= 512) {
        reply(sdio_link_config(a, b) ? "OK\n" : "ERR sdio_config\n"); return true;
    }
    if ((m = sscanf(line, "SDIORUN %u %u %c", &a, &b, &c)) >= 1 && m <= 2 && a && a <= 3600 && b <= 1) {
        if (!sdio_link_slots() || sdio_link_pending()) { reply("ERR sdio_busy\n"); return true; }
        sdt_run(a, b != 0); return true;
    }
    if (sscanf(line, "SDIOVFM %u %c", &a, &c) == 1 && a <= BURST_FRAMES_SDIO_SUM) {
        if (!sdio_link_slots()) { reply("ERR sdio_busy\n"); return true; }
        burst_serial_set_frames((burst_frames_t)a); reply("OK\n"); return true;
    }
    reply("ERR sdio_args\n"); return true;
}
