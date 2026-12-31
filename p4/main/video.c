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
#define SEGS 78u                        /* colour samples: the active line and one more at each side */
#define LINE_STEPS 546u                 /* the longest of segs * seg */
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
static const standard_t PAL = { 4433618.75f, 54, 27, 9, 60, 66, 124, 0.7f / 0.3f, 0.15f / 0.7f * 0.70710678f * 20 / 27 };
static const standard_t NTSC = { 315e6f / 88, 52, 28, 7, 78, 79, 98, 2.5f, 0.2f * 22.5f / 28 };

struct video {
    vf_t lines;
    video_out_t out; video_order_t order;
    const standard_t *std;
    int16_t osc[LINE_STEPS][2];         /* cos and sin of the subcarrier from phase 0 */
    /* window of steps */
    int16_t step[WINDOW + 8], bins[WINDOW / 2 + 8];
    vf_run_t runs[RUNS];
    unsigned kept; uint32_t next; int64_t at; uint8_t last, mid; bool started;    /* at: number of step[0] since the start */
    unsigned blocks;
    /* oscillator against the bursts: its phase at the step osc_at, and turns per step */
    uint32_t theta, rate; int64_t osc_at;
    float pr, pi, amp, swing;           /* the last burst, its amplitude, which lines invert V (PAL) */
    bool colour;
    /* field being drawn */
    video_field_t f; uint8_t *image; bool open, have[VIDEO_ROWS_MAX]; unsigned got;
    int16_t uv[2][SEGS][2]; unsigned uv_now; int uv_row;    /* colour of this row and of the one above */
    uint32_t drawn, fields, passed;
};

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
    for (unsigned k = 0; k < LINE_STEPS; k++) {
        const float a = TWO_PI * fmodf(s->fsc / PHASE_RATE * k, 1.0f);
        v->osc[k][0] = (int16_t)lrintf(TAB_Q * cosf(a)); v->osc[k][1] = (int16_t)lrintf(TAB_Q * sinf(a));
    }
    v->amp = v->swing = v->pr = v->pi = 0; v->colour = false;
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
    const int at = edge + (int)s->burst_at;
    int32_t re = 0, im = 0; float c, d;
    for (unsigned k = 0; k < s->burst_n; k++) { re += v->step[at + (int)k] * v->osc[k][0]; im -= v->step[at + (int)k] * v->osc[k][1]; }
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

/* ---- one line ------------------------------------------------------------ */
/* Luma with its final scale (0..255 << 7) and what is left at the subcarrier, mixed down in sums of seg steps */
static void filter_line(const video_t *v, const int16_t *x, int16_t *restrict y, int32_t (*restrict z)[2]) {
    const standard_t *s = v->std;
    const int32_t w1 = s->w1, w0 = s->w0, black = black_q8(v);
    const int32_t gain = (int32_t)(v->lines.pol * 255 * 128 * 16384.0f / (s->white * (float)depth_q8(v)));
    const int16_t *w = v->osc[0];
    int32_t a = x[-1], b = x[0];
    for (unsigned k = 0; k < s->segs; k++) {
        int32_t re = 0, im = 0;
        for (unsigned j = 0; j < s->seg; j++, w += 2) {
            const int32_t c = *++x, lp = w1 * (a + c) + w0 * b, r = (b << 8) - lp;
            int32_t l = ((lp - black) * gain) >> 14;
            if (__builtin_expect((uint32_t)l > 255u << 7, 0)) l = l < 0 ? 0 : 255 << 7;
            *y++ = (int16_t)l;
            re += r * w[0]; im -= r * w[1];
            a = b; b = c;
        }
        z[k][0] = re; z[k][1] = im;
    }
}

static int16_t clip_uv(float x) { return (int16_t)lrintf(x < -127 * 64.0f ? -127 * 64.0f : x > 127 * 64.0f ? 127 * 64.0f : x); }

/* U and V of the row (<< 6), from its sums.  Returns the row above to average with, or itself */
static const int16_t (*colour_line(video_t *v, int from, int32_t (*z)[2], int row))[2] {
    const standard_t *s = v->std;
    int16_t (*now)[2] = v->uv[v->uv_now];
    const int16_t (*above)[2] = v->uv[v->uv_now ^ 1];
    float c, d;
    osc_rot(v, from, &c, &d);
    const float g = s->ratio * 255 * 64 / (4 * s->seg * v->amp);
    const float gu = g * 1.144f, gv = g * 0.813f * (s == &NTSC || (v->lines.line_ctr & 1 ? v->swing : -v->swing) > 0 ? 1 : -1);
    for (unsigned k = 0; k < s->segs; k++) {
        const int32_t *p = z[k ? k - 1 : 0], *q = z[k], *n = z[k + 1 < s->segs ? k + 1 : k];
        const float re = (float)(p[0] + 2 * q[0] + n[0]), im = (float)(p[1] + 2 * q[1] + n[1]);
        now[k][0] = clip_uv(-gu * (re * d + im * c)); now[k][1] = clip_uv(gv * (re * c - im * d));
    }
    const bool pair = v->uv_row == row - 1;
    v->uv_row = row; v->uv_now ^= 1;
    return pair ? above : (const int16_t (*)[2])now;
}

static void put_luma(const video_t *v, const int16_t *y, int32_t pos, int32_t step, uint8_t *restrict o) {
    o += v->order.y;
    for (unsigned p = 0; p < VIDEO_PX; p++, pos += step, o += 2) {
        const int16_t *a = y + (pos >> 16);
        const int32_t l = a[0], r = a[1];
        *o = (uint8_t)((l * 256 + (r - l) * ((pos >> 8) & 255)) >> 15);
    }
}

static void put_colour(const video_t *v, const int16_t (*a)[2], const int16_t (*b)[2], int32_t pos, int32_t step, uint8_t *restrict o) {
    const unsigned uo = v->order.u, vo = v->order.v;
    int seg = -1; int32_t u = 0, w = 0, du = 0, dw = 0;
    for (unsigned p = 0; p < VIDEO_PX / 2; p++, pos += step, o += 4) {
        const int k = pos >> 16;
        if (k != seg) { seg = k; u = a[k][0] + b[k][0]; w = a[k][1] + b[k][1]; du = a[k + 1][0] + b[k + 1][0] - u; dw = a[k + 1][1] + b[k + 1][1] - w; }
        const int32_t f = (pos >> 8) & 255;
        o[uo] = (uint8_t)(128 + ((u + ((du * f) >> 8) + 64) >> 7)); o[vo] = (uint8_t)(128 + ((w + ((dw * f) >> 8) + 64) >> 7));
    }
}

static void draw_line(video_t *v, int64_t e, unsigned row) {
    const standard_t *s = v->std;
    static int16_t y[LINE_STEPS + 2]; static int32_t z[SEGS][2];
    const bool ntsc = s == &NTSC;
    const int32_t seg = (int32_t)s->seg;
    const int32_t start = (int32_t)(2 * (e + VF_ACT0[ntsc ? 2 : 1])), step = (int32_t)(2 * (int64_t)VF_ACTL[ntsc ? 2 : 1] / VIDEO_PX);
    const int from = (start >> 16) - seg;                 /* step of the first sum */
    const int32_t rel = start - from * 65536;
    uint8_t *o = v->image + row * VIDEO_LINE_BYTES;
    filter_line(v, v->step + from, y, z);
    /* a step covers [n, n + 1): its value belongs to the middle */
    put_luma(v, y, rel + step / 2 - 32768, step, o);
    if (v->colour) {
        const int16_t (*now)[2] = v->uv[v->uv_now], (*above)[2] = colour_line(v, from, z, (int)row);
        put_colour(v, now, above, (rel + step - seg * 32768) / seg, 2 * step / seg, o);
    } else {
        for (unsigned p = 0; p < VIDEO_PX / 2; p++) o[4 * p + v->order.u] = o[4 * p + v->order.v] = 128;
        v->uv_row = -2;
    }
    v->drawn++;
}

/* ---- fields -------------------------------------------------------------- */
static void fill_missing(video_t *v) {
    unsigned last = 0;
    while (!v->have[last]) last++;
    for (unsigned r = 0; r < v->f.rows; r++) {
        if (v->have[r]) last = r;
        else memcpy(v->image + r * VIDEO_LINE_BYTES, v->image + last * VIDEO_LINE_BYTES, VIDEO_LINE_BYTES);
    }
}

static void end_field(video_t *v) {
    if (!v->open) return;
    v->open = false;
    if (!v->image) { v->passed++; return; }
    v->f.missing = v->f.rows - v->got;
    fill_missing(v);
    v->fields++;
    v->out.end(v->out.ctx, &v->f, v->image);
}

static void begin_field(video_t *v, unsigned flags, unsigned field) {
    const bool ntsc = flags & VF_F_NTSC;
    v->f = (video_field_t){ .t_us = v->at / 10, .rows = ntsc ? 240 : 288, .field = (uint8_t)field, .second = flags & VF_F_FIELD2, .ntsc = ntsc,
                            .colour = v->colour, .tip_khz = khz(v, v->lines.tip16), .blank_khz = khz(v, v->lines.blank16) };
    memset(v->have, 0, sizeof(v->have));
    v->got = 0; v->uv_row = -2; v->open = true;
    v->image = v->out.begin(v->out.ctx, &v->f);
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
    const unsigned row = line - first;
    if (v->image) {
        draw_line(v, e, row);
        v->got += !v->have[row]; v->have[row] = true;
    }
    if (row == rows - 1) end_field(v);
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
    if (!n || n > PHASE_CODES || (n & 1)) return;
    if (!v->started) { v->started = true; v->next = index; v->last = phase[0]; }
    if (index != v->next) {                                    /* lost codes: the lines go on after them */
        v->at += v->kept + (int64_t)(uint32_t)(index - v->next);
        v->kept = 0; v->last = phase[0];
    }
    v->next = index + n;
    if (!v->lines.locked || v->blocks % CENTRE_EVERY == 0) centre(v, phase, n);
    v->blocks++;
    int16_t *s = v->step + v->kept;
    uint8_t p = (uint8_t)(v->last + v->mid);                   /* so that the difference comes out centred */
    const uint8_t mid = v->mid;
    for (unsigned k = 0; k < n; k++) { const uint8_t c = phase[k]; s[k] = (int8_t)(c - p); p = (uint8_t)(c + mid); }
    v->last = phase[n - 1];
    int16_t *b = v->bins + v->kept / 2;
    for (unsigned k = 0; k < n / 2; k++) b[k] = (int16_t)(s[2 * k] + s[2 * k + 1]);
    const unsigned total = v->kept + n;
    v->bins[total / 2] = 0;
    v->lines.blk0 = (v->at / 2) << 16;
    (void)vf_lines(&v->lines, total / 2, v->at * 16 / 10, NULL, 0, (int64_t)v->lines.T16 + (3 << 16), 0);
    keep_tail(v, total);
}

void video_init(video_t *v, const video_out_t *out, video_order_t order) {
    memset(v, 0, sizeof(*v));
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
