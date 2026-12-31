/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The analogue video almost as received, from the C5 to the P4 (VFMRAW, docs/p4-bridge.md): one byte per 0.1 us, the
 * phase of the FM carrier in 1/256 turns.  The P4 takes the difference (39.06 kHz per unit, +-5 MHz) and decodes it.
 * The idea of 8-bit codes at 10 MS/s, each from two of its four samples, is the "m2" discriminator of the ESPsoup P4
 * experiments; here the phase itself is sent, so that a lost packet does not spoil the next.
 * Shared by both firmwares and the host tests. */
#pragma once
#include <stdint.h>

#define PHASE_MAGIC 0x31504656u          /* "VFP1" */
#define PHASE_HDR 20u
#define PHASE_CODES 2048u                /* per packet: a block of 8192 samples */
#define PHASE_RATE 10000000u

/* index: number of the first code since the start of the run, those lost included (32 bits, wraps) */
typedef struct { uint32_t magic, seq, index, count_lsb, check; } phase_hdr_t;     /* count | window lsb << 16 */

static inline uint32_t phase_check(const phase_hdr_t *h, uint32_t payload_sum) {
    return ~(h->magic ^ (h->seq << 1) ^ h->index ^ h->count_lsb ^ payload_sum);
}

/* Word sum of vfz_sum (demod_dsp.h) for whole words */
static inline uint32_t phase_sum(const uint32_t *w, unsigned words) {
    uint32_t a = 0, b = 0;
    for (; words >= 4; words -= 4, w += 4) {
        a += w[0]; b += a; a += w[1]; b += a; a += w[2]; b += a; a += w[3]; b += a;
    }
    while (words--) { a += *w++; b += a; }
    return a ^ (b << 16 | b >> 16);
}

/* Four samples (40 MS/s, one byte each) -> the mean phase of the second and the fourth.  tab: phase of a sample
 * (vf_ptab).  n: samples, multiple of 16.  Loads first: the core of the C5 waits when it uses what it has just loaded. */
static inline __attribute__((always_inline)) void phase_codes(const uint8_t *restrict x, unsigned n, const uint8_t *restrict tab,
                                                              uint8_t *restrict o) {
#define PHASE_MEAN(a, c) (uint8_t)((c) + (uint32_t)((int32_t)(((a) - (c)) << 24) >> 25))
    for (const uint8_t *const end = x + n; x < end; x += 16, o += 4) {
        const uint32_t i0 = x[1], i1 = x[3], i2 = x[5], i3 = x[7], i4 = x[9], i5 = x[11], i6 = x[13], i7 = x[15];
        const uint32_t a0 = tab[i0], c0 = tab[i1], a1 = tab[i2], c1 = tab[i3], a2 = tab[i4], c2 = tab[i5], a3 = tab[i6], c3 = tab[i7];
        o[0] = PHASE_MEAN(a0, c0); o[1] = PHASE_MEAN(a1, c1); o[2] = PHASE_MEAN(a2, c2); o[3] = PHASE_MEAN(a3, c3);
    }
#undef PHASE_MEAN
}
