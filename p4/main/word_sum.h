/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * vfz_sum of the C5 (demod_dsp.h), in pieces of any size. */
#pragma once
#include <stdint.h>

typedef struct { uint32_t w, a, b; unsigned n; } word_sum_t;   /* word being received, sums, its bytes so far */

static inline void word_sum_add(word_sum_t *s, const uint8_t *p, uint32_t n) {
    while (n--) {
        s->w |= (uint32_t)*p++ << (8 * s->n);
        if (++s->n < 4) continue;
        s->a += s->w; s->b += s->a;
        s->w = 0; s->n = 0;
    }
}
static inline uint32_t word_sum_end(const word_sum_t *s) {
    const uint32_t a = s->a + s->w, b = s->n ? s->b + a : s->b;      /* the last word may be cut (px not a multiple of 4) */
    return a ^ (b << 16 | b >> 16);
}
