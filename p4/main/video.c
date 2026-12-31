/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "video.h"
#include <math.h>
#include <string.h>
#include "phase_proto.h"
#define VF_LINE_HOOK
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"       /* the rest of the demodulators of the C5 */
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "demod_dsp.h"
#pragma GCC diagnostic pop

#define KEEP (2u * VFP_KEEP)            /* steps of the previous window in front of the new ones: more than a line */
#define WINDOW (KEEP + PHASE_CODES)
#define RUNS 384u
#define SEGS 80u                        /* colour samples: the active line and one more at each side */
#define LINE_STEPS 567u                 /* the longest of segs * seg */
#define AHEAD 10                        /* bins after a line that must be there to draw it: the pixels go past its end */
#define LEVEL_SHIFT 5u                  /* luma table: 1/8 of a step */
#define LEVEL_ZERO (VIDEO_LEVELS / 2)
#define TAB_Q 1024.0f
#define TURN 4294967296.0f              /* the oscillator counts turns in 32 bits */
#define TWO_PI 6.2831853f
#define KHZ_PER_STEP 39.0625f
#define EMPTY_ARC 32u                   /* units of the 256 where the steps should not be */
#define EMPTY_MAX (PHASE_CODES / 256u)
#define CENTRE_EVERY 64u                /* blocks */

typedef struct {
    float fsc, burst_at;                /* Hz; steps after the sync edge */
    unsigned burst_n;                   /* whole cycles, so that the level of the porch does not count */
    unsigned seg, segs;                 /* steps per colour sample, whole cycles of twice fsc (as sampled at 10 MHz): no trace of it stays */
    int w1, w0;                         /* luma filter [w1 w0 w1] / 256, zero at fsc */
    float white, ratio;                 /* white - black in sync depths; burst as measured, in parts of white - black */
} standard_t;
/* ratio: the burst lasts less than burst_n (2.0 and 2.25 us without its ramps), and in PAL cos 45 of it is seen */
static const standard_t PAL = { 4433618.75f, 54, 27, 9, 63, 66, 124, 0.7f / 0.3f, 0.15f / 0.7f * 0.70710678f * 20 / 27 };
static const standard_t NTSC = { 315e6f / 88, 52, 28, 7, 80, 79, 98, 2.5f, 0.2f * 22.5f / 28 };

struct video {
    vf_t lines;
    video_out_t out; video_order_t order;
    const standard_t *std;
    /* window of steps */
    int8_t step[WINDOW + 32] __attribute__((aligned(4))); int16_t bins[WINDOW / 2 + 8];
    vf_run_t runs[RUNS];
    unsigned kept; uint32_t next; int64_t at; uint8_t last, mid; bool started;    /* at: number of step[0] since the start */
    unsigned blocks;
    /* oscillator against the bursts: its phase at the step osc_at, and turns per step */
    uint32_t theta, rate; int64_t osc_at;
    float pr, pi, amp, swing;           /* the last burst, its amplitude, which lines invert V (PAL) */
    bool colour;
    /* field being drawn */
    video_field_t f; video_page_t *page; video_strip_t *strip; bool open; int uv_row;        /* uv_row: the last one with colour */
    video_line_t line; video_colour_t above;                /* when nobody else draws */
    uint32_t drawn, fields, passed;
};

/* cos and sin of the subcarrier from phase 0, for the bursts and the lines: [1 + n], from step -1 */
typedef int16_t osc_t[LINE_STEPS + 2][2];
static osc_t osc_of[2];                 /* PAL, NTSC */
#define OSC(ntsc) ((const int16_t (*)[2])osc_of[ntsc] + 1)

size_t video_size(void) { return sizeof(video_t); }

/* ---- levels ------------------------------------------------------------- */
static int32_t black_q8(const video_t *v) { return v->lines.pol * v->lines.blank16 * 8; }        /* bins are two steps, << 4 */
static int32_t depth_q8(const video_t *v) { return (v->lines.blank16 - v->lines.tip16) * 8; }
/* Host orientation (the C5 has Q upside down), as in VFL; the blanking level within +-5 MHz */
static int khz(const video_t *v, int32_t z16) {
    const float blank = v->lines.pol * v->lines.blank16 / 32.0f + (int8_t)v->mid, wrap = 256 * roundf(blank / 256);
    return (int)lrintf(-(v->lines.pol * z16 / 32.0f + (int8_t)v->mid - wrap) * KHZ_PER_STEP);
}

/* ---- colour reference ---------------------------------------------------- */
static void use_standard(video_t *v, const standard_t *s) {
    v->std = s;
    v->rate = (uint32_t)(int64_t)((double)s->fsc / PHASE_RATE * 4294967296.0);
    v->amp = v->swing = v->pr = v->pi = 0; v->colour = false;
}

static void fill_oscillators(void) {
    for (unsigned n = 0; n < 2; n++) for (unsigned k = 0; k < LINE_STEPS + 2; k++) {
        const float a = TWO_PI * fmodf((n ? NTSC : PAL).fsc / PHASE_RATE * ((int)k - 1), 1.0f);
        osc_of[n][k][0] = (int16_t)lrintf(TAB_Q * cosf(a)); osc_of[n][k][1] = (int16_t)lrintf(TAB_Q * sinf(a));
    }
}

/* exp(-j) of the oscillator at a step of the window */
static void osc_rot(const video_t *v, int at, float *c, float *s) {
    const float a = (int32_t)(v->theta + v->rate * (uint32_t)(v->at + at - v->osc_at)) * (TWO_PI / TURN);
    *c = cosf(a); *s = -sinf(a);
}

/* A burst A sin(wt + 180 deg) mixed with exp(-jwt) is jA/2; in PAL that is the mean of two lines, and the real part of
 * each one says the sign of V. */
static void track_burst(video_t *v, int edge) {
    const standard_t *s = v->std;
    const int16_t (*osc)[2] = OSC(s == &NTSC);
    const int at = edge + (int)s->burst_at;
    int32_t re = 0, im = 0; float c, d;
    for (unsigned k = 0; k < s->burst_n; k++) { re += v->step[at + (int)k] * osc[k][0]; im -= v->step[at + (int)k] * osc[k][1]; }
    osc_rot(v, at, &c, &d);
    const float scale = 256.0f / s->burst_n, r = (re * c - im * d) * scale, i = (re * d + im * c) * scale;
    const float mr = (r + v->pr) / 2, mi = (i + v->pi) / 2;
    v->pr = r; v->pi = i;
    const float err = atan2f(-mr, mi) / TWO_PI;                /* turns */
    v->theta += v->rate * (uint32_t)(v->at + at - v->osc_at) + (uint32_t)(int32_t)(err * 0.15f * TURN);
    v->osc_at = v->at + at;
    v->rate += (uint32_t)(int32_t)(err * 0.005f * (TURN / 640));
    v->amp += (mi - v->amp) / 16;
    v->swing += ((v->lines.line_ctr & 1 ? r : -r) - v->swing) / 16;
    const float rel = 2 * v->amp / (TAB_Q * (float)depth_q8(v));        /* 0.34 for a burst as it should be */
    v->colour = rel > (v->colour ? 0.06f : 0.1f);
}

/* ---- one line: luma ------------------------------------------------------ */
/* Luma of every frequency, in 1/8 of a step from the black level */
static void fill_levels(const video_t *v, uint8_t *level) {
    const int32_t gain = (int32_t)(v->lines.pol * 255 * 65536.0f * (1 << LEVEL_SHIFT) / (v->std->white * (float)depth_q8(v)));
    int32_t y = -(int32_t)LEVEL_ZERO * gain + gain / 2;
    for (unsigned k = 0; k < VIDEO_LEVELS; k++, y += gain) level[k] = (uint8_t)(y < 0 ? 0 : y > 255 << 16 ? 255 : y >> 16);
}

/* A pixel is the filter [w1 w0 w1] between two steps, that is, four of them; its weights add up to 256 and, with steps
 * from 0 to 255, two pixels fit in a word */
void video_draw_luma(const video_line_t *l) {
    const standard_t *s = l->ntsc ? &NTSC : &PAL;
    const uint32_t f = ((uint32_t)l->start >> 8) & 255, w1 = (uint32_t)s->w1, w0 = (uint32_t)s->w0;
    const uint32_t c0 = (w1 * (256 - f) + 128) >> 8, c3 = (w1 * f + 128) >> 8, c1 = (w0 * (256 - f) + w1 * f + 128) >> 8, c2 = 256 - c0 - c1 - c3;
    const unsigned at = l->skew + (unsigned)(l->start >> 16) - 1, by = 8 * (at & 3);
    const uint32_t *w = (const uint32_t *)(const void *)l->x + at / 4;
    const uint8_t *const level = l->level;
    uint8_t *restrict o = l->strip->image + l->row * VIDEO_LINE_BYTES + l->order.y;
#define NEXT(e, o_) do { const uint32_t n_ = *++w ^ 0x80808080u, x_ = held >> by | (n_ << (31 - by)) << 1;                       \
                         held = n_; e = x_ & 0xff00ffu; o_ = (x_ >> 8) & 0xff00ffu; } while (0)
    uint32_t held = *w ^ 0x80808080u, e, d;                     /* e: steps 0 and 2; d: 1 and 3 */
    NEXT(e, d);
    for (unsigned p = 0; p < VIDEO_PX; p += 4, o += 8) {
        uint32_t e2, d2;
        NEXT(e2, d2);
        const uint32_t e1 = e >> 16 | e2 << 16, d1 = d >> 16 | d2 << 16;
        const uint32_t a = c0 * e + c1 * d + c2 * e1 + c3 * d1, b = c0 * d + c1 * e1 + c2 * d1 + c3 * e2;
        const uint8_t y0 = level[(a & 0xffffu) >> LEVEL_SHIFT], y1 = level[(b & 0xffffu) >> LEVEL_SHIFT];
        const uint8_t y2 = level[a >> (16 + LEVEL_SHIFT)], y3 = level[b >> (16 + LEVEL_SHIFT)];
        o[0] = y0; o[2] = y1; o[4] = y2; o[6] = y3;
        e = e2; d = d2;
    }
#undef NEXT
}

/* ---- one line: colour ---------------------------------------------------- */
/* What the luma filter leaves, mixed down in sums of seg steps.  The filter gives nothing of the oscillator, so that
 * inside a sum mixing the steps is the same as mixing what is left; only the ends differ, by g */
static inline __attribute__((always_inline)) void mix_line(const video_line_t *l, const standard_t *s, const unsigned seg, int32_t (*restrict z)[2]) {
    const int16_t *restrict w = OSC(l->ntsc)[0];                /* seg: a constant in each copy, for the loop to be unrolled */
    const int8_t *x = l->x + l->skew;
    const int32_t w1 = s->w1;
#define END(c) (x[0] * w[(c) - 2] - x[-1] * w[c])
    int32_t gr = END(0), gi = END(1);
    for (unsigned k = 0; k < s->segs; k++) {
        int32_t re = 0, im = 0;
#pragma GCC unroll 9
        for (unsigned j = 0; j < seg; j++) { const int32_t a = x[j], c = w[2 * j], d = w[2 * j + 1]; re += a * c; im += a * d; }
        x += seg; w += 2 * seg;
        const int32_t nr = END(0), ni = END(1);
        z[k][0] = re * 256 + w1 * (gr - nr); z[k][1] = -(im * 256 + w1 * (gi - ni));
        gr = nr; gi = ni;
    }
#undef END
}

static int32_t clip_uv(float x) { return (int32_t)(x < -508 ? -508 : x > 508 ? 508 : x); }

/* U and V (<< 2) of each sum, together in a word: what adds them adds both */
static void colour_line(const video_line_t *l, const standard_t *s, int32_t (*z)[2], int32_t *restrict now) {
    const unsigned last = s->segs - 1;
    z[-1][0] = z[0][0]; z[-1][1] = z[0][1]; z[last + 1][0] = z[last][0]; z[last + 1][1] = z[last][1];
    const float c = l->c, d = l->s, gu = -l->gu, gv = l->gv;
    for (unsigned k = 0; k <= last; k++, z++) {
        const float re = (float)(z[-1][0] + 2 * z[0][0] + z[1][0]), im = (float)(z[-1][1] + 2 * z[0][1] + z[1][1]);
        now[k] = clip_uv(gu * (re * d + im * c)) * 65536 + clip_uv(gv * (re * c - im * d));
    }
}

/* From the sums to the pixels, in sixteenths between each two */
static void put_colour(const video_line_t *l, const standard_t *s, const int32_t *uv) {
    uint8_t *u = l->strip->image + l->row * VIDEO_LINE_BYTES + l->order.u, *v = u - l->order.u + l->order.v;
    int32_t at[SEGS], to[SEGS];
    for (unsigned k = 0; k + 1 < s->segs; k++) { at[k] = uv[k] * 16 + (int32_t)((128u << 7 | 64) * 0x10001u); to[k] = uv[k + 1] - uv[k]; }
    const int32_t seg = (int32_t)s->seg, step = 2 * 65536 / seg;
    int32_t pos = (l->start + 65536) / seg - 32768;            /* the middle of the first pair of pixels; a value is that of the middle of its sum */
    for (unsigned p = 0; p < VIDEO_PX / 2; p++, pos += step, u += 4, v += 4) {
        const uint32_t x = (uint32_t)(at[pos >> 16] + to[pos >> 16] * ((pos >> 12) & 15));
        *u = (uint8_t)(x >> 23); *v = (uint8_t)(x >> 7);
    }
}

void video_draw_colour(const video_line_t *l, video_colour_t *above) {
    const standard_t *s = l->ntsc ? &NTSC : &PAL;
    if (!l->colour) {
        uint8_t *o = l->strip->image + l->row * VIDEO_LINE_BYTES;
        for (unsigned p = 0; p < VIDEO_PX / 2; p++, o += 4) o[l->order.u] = o[l->order.v] = 128;
        return;
    }
    int32_t z[SEGS + 2][2], now[SEGS], both[SEGS];
    if (l->ntsc) mix_line(l, s, 7, z + 1); else mix_line(l, s, 9, z + 1);
    colour_line(l, s, z + 1, now);
    for (unsigned k = 0; k < s->segs; k++) { both[k] = now[k] + (l->pair ? above->uv[k] : now[k]); above->uv[k] = now[k]; }
    put_colour(l, s, both);
}

/* ---- a line for whoever draws it ----------------------------------------- */
static void describe_line(video_t *v, video_line_t *l, int64_t e, unsigned row) {
    const standard_t *s = v->std;
    const bool ntsc = s == &NTSC;
    /* the active line in the middle of the pixels */
    const int32_t start = (int32_t)(2 * (e + VF_ACT0[ntsc ? 2 : 1])) - (int32_t)((VIDEO_PX * 65536 - 2 * (uint32_t)VF_ACTL[ntsc ? 2 : 1]) / 2);
    const int from = (start >> 16) - (int)s->seg;             /* step of the first sum */
    const unsigned first = (unsigned)(from - 1) & ~3u;
    l->strip = v->strip; l->row = row % VIDEO_STRIP_ROWS; l->order = v->order; l->ntsc = ntsc;
    l->skew = (unsigned)from - first; l->start = start - from * 65536;
    memcpy(l->x, v->step + first, sizeof(l->x));
    int black = (black_q8(v) + 128 * 256) >> LEVEL_SHIFT;
    black = black < 0 ? 0 : black > (int)LEVEL_ZERO ? (int)LEVEL_ZERO : black;
    l->level = v->page->level + LEVEL_ZERO - black;
    l->colour = v->colour; l->pair = v->colour && v->uv_row == (int)row - 1;
    v->uv_row = v->colour ? (int)row : -2;
    if (!v->colour) return;
    osc_rot(v, from, &l->c, &l->s);
    const float g = s->ratio * 255 * 4 / (4 * s->seg * v->amp);
    l->gu = g * 1.144f; l->gv = g * 0.813f * (ntsc || (v->lines.line_ctr & 1 ? v->swing : -v->swing) > 0 ? 1 : -1);
}

static void close_strip(video_t *v) {
    if (v->strip) video_strip_done(v->strip, &v->out);
    v->strip = NULL;
}

static void open_strip(video_t *v, unsigned row) {
    const unsigned k = row / VIDEO_STRIP_ROWS;
    if (v->strip && v->strip->first / VIDEO_STRIP_ROWS == k) return;
    close_strip(v);
    video_strip_t *s = v->strip = v->out.strip(v->out.ctx);
    s->page = v->page; s->first = k * VIDEO_STRIP_ROWS;
    memset(s->have, 0, sizeof(s->have));
    atomic_store_explicit(&s->pending, 1, memory_order_relaxed);
    v->page->have[k] = true;
    atomic_fetch_add_explicit(&v->page->pending, 1, memory_order_relaxed);
}

static void draw_line(video_t *v, int64_t e, unsigned row) {
    open_strip(v, row);
    video_line_t *l = v->out.slot ? v->out.slot(v->out.ctx) : &v->line;
    describe_line(v, l, e, row);
    v->strip->have[l->row] = true;
    v->drawn++;
    atomic_fetch_add_explicit(&v->strip->pending, 2, memory_order_relaxed);
    if (v->out.slot) { v->out.put(v->out.ctx); return; }
    video_draw_luma(l); video_strip_done(l->strip, &v->out);
    video_draw_colour(l, &v->above); video_strip_done(l->strip, &v->out);
}

/* ---- strips and fields --------------------------------------------------- */
/* Rows that did not arrive repeat the one above, or the first one there is.  Returns how many */
static unsigned fill_missing(uint8_t *image, size_t size, const bool *have, unsigned n) {
    unsigned last = 0, missing = 0;
    while (last < n && !have[last]) last++;
    if (last == n) return n;
    for (unsigned r = 0; r < n; r++) {
        if (have[r]) last = r;
        else { memcpy(image + r * size, image + last * size, size); missing++; }
    }
    return missing;
}

void video_strip_done(video_strip_t *s, const video_out_t *out) {
    if (atomic_fetch_sub_explicit(&s->pending, 1, memory_order_acq_rel) != 1) return;
    const unsigned missing = fill_missing(s->image, VIDEO_LINE_BYTES, s->have, VIDEO_STRIP_ROWS);
    atomic_fetch_add_explicit(&s->page->missing, missing, memory_order_relaxed);
    out->copy(out->ctx, s);
}

void video_page_done(video_page_t *page, const video_out_t *out) {
    if (atomic_fetch_sub_explicit(&page->pending, 1, memory_order_acq_rel) == 1) out->end(out->ctx, page);
}

void video_page_finish(video_page_t *p) {
    p->f.missing = atomic_load(&p->missing) + VIDEO_STRIP_ROWS * fill_missing(p->image, VIDEO_STRIP_BYTES, p->have, p->f.rows / VIDEO_STRIP_ROWS);
}

static void end_field(video_t *v) {
    if (!v->open) return;
    v->open = false;
    if (!v->page) { v->passed++; return; }
    v->fields++;
    close_strip(v);
    video_page_done(v->page, &v->out);
    v->page = NULL;
}

void video_stop(video_t *v) {
    if (v->open && v->page) { v->page->broken = true; end_field(v); }
    v->open = false;
}

static void begin_field(video_t *v, unsigned flags, unsigned field) {
    const bool ntsc = flags & VF_F_NTSC;
    v->f = (video_field_t){ .t_us = v->at / 10, .rows = ntsc ? 240 : 288, .field = (uint8_t)field, .second = flags & VF_F_FIELD2, .ntsc = ntsc,
                            .colour = v->colour, .tip_khz = khz(v, v->lines.tip16), .blank_khz = khz(v, v->lines.blank16) };
    v->uv_row = -2; v->open = true;
    v->page = v->out.begin(v->out.ctx, &v->f);
    if (!v->page) return;
    v->page->f = v->f; v->page->broken = false;
    memset(v->page->have, 0, sizeof(v->page->have));
    fill_levels(v, v->page->level);
    atomic_store_explicit(&v->page->pending, 1, memory_order_relaxed);
    atomic_store_explicit(&v->page->missing, 0, memory_order_relaxed);
}

static void on_line(void *ctx, int64_t e, unsigned flags, unsigned line, unsigned field) {
    video_t *v = ctx;
    const bool ntsc = flags & VF_F_NTSC, second = flags & VF_F_FIELD2;
    if (v->std != (ntsc ? &NTSC : &PAL)) use_standard(v, ntsc ? &NTSC : &PAL);
    if (!(flags & VF_F_VLOCK) || e < 0) return;
    const unsigned first = ntsc ? (second ? 285 : 22) : (second ? 336 : 23), rows = ntsc ? 240 : 288;
    if (line < first || line - first >= rows) return;
    track_burst(v, (int)(e >> 15));
    if (v->open && (field != v->f.field || second != v->f.second || ntsc != v->f.ntsc)) end_field(v);
    if (!v->open) begin_field(v, flags, field);
    if (v->page) draw_line(v, e, line - first);
    if (line - first == rows - 1) end_field(v);
}

/* ---- window -------------------------------------------------------------- */
/* The steps are a circle of 256: it is cut where there is no signal, so that white does not come back as sync.
 * Another cut moves every level: what is kept and what is tracked go with it. */
static void centre(video_t *v, const uint8_t *phase, unsigned n) {
    uint16_t h[256] = {0};
    for (unsigned k = 1; k < n; k++) h[(uint8_t)(phase[k] - phase[k - 1])]++;
    unsigned sum = 0, best = ~0u, at = 0, now = 0;
    for (unsigned k = 0; k < EMPTY_ARC; k++) sum += h[k];
    for (unsigned k = 0; k < 256; k++) {                       /* arc [k, k + EMPTY_ARC) */
        if (sum < best) { best = sum; at = k; }
        if ((uint8_t)(k + EMPTY_ARC / 2 + 128) == v->mid) now = sum;
        sum += h[(k + EMPTY_ARC) & 255]; sum -= h[k];
    }
    if (now <= EMPTY_MAX || now <= 2 * best) return;
    const uint8_t mid = (uint8_t)(at + EMPTY_ARC / 2 + 128);
    const int by = (int8_t)(mid - v->mid);
    v->mid = mid;
    for (unsigned k = 0; k < v->kept; k++) v->step[k] = (int8_t)(v->step[k] - by);
    for (unsigned k = 0; k < v->kept / 2; k++) v->bins[k] = (int16_t)(v->step[2 * k] + v->step[2 * k + 1]);
    v->lines.tip16 -= v->lines.pol * 32 * by; v->lines.blank16 -= v->lines.pol * 32 * by;
}

static void keep_tail(video_t *v, unsigned total) {
    const unsigned keep = total < KEEP ? total : KEEP;
    memmove(v->step, v->step + total - keep, keep * sizeof(v->step[0]));
    memmove(v->bins, v->bins + (total - keep) / 2, keep / 2 * sizeof(v->bins[0]));
    v->at += total - keep;
    v->kept = keep;
}

void video_feed(video_t *v, const uint8_t *phase, unsigned n, uint32_t index) {
    if (!n || n > PHASE_CODES || (n & 3)) return;
    if (!v->started) { v->started = true; v->next = index; v->last = phase[0]; }
    if (index != v->next) {                                    /* lost codes: the lines go on after them */
        v->at += v->kept + (int64_t)(uint32_t)(index - v->next);
        v->kept = 0; v->last = phase[0];
    }
    v->next = index + n;
    if (!v->lines.locked || v->blocks % CENTRE_EVERY == 0) centre(v, phase, n);
    v->blocks++;
    /* steps and bins at once; four by four, so that no load is used right after */
    int8_t *restrict s = v->step + v->kept;
    int16_t *restrict b = v->bins + v->kept / 2;
    const uint32_t mid = v->mid;                               /* so that the difference comes out centred */
    uint32_t p = v->last;
    for (const uint8_t *const end = phase + n; phase < end; phase += 4, s += 4, b += 2) {
        const uint32_t c0 = phase[0], c1 = phase[1], c2 = phase[2], c3 = phase[3];
        const int8_t s0 = (int8_t)(c0 - p - mid), s1 = (int8_t)(c1 - c0 - mid), s2 = (int8_t)(c2 - c1 - mid), s3 = (int8_t)(c3 - c2 - mid);
        s[0] = s0; s[1] = s1; s[2] = s2; s[3] = s3;
        b[0] = (int16_t)(s0 + s1); b[1] = (int16_t)(s2 + s3);
        p = c3;
    }
    v->last = (uint8_t)p;
    const unsigned total = v->kept + n;
    v->bins[total / 2] = 0;
    v->lines.blk0 = (v->at / 2) << 16;
    (void)vf_lines(&v->lines, total / 2, v->at * 16 / 10, NULL, 0, (int64_t)v->lines.T16 + (AHEAD << 16), 0);
    keep_tail(v, total);
}

void video_init(video_t *v, const video_out_t *out, video_order_t order) {
    memset(v, 0, sizeof(*v));
    fill_oscillators();
    v->out = *out; v->order = order;
    vf_t *l = &v->lines;
    l->fin = 20000000; l->D = 2; l->px = 16; l->src = 1;       /* as vf_block_p8: the same bins */
    (void)vf_init(l);
    l->bins = v->bins; l->runs = v->runs; l->maxruns = RUNS; l->T16 = VF_T16[1];
    l->line_fn = on_line; l->line_ctx = v;
    use_standard(v, &PAL);
}

video_stats_t video_stats(const video_t *v) {
    return (video_stats_t){ .lines = v->lines.lines, .synced = v->lines.l_sync, .drawn = v->drawn, .relocks = v->lines.relocks,
                            .fields = v->fields, .passed = v->passed, .locked = v->lines.locked, .colour = v->colour };
}

void video_bars(uint8_t *image, unsigned rows, video_order_t order) {
    /* white, yellow, cyan, green, magenta, red, blue, black at 75 % (JPEG levels) */
    static const uint8_t bar[VIDEO_BARS][3] = { {191, 128, 128}, {169, 32, 143}, {134, 160, 32}, {112, 64, 48}, {79, 192, 208}, {57, 96, 223}, {22, 223, 112}, {0, 128, 128} };
    for (unsigned r = 0; r < rows; r++) {
        for (unsigned p = 0; p < VIDEO_PX / 2; p++) {
            const uint8_t *c = bar[p * 2 * VIDEO_BARS / VIDEO_PX];
            uint8_t *o = image + r * VIDEO_LINE_BYTES + 4 * p;
            o[order.y] = o[order.y + 2] = c[0]; o[order.u] = c[1]; o[order.v] = c[2];
        }
    }
}
