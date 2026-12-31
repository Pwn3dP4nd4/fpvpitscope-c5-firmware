/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * VFMRAW: the video almost as received to the ESP32-P4, which decodes it (common/phase_proto.h, docs/p4-bridge.md).
 * Runs on the PARLIO ring (parlio_cap.h) until any line arrives; 10.1 MB/s over SDIO.  Each packet is written straight
 * into a buffer of the link; without a free one the block is dropped and the index of the next tells the P4.
 *   VFMRAW  ->  OK VFMRAW <codes per packet> <buffers> <window lsb>, packets,
 *               END VFMRAW <packets> <blocks> <lost bytes> <overruns> <dropped packets> <why>
 * PSTAT? afterwards shows the CPU it took (cpb: cycles per byte of the ring, of 6 there are). */
#pragma once
#include "phase_proto.h"

#define PR_DRAIN_US 500000
static void VFP_ATTR __attribute__((noinline)) pr_codes(const uint8_t *x, const uint8_t *tab, uint8_t *o) { phase_codes(x, PE_BLK, tab, o); }

static void pr_drain(void) {
    sdio_link_flush();
    const int64_t lim = esp_timer_get_time() + PR_DRAIN_US;
    while (sdio_link_pending() && esp_timer_get_time() < lim) sdio_link_poll();
}

/* The capture with as many buffers as the memory gives: they cover the pauses of the P4 (16: 3.2 ms, some were lost) */
static esp_err_t pr_start(pe_t *e) {
    static const uint8_t tries[] = { 24, 20, 16, 12, 8, 6 };
    esp_err_t err = ESP_ERR_NO_MEM;
    pr_drain();
    pc_level_robust = true;
    for (unsigned k = 0; k < sizeof(tries) && err == ESP_ERR_NO_MEM; k++)
        if (sdio_link_config(PHASE_HDR + PHASE_CODES, tries[k])) err = pe_start(e);
    pc_level_robust = false;
    return err;
}

static bool pr_send(pe_t *e, const uint8_t *x, const uint8_t *tab, uint32_t seq) {
    const int s = sdio_link_acquire();
    if (s < 0) return false;
    uint8_t *b = sdio_link_buf((unsigned)s);
    phase_hdr_t *h = (phase_hdr_t *)b;
    pr_codes(x, tab, b + PHASE_HDR);
    *h = (phase_hdr_t){ .magic = PHASE_MAGIC, .seq = seq, .index = (uint32_t)((e->cons64 - PE_BLK) / 4), .count_lsb = PHASE_CODES | e->lsb << 16 };
    h->check = phase_check(h, phase_sum((const uint32_t *)(b + PHASE_HDR), PHASE_CODES / 4));
    return sdio_link_commit((unsigned)s, PHASE_HDR + PHASE_CODES);
}

static void pr_run(void) {
    if (burst_serial_port() != BURST_SERIAL_SDIO) { reply("ERR vfmraw_port\n"); return; }
    dm_release();
    static pe_t e; char h[128];
    uint8_t *tab = dm_fast_alloc(256);
    const esp_err_t err = tab ? pr_start(&e) : ESP_ERR_NO_MEM;
    if (err) {
        free(tab); (void)burst_serial_sdio_buffers();
        reply(err == ESP_ERR_NO_MEM ? "ERR vfmraw_memory\n" : "ERR vfmraw_parlio\n");
        return;
    }
    memcpy(tab, vf_ptab, 256);
    snprintf(h, sizeof(h), "OK VFMRAW %u %u %u\n", PHASE_CODES, sdio_link_slots(), e.lsb);
    reply(h);
    sdio_link_flush();                            /* from here on the packets are written in place */
    uint32_t seq = 0, dropped = 0; const char *why = "stop";
    int64_t moved = esp_timer_get_time();
    for (;;) {
        uint32_t gap; int64_t t16;
        const uint8_t *x = pe_next(&e, &gap, &t16);
        if (!x) { why = "capture_error"; break; }
        const uint32_t c0 = esp_cpu_get_cycle_count();
        if (pr_send(&e, x, tab, seq)) moved = esp_timer_get_time(); else dropped++;
        seq++;
        pe_done(&e);
        pc_win_step(&e, x);
        e.work_cyc += esp_cpu_get_cycle_count() - c0;
        if (pc_poll_stop()) break;                /* also serves the link */
        if (esp_timer_get_time() - moved > 2000000) { why = "stalled"; break; }
    }
    pe_stop(&e);
    free(tab);
    pr_drain();
    (void)burst_serial_sdio_buffers();
    snprintf(h, sizeof(h), "END VFMRAW %" PRIu32 " %" PRIu32 " %" PRIu64 " %" PRIu32 " %" PRIu32 " %s\n", seq, e.blocks, e.lost, e.overruns, dropped, why);
    reply(h);
}
