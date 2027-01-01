/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Colour video from the phase codes of the C5 (main/common/phase_proto.h): PAL and NTSC, fields with every line, one pixel
 * per code (0.1 us), YUV 4:2:2.  The lines come from the same logic as on the C5 (demod_dsp.h); here each one is drawn
 * from the 10 MS/s: luma through a filter with its zero at the colour subcarrier, colour by mixing what that filter
 * leaves with an oscillator locked to the bursts, and averaging two lines.
 * Finding the lines and drawing them are apart, so that each core of the P4 can take its share (draw_pool.h), and they
 * are drawn in strips of a few rows, that fit in the fast memory, for the caller to copy to the picture.
 * Plain C, tested on the host (tests/test_p4_video.py). */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VIDEO_PX 544u                     /* 54.4 us: the active line (52 PAL, 52.6 NTSC), and a line of whole 64-byte cache lines */
#define VIDEO_ROWS_MAX 288u
#define VIDEO_LINE_BYTES (2u * VIDEO_PX)
#define VIDEO_STRIP_ROWS 8u
#define VIDEO_STRIPS (VIDEO_ROWS_MAX / VIDEO_STRIP_ROWS)
#define VIDEO_STRIP_BYTES (VIDEO_STRIP_ROWS * VIDEO_LINE_BYTES)

/* Where the first luma, U and V are in each group of four bytes */
typedef struct { uint8_t y, u, v; } video_order_t;

typedef struct {
    int64_t t_us;
    unsigned rows, missing; uint8_t field;       /* missing: rows that did not arrive (they repeat the one above) */
    bool second, ntsc, colour;
    int tip_khz, blank_khz;                      /* of the carrier against the tuned frequency */
} video_field_t;

/* A field being drawn.  The caller owns it and gives `image`; the rest belongs to video.c until `end` */
typedef struct {
    uint8_t *image; video_field_t f;
    bool have[VIDEO_STRIPS], broken;             /* broken: the run ended in the middle, it is not a picture */
    _Atomic unsigned pending, missing;           /* pending: strips to copy, and one until the last line has been found */
} video_page_t;

typedef struct {
    uint8_t *image;                              /* given by the caller, VIDEO_STRIP_BYTES in whole cache lines */
    video_page_t *page; unsigned first;          /* its row of the picture */
    video_order_t order;
    bool have[VIDEO_STRIP_ROWS]; _Atomic unsigned pending;               /* parts to draw, and one until its last line has been found */
} video_strip_t;

/* Subcarrier from phase 0, in 1/16384 */
#define VIDEO_OSC 592u
typedef struct { int16_t cos[VIDEO_OSC], sin[VIDEO_OSC]; } __attribute__((aligned(16))) video_osc_t;
#define VIDEO_OSC_ONE 16384
#define VIDEO_MIX_SHIFT 11                       /* of video_line_t.mix */

/* A line to draw: all that is needed, so that another task can do it */
#define VIDEO_STEPS 640u
typedef struct {
    int8_t x[VIDEO_STEPS] __attribute__((aligned(16)));
    /* luma: the first pixel is the sum of taps and the four steps from luma_at; ((2 * (sum >> 5) + black) * gain) >> shift */
    int8_t taps[4]; int16_t gain, black; uint8_t shift, luma_at;
    /* colour: the steps from colour_at, 16 before those of the first pixels, mixed with osc and added up in boxes of 7 or 9;
     * mix: what U and V take of the cos and of the sin */
    bool colour, pair;                           /* pair: the row above has just been drawn, with colour */
    uint8_t colour_at, box; const video_osc_t *osc; int16_t mix[4];
    video_strip_t *strip; unsigned row;          /* row: of the strip */
} video_line_t;
/* above: U and V of that row; the rest, for the work of one line */
typedef struct { int16_t above[VIDEO_PX], mixed[2 * VIDEO_OSC], uv[VIDEO_PX + 32]; } __attribute__((aligned(16))) video_colour_t;

typedef struct {
    /* Before the first row: where to draw it, or NULL to let this field pass */
    video_page_t *(*begin)(void *ctx, const video_field_t *f);
    video_strip_t *(*strip)(void *ctx);          /* a free one: it waits if there is none */
    void (*copy)(void *ctx, video_strip_t *s);   /* drawn: to its rows of page->image; then the strip is free and video_page_done */
    void (*end)(void *ctx, video_page_t *page);  /* all there (or broken), from the last video_page_done; it still needs video_page_finish */
    /* Room for a line and its delivery, for others to draw both parts */
    video_line_t *(*slot)(void *ctx);
    void (*put)(void *ctx);
    void *ctx;
} video_out_t;

typedef struct { uint32_t lines, synced, drawn, relocks, fields, passed; bool locked, colour; } video_stats_t;

typedef struct video video_t;
size_t video_size(void);                         /* memory of a video_t, multiple of 16 bytes */
void video_init(video_t *v, const video_out_t *out, video_order_t order);
void video_feed(video_t *v, const uint8_t *phase, unsigned n, uint32_t index);      /* n multiple of 4, up to PHASE_CODES */
void video_stop(video_t *v);                     /* before another video_init: gives the field in progress back, broken */
/* The two parts of a line (video_draw.c), and what to call after each one (strip) and after each copy (page) */
void video_draw_luma(const video_line_t *l);
void video_draw_colour(const video_line_t *l, video_colour_t *above);          /* in order */
void video_draw_end(uint8_t *row, video_order_t order);                         /* both drawn: as the encoder wants them */
void video_strip_done(video_strip_t *strip, const video_out_t *out);
void video_page_done(video_page_t *page, const video_out_t *out);
void video_page_finish(video_page_t *page);      /* what did not arrive repeats what is above */
video_stats_t video_stats(const video_t *v);
/* Eight rows made up from noise, with each way of drawing: their bytes say whether the vector instructions do what the tests
 * on the host saw.  least: cycles of `clock` of the luma, the colour and the end of a row */
typedef struct {
    uint8_t image[VIDEO_STRIP_BYTES] __attribute__((aligned(16)));
    video_osc_t osc; video_line_t line; video_colour_t work; video_strip_t strip; uint32_t least[3];
} video_draw_test_t;
void video_draw_test(video_draw_test_t *t, uint32_t (*clock)(void));
/* Eight bars of known colours, to see that the JPEG encoder takes the bytes in this order; from left to right: */
#define VIDEO_BARS 8u
void video_bars(uint8_t *image, unsigned rows, video_order_t order);
