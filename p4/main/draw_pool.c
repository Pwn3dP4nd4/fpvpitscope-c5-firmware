/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "draw_pool.h"
#include <string.h>

void draw_pool_init(draw_pool_t *p, const video_out_t *out) {
    memset(p, 0, sizeof(*p));
    atomic_flag_clear(&p->colour_busy);
    p->out = out;
}

video_line_t *draw_pool_slot(draw_pool_t *p) {
    const unsigned k = atomic_load_explicit(&p->in, memory_order_relaxed) % DRAW_LINES;
    return atomic_load_explicit(&p->left[k], memory_order_acquire) ? NULL : &p->line[k];
}

void draw_pool_put(draw_pool_t *p) {
    const uint32_t in = atomic_load_explicit(&p->in, memory_order_relaxed);
    atomic_store_explicit(&p->left[in % DRAW_LINES], 2, memory_order_relaxed);
    atomic_store_explicit(&p->in, in + 1, memory_order_release);
}

static void part_done(draw_pool_t *p, uint32_t at) {
    video_strip_t *strip = p->line[at % DRAW_LINES].strip;          /* the slot may be filled again right after */
    atomic_fetch_sub_explicit(&p->left[at % DRAW_LINES], 1, memory_order_release);
    video_strip_done(strip, p->out);
}

static bool work_colour(draw_pool_t *p) {
    if (atomic_flag_test_and_set_explicit(&p->colour_busy, memory_order_acquire)) return false;
    const uint32_t at = atomic_load_explicit(&p->colour, memory_order_relaxed);
    const bool some = at != atomic_load_explicit(&p->in, memory_order_acquire);
    if (some) {
        video_draw_colour(&p->line[at % DRAW_LINES], &p->above);
        atomic_store_explicit(&p->colour, at + 1, memory_order_relaxed);
    }
    atomic_flag_clear_explicit(&p->colour_busy, memory_order_release);
    if (some) part_done(p, at);
    return some;
}

static bool work_luma(draw_pool_t *p) {
    uint32_t at = atomic_load_explicit(&p->luma, memory_order_relaxed);
    do {
        if (at == atomic_load_explicit(&p->in, memory_order_acquire)) return false;
    } while (!atomic_compare_exchange_weak_explicit(&p->luma, &at, at + 1, memory_order_relaxed, memory_order_relaxed));
    video_draw_luma(&p->line[at % DRAW_LINES]);
    part_done(p, at);
    return true;
}

draw_part_t draw_pool_work(draw_pool_t *p) { return work_colour(p) ? DRAW_COLOUR : work_luma(p) ? DRAW_LUMA : DRAW_NOTHING; }
