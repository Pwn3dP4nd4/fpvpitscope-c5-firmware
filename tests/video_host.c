/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * p4/main/video.c behind the discriminator of the C5 (phase_proto.h), with a synthetic video transmitter: composite
 * PAL or NTSC (vertical interval of ITU-R BT.470 / SMPTE 170M, as tests/espsoup/test_vfm_color.mjs) -> FM -> samples of
 * 4 + 4 bits at 40 MS/s.
 *   video_host field <pal|ntsc> key=value...       prints the fields, writes the last pair of them to out=
 *     ms=, snr= (dB in 40 MHz), off= (Hz, carrier at blanking), dev= (Hz per volt), ppm=, lose= (every how many packets
 *     one is lost), pol=-1, pass= (fields let pass between those drawn), out= (raw YUYV of both fields)
 *     threads= (how many draw the lines, draw_pool.h, besides the decoder when they fall behind; 0: only it)
 *   video_host draw                                video_draw_test, its eight rows, on stdout
 *   video_host bars <y> <u> <v>                    the bars of video_bars, one field, on stdout
 * The picture: colour bars on the top 45 %, then a white bar 0.4 us wide and black/white stripes of 1.25 MHz, then six
 * grey steps. */
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "phase_proto.h"
#include "draw_pool.h"
#include "demod_tab.h"
#define PI 3.14159265358979

typedef struct { double T, act0, actL, fsc, b0, bl, bA, sync, white; unsigned lines, f1, f2, rows; } std_t;
static const std_t PAL = { 64e-6, 10.5e-6, 52e-6, 4433618.75, 5.6e-6, 2.25e-6, 0.15, 0.3, 0.7, 625, 23, 336, 288 };
static const std_t NTSC = { 1 / 15734.264, 9.4e-6, 52.6e-6, 315e6 / 88, 5.3e-6, 2.5e-6, 0.143, 0.286, 0.714, 525, 22, 285, 240 };

static const char *halves(bool pal, unsigned L) {
    if (pal) {
        if (L <= 2 || L == 314 || L == 315) return "BB";
        if (L == 3) return "BE";
        if (L == 313) return "EB";
        if (L <= 5 || L == 311 || L == 312 || L == 316 || L == 317 || L >= 624) return "EE";
        return L == 318 ? "E-" : L == 623 ? "SE" : "S-";
    }
    if (L <= 3 || (L >= 7 && L <= 9) || L == 264 || L == 265 || L == 270 || L == 271) return "EE";
    if ((L >= 4 && L <= 6) || L == 267 || L == 268) return "BB";
    return L == 266 ? "EB" : L == 269 ? "BE" : L == 272 ? "E-" : L == 263 ? "SE" : "S-";
}

static void picture(double row, double u, double us, double yuv[3]) {
    static const double bar[8][3] = { {.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0}, {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}, {0, 0, 0} };
    yuv[1] = yuv[2] = 0;
    if (row < 0.45) {
        const double *c = bar[(int)(u * 8) & 7];
        yuv[0] = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2];
        yuv[1] = 0.493 * (c[2] - yuv[0]); yuv[2] = 0.877 * (c[0] - yuv[0]);
    } else if (row < 0.7) yuv[0] = us < 20 ? us >= 10 && us < 10.4 : fmod(us, 0.8) < 0.4;
    else yuv[0] = (int)(u * 6) / 5.0;
}

static double composite(const std_t *s, double t) {
    const bool pal = s == &PAL;
    const double frame = s->lines * s->T, tm = fmod(t, frame), w = 2 * PI * s->fsc;
    const unsigned idx = (unsigned)(tm / s->T), L = idx + 1;
    const double tl = tm - idx * s->T, half = s->T / 2;
    const char *hv = halves(pal, L);
    const int h = tl >= half; const double th = tl - h * half;
    if (hv[h] == 'B') return th < half - 4.7e-6 ? -s->sync : 0;
    if (hv[h] == 'E') return th < 2.35e-6 ? -s->sync : 0;
    if (hv[h] == '-' && hv[0] != 'S') return 0;
    if (tl < 4.7e-6) return -s->sync;
    const double sw = pal && ((unsigned)(t / s->T) & 1) ? -1 : 1;
    if (tl >= s->b0 && tl < s->b0 + s->bl) {
        const double x = tl - s->b0, r = 0.25e-6, env = x < r ? 0.5 - 0.5 * cos(PI * x / r) : x > s->bl - r ? 0.5 - 0.5 * cos(PI * (s->bl - x) / r) : 1;
        return s->bA * env * (pal ? (-sin(w * t) + sw * cos(w * t)) / sqrt(2) : -sin(w * t));
    }
    const int row = L >= s->f2 ? (int)(L - s->f2) : (int)L - (int)s->f1;
    if (row < 0 || row >= (int)s->rows || tl < s->act0 || tl >= s->act0 + s->actL) return 0;
    double c[3];
    picture((double)row / s->rows, (tl - s->act0) / s->actL, (tl - s->act0) * 1e6, c);
    return s->white * (c[0] + c[1] * sin(w * t) + sw * c[2] * cos(w * t));
}

static uint32_t rnd_state = 1;
static double uniform(void) { rnd_state ^= rnd_state << 13; rnd_state ^= rnd_state >> 17; rnd_state ^= rnd_state << 5; return (rnd_state + 0.5) / 4294967296.0; }
static double gauss(void) { return sqrt(-2 * log(uniform())) * cos(2 * PI * uniform()); }

static uint8_t field[2][VIDEO_LINE_BYTES * VIDEO_ROWS_MAX], work[4][VIDEO_LINE_BYTES * VIDEO_ROWS_MAX];
static video_page_t page[4];
static uint8_t strips[3][VIDEO_STRIP_BYTES] __attribute__((aligned(16)));
static video_strip_t strip_[3];
static _Atomic bool taken[4], strip_taken[3], over;
static int pass, since;
static draw_pool_t pool;
static video_page_t *begin(void *ctx, const video_field_t *f) {
    (void)ctx; (void)f;
    if (since < pass) { since++; return NULL; }
    since = 0;
    for (unsigned k = 0;; k = (k + 1) % 4) if (!atomic_exchange(&taken[k], true)) { page[k].image = work[k]; return &page[k]; }
}
static video_strip_t *strip(void *ctx) {
    (void)ctx;
    for (unsigned k = 0;; k = (k + 1) % 3) {
        if (!atomic_exchange(&strip_taken[k], true)) { strip_[k].image = strips[k]; return &strip_[k]; }
        if (!draw_pool_work(&pool)) sched_yield();
    }
}
static video_out_t to;
static void copy(void *ctx, video_strip_t *s) {
    (void)ctx;
    video_page_t *p = s->page;
    memcpy(p->image + s->first * VIDEO_LINE_BYTES, s->image, VIDEO_STRIP_BYTES);
    strip_taken[s - strip_] = false;
    video_page_done(p, &to);
}
static void end(void *ctx, video_page_t *p) {
    (void)ctx;
    video_page_finish(p);
    const video_field_t *f = &p->f;
    if (!p->broken) {
        memcpy(field[f->second], p->image, VIDEO_LINE_BYTES * f->rows);
        printf("FIELD t %lld rows %u missing %u field %u second %d ntsc %d colour %d tip %d blank %d\n", (long long)f->t_us, f->rows, f->missing, f->field,
               f->second, f->ntsc, f->colour, f->tip_khz, f->blank_khz);
    }
    taken[p - page] = false;
}
static video_line_t *slot(void *ctx) { (void)ctx; video_line_t *l; while (!(l = draw_pool_slot(&pool))) if (!draw_pool_work(&pool)) sched_yield(); return l; }
static void put(void *ctx) { (void)ctx; draw_pool_put(&pool); }
static void *painter(void *arg) { (void)arg; for (;;) { const bool last = over; if (!draw_pool_work(&pool)) { if (last) return NULL; sched_yield(); } } }

static const char *option(int argc, char **argv, const char *name, const char *other) {
    const size_t n = strlen(name);
    for (int k = 3; k < argc; k++) if (!strncmp(argv[k], name, n) && argv[k][n] == '=') return argv[k] + n + 1;
    return other;
}

static uint32_t no_clock(void) { return 0; }
static void binary_stdout(void) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

int main(int argc, char **argv) {
    static const video_order_t yuyv = { 0, 1, 3 };
    if (argc == 5 && !strcmp(argv[1], "bars")) {
        const video_order_t o = { (uint8_t)atoi(argv[2]), (uint8_t)atoi(argv[3]), (uint8_t)atoi(argv[4]) };
        binary_stdout();
        video_bars(work[0], 16, o);
        fwrite(work[0], 1, 16 * VIDEO_LINE_BYTES, stdout);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "draw")) {
        static video_draw_test_t t;
        video_draw_test(&t, no_clock);
        binary_stdout();
        fwrite(t.image, 1, sizeof(t.image), stdout);
        return 0;
    }
    if (argc < 3 || strcmp(argv[1], "field")) return 2;
#define NUM(name, other) atof(option(argc, argv, name, other))
    const std_t *s = !strcmp(argv[2], "pal") ? &PAL : &NTSC;
    const double snr = NUM("snr", "30"), off = NUM("off", "0"), dev = NUM("dev", "5e6"), clock_ = 1 + NUM("ppm", "0") * 1e-6, pol = NUM("pol", "1");
    const unsigned lose = (unsigned)NUM("lose", "0"), packets = (unsigned)(NUM("ms", "120") * 1e-3 * PHASE_RATE / PHASE_CODES);
    pass = (int)NUM("pass", "0"); since = pass;
    const double amp = 100, noise = amp * pow(10, -snr / 20) / sqrt(2);
    video_t *v = malloc(video_size());
    const int threads = (int)NUM("threads", "0");
    to = (video_out_t){ .begin = begin, .strip = strip, .copy = copy, .end = end, .slot = slot, .put = put };
    pthread_t painters[8];
    draw_pool_init(&pool, &to);
    for (int k = 0; k < threads; k++) pthread_create(&painters[k], NULL, painter, NULL);
    video_init(v, &to, yuyv);
    double ph = 1, spent = 0; uint64_t n = 0;
    for (unsigned k = 0; k < packets; k++) {
        static uint8_t x[PHASE_CODES * 4], code[PHASE_CODES] __attribute__((aligned(4)));
        for (unsigned j = 0; j < sizeof(x); j++, n++) {
            ph += 2 * PI * (off + pol * dev * composite(s, (0.0213 + n / 40e6) * clock_)) / 40e6;
            const double i = amp * cos(ph) + noise * gauss(), q = -(amp * sin(ph) + noise * gauss());
            x[j] = (uint8_t)(((int)floor(i / 16) & 15) | ((int)floor(q / 16) & 15) << 4);
        }
        phase_codes(x, sizeof(x), vf_ptab, code);
        if (lose && k % lose == lose - 1) continue;
        const clock_t c = clock();
        video_feed(v, code, PHASE_CODES, k * PHASE_CODES);
        spent += (double)(clock() - c);
    }
    while (draw_pool_work(&pool)) { }
    over = true;
    for (int k = 0; k < threads; k++) pthread_join(painters[k], NULL);
    const video_stats_t t = video_stats(v);
    printf("STATS lines %u synced %u drawn %u relocks %u fields %u passed %u locked %d colour %d\n", t.lines, t.synced, t.drawn, t.relocks, t.fields, t.passed, t.locked, t.colour);
    fprintf(stderr, "%.0f ns/line\n", t.lines ? spent / CLOCKS_PER_SEC * 1e9 / t.lines : 0);
    const char *out = option(argc, argv, "out", NULL);
    if (out) {
        FILE *f = fopen(out, "wb");
        if (!f) return 1;
        fwrite(field[0], 1, VIDEO_LINE_BYTES * s->rows, f); fwrite(field[1], 1, VIDEO_LINE_BYTES * s->rows, f);
        fclose(f);
    }
    free(v);
    return 0;
}
