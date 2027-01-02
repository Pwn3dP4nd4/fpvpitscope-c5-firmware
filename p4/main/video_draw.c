/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The drawing of video.c, with the vector instructions of the P4 (pie.h).  While its two parts are drawn a row keeps the
 * luma in its first half and U and V in the second, for each part to write whole registers: video_draw_end puts them together. */
#include "pie.h"
#include "video.h"

#define BLOCKS (VIDEO_PX / 16u)          /* of 16 pixels, or of 8 with U and V */

/* ---- luma ---------------------------------------------------------------- */
void video_draw_luma(const video_line_t *l) {
    const int16_t scale[] = { (int16_t)(1 << (l->shift - 5)), l->black, l->gain, 255 };
    const int8_t *x = l->x + l->luma_at;
    uint8_t *y = l->strip->image + l->row * VIDEO_LINE_BYTES;
    for (unsigned k = 0; k < BLOCKS; k++) {
        const int8_t *tap = l->taps; const int16_t *s = scale;
        V_LOAD_AT(0, x); V_LOAD(1, x); V_LOAD_BY(2, x, -16);
        V_SHIFT(0);
        V_ALIGN(0, 0, 1); V_ALIGN(1, 1, 2);                                     /* 32 steps from the first one */
        V_FILL8(4, tap); V_MUL8(6, 7, 0, 4); V_SLIDE(1, 0, 1);
        V_FILL8(4, tap); V_MUL8(2, 3, 0, 4); V_SLIDE(1, 0, 1); V_ADD16(6, 6, 2); V_ADD16(7, 7, 3);
        V_FILL8(4, tap); V_MUL8(2, 3, 0, 4); V_SLIDE(1, 0, 1); V_ADD16(6, 6, 2); V_ADD16(7, 7, 3);
        V_FILL8(4, tap); V_MUL8(2, 3, 0, 4); V_SHIFT(l->shift); V_ADD16(6, 6, 2); V_ADD16(7, 7, 3);
        V_FILL16(4, s); V_MUL16(6, 6, 4); V_MUL16(7, 7, 4);                     /* >> 5 */
        V_FILL16(4, s); V_ADD16(6, 6, 6); V_ADD16(7, 7, 7); V_ADD16(6, 6, 4); V_ADD16(7, 7, 4);
        V_FILL16(4, s); V_MUL16(6, 6, 4); V_MUL16(7, 7, 4); V_XOR(5, 5, 5);
        V_FILL16(4, s); V_MAX16(6, 6, 5); V_MAX16(7, 7, 5); V_MIN16(6, 6, 4); V_MIN16(7, 7, 4);
        V_UNZIP8(6, 7); V_STORE(6, y);
    }
}

/* ---- colour -------------------------------------------------------------- */
/* What the luma filter [w1 w0 w1] leaves of each step is w1 (2x - left - right); mixed down with the oscillator, and for
 * each two steps the even one and the sum of both: eight of them by eight, those of cos and then those of sin */
static void mix_line(const video_line_t *l, int16_t *m) {
    const int8_t *x = l->x + l->colour_at - 1;
    const int16_t *c = l->osc->cos, *d = l->osc->sin;
    V_SHIFT(12);                                                                /* 1/4 of a step */
    for (unsigned k = 0; k < VIDEO_OSC / 16; k++) {
        V_LOAD_AT(0, x); V_LOAD(1, x); V_LOAD_BY(2, x, -16);
        V_ALIGN(0, 0, 1); V_ALIGN(1, 1, 2);
        V_EXT8(4, 5, 0); V_SLIDE(1, 0, 1); V_EXT8(2, 3, 0); V_SLIDE(1, 0, 1);
        V_ADD16(2, 2, 2); V_ADD16(3, 3, 3); V_SUB16(4, 2, 4); V_SUB16(5, 3, 5);
        V_EXT8(2, 3, 0); V_SUB16(4, 4, 2); V_SUB16(5, 5, 3);
        V_LOAD(0, c); V_LOAD(1, c); V_LOAD(2, d); V_LOAD(3, d);
        V_MUL16(0, 0, 4); V_MUL16(1, 1, 5); V_MUL16(2, 2, 4); V_MUL16(3, 3, 5);
        V_UNZIP16(0, 1); V_UNZIP16(2, 3);
        V_ADD16(1, 1, 0); V_ADD16(3, 3, 2);
        V_STORE(0, m); V_STORE(1, m); V_STORE(2, m); V_STORE(3, m);
    }
}

/* For each pair of pixels the sum of `box` steps (7 or 9), whole cycles of twice the subcarrier: no trace of it stays.
 * From there U and V, in 1/32 */
static void box_line(const video_line_t *l, const bool nine, const int16_t *m, int16_t *uv) {
    static const int16_t limit[2] = { 127 * 32, -127 * 32 };
    for (unsigned k = 0; k < VIDEO_PX / 16 + 2; k++) {
        const int16_t *mix = l->mix, *to = limit;
#define BOX(to, next) do {                                                                                                          \
            V_LOAD(2, m); V_LOAD_BY(0, m, 48); V_LOAD(3, m); V_LOAD_BY(1, m, next);        /* even ones and sums: here and ahead */ \
            V_MOVE(to, 0); V_SLIDE(1, 0, 2); V_ADD16(to, to, 0); V_SLIDE(1, 0, 2); V_ADD16(to, to, 0);                              \
            if (nine) { V_SLIDE(1, 0, 2); V_ADD16(to, to, 0); V_SLIDE(3, 2, 8); } else V_SLIDE(3, 2, 6);                            \
            V_ADD16(to, to, 2); } while (0)
        BOX(4, -48);
        BOX(5, -48);
#undef BOX
        V_FILL16(0, to); V_FILL16(1, to);
        for (unsigned part = 0; part < 2; part++) {
            V_ACC_ZERO();
            V_FILL16(2, mix); V_ACC16(4, 2); V_FILL16(2, mix); V_ACC16(5, 2);
            V_ACC_GET16(3, VIDEO_MIX_SHIFT); V_MIN16(3, 3, 0); V_MAX16(3, 3, 1);
            V_STORE(3, uv);
        }
    }
}

/* [1 2 1] four pairs apart, and the mean with the row above, which ends in the high bytes */
static inline __attribute__((always_inline)) void put_colour(const bool pair, const bool v_first, const int16_t *uv, int16_t *above, uint8_t *o) {
    static const int16_t half = 128; static const int8_t middle = -128;
    const int16_t *over = above, *h = &half; const int8_t *b = &middle;
    V_ALIGN_BY(8);
    V_FILL16(6, h); V_FILL8(7, b);
    for (unsigned k = 0; k < BLOCKS / 2; k++) {
#define SMOOTH(to, back) do {                                                                                                       \
            V_LOAD_BY(0, uv, 32); V_LOAD_BY(1, uv, 32); V_LOAD_BY(2, uv, back);                                                     \
            V_ALIGN(0, 0, 1); V_ALIGN(2, 1, 2); V_ADD16(0, 0, 2); V_ADD16(1, 1, 1); V_ADD16(0, 0, 1);                               \
            if (pair) { V_LOAD(to, over); V_ADD16(to, to, 0); } else V_ADD16(to, 0, 0);                                             \
            V_STORE(0, above); V_ADD16(to, to, 6); } while (0)
        /* U and V of eight pairs, and of the next eight */
        SMOOTH(3, -48); SMOOTH(4, -48);
        V_MOVE(5, 4);
        SMOOTH(4, -48); V_UNZIP8(3, 4);                                         /* 4: U of the sixteen */
        V_MOVE(3, 5); SMOOTH(5, -48); V_UNZIP8(3, 5);                           /* 5: V */
#undef SMOOTH
        V_XOR(4, 4, 7); V_XOR(5, 5, 7);
        if (v_first) { V_ZIP8(5, 4); V_STORE(5, o); V_STORE(4, o); } else { V_ZIP8(4, 5); V_STORE(4, o); V_STORE(5, o); }
    }
}

void video_draw_colour(const video_line_t *l, video_colour_t *w) {
    uint8_t *o = l->strip->image + l->row * VIDEO_LINE_BYTES + VIDEO_PX;
    const bool v_first = l->strip->order.v < l->strip->order.u;
    if (!l->colour) {
        static const int8_t middle = -128;
        const int8_t *b = &middle;
        V_FILL8(0, b);
        for (unsigned k = 0; k < BLOCKS; k++) V_STORE(0, o);
        return;
    }
    mix_line(l, w->mixed);
    box_line(l, l->box == 9, w->mixed, w->uv);
    if (l->pair) put_colour(true, v_first, w->uv, w->above, o); else put_colour(false, v_first, w->uv, w->above, o);
}

/* ---- both ---------------------------------------------------------------- */
void video_draw_end(uint8_t *row, video_order_t order) {
    uint8_t luma[VIDEO_PX] __attribute__((aligned(16)));
    const uint8_t *from = row, *y = luma; uint8_t *to = luma;
    for (unsigned k = 0; k < BLOCKS; k++) { V_LOAD(0, from); V_STORE(0, to); }
    /* `from` is now in the second half: what is written never catches up with it */
    for (unsigned k = 0; k < BLOCKS; k++) {
        V_LOAD(0, y); V_LOAD(1, from);
        if (order.y) { V_ZIP8(1, 0); V_STORE(1, row); V_STORE(0, row); } else { V_ZIP8(0, 1); V_STORE(0, row); V_STORE(1, row); }
    }
}

/* ---- test ---------------------------------------------------------------- */
static int noise(uint32_t *r, int most) { *r ^= *r << 13; *r ^= *r >> 17; *r ^= *r << 5; return (int)(*r >> 8) % (2 * most + 1) - most; }

static void noise_line(video_draw_test_t *t, unsigned row, uint32_t *r) {
    video_line_t *l = &t->line;
    const int a = noise(r, 30) + 32, b = noise(r, 30) + 32;
    *l = (video_line_t){ .taps = { (int8_t)a, (int8_t)(127 - a), (int8_t)(127 - b), (int8_t)(2 + b) }, .gain = (int16_t)(noise(r, 9000) + 20000),
                         .black = (int16_t)noise(r, 1000), .shift = (uint8_t)(17 - row % 3), .luma_at = (uint8_t)(17 + row), .colour = row != 5,
                         .pair = row > 2 && row != 6, .colour_at = (uint8_t)(1 + row % 4), .box = row < 4 ? 7 : 9, .osc = &t->osc, .strip = &t->strip, .row = row };
    for (unsigned k = 0; k < 4; k++) l->mix[k] = (int16_t)noise(r, row & 1 ? 32767 : 3000);
    for (unsigned k = 0; k < VIDEO_STEPS; k++) l->x[k] = (int8_t)noise(r, row & 1 ? 127 : 40);
}

void video_draw_test(video_draw_test_t *t, uint32_t (*clock)(void)) {
    uint32_t r = 0x2545f491u;
    for (unsigned k = 0; k < VIDEO_OSC; k++) { t->osc.cos[k] = (int16_t)noise(&r, VIDEO_OSC_ONE); t->osc.sin[k] = (int16_t)noise(&r, VIDEO_OSC_ONE); }
    t->strip.image = t->image;
    for (unsigned k = 0; k < 3; k++) t->least[k] = ~0u;
    for (unsigned row = 0; row < VIDEO_STRIP_ROWS; row++) {
        noise_line(t, row, &r);
        t->strip.order = row & 2 ? (video_order_t){ 0, 3, 1 } : (video_order_t){ 1, 0, 2 };
        uint32_t at[4];
        at[0] = clock(); video_draw_luma(&t->line);
        at[1] = clock(); video_draw_colour(&t->line, &t->work);
        at[2] = clock(); video_draw_end(t->image + row * VIDEO_LINE_BYTES, t->strip.order);
        at[3] = clock();
        for (unsigned k = 0; k < 3; k++) if ((k != 1 || t->line.colour) && at[k + 1] - at[k] < t->least[k]) t->least[k] = at[k + 1] - at[k];
    }
}
