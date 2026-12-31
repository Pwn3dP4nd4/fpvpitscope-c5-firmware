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
#define VIDEO_LEVELS 4096u
typedef struct {
    uint8_t *image; video_field_t f;
    bool have[VIDEO_STRIPS], broken;             /* broken: the run ended in the middle, it is not a picture */
    _Atomic unsigned pending, missing;           /* pending: strips to copy, and one until the last line has been found */
    uint8_t level[VIDEO_LEVELS];                 /* luma of a frequency, from the black level */
} video_page_t;

typedef struct {
    uint8_t *image;                              /* given by the caller, VIDEO_STRIP_BYTES */
    video_page_t *page; unsigned first;          /* its row of the picture */
    bool have[VIDEO_STRIP_ROWS]; _Atomic unsigned pending;               /* parts to draw, and one until its last line has been found */
} video_strip_t;

/* A line to draw: all that is needed, so that another task can do it */
#define VIDEO_STEPS 584u
typedef struct {
    video_strip_t *strip; unsigned row; video_order_t order;             /* row: of the strip */
    bool ntsc, colour, pair;                     /* pair: the row above has just been drawn, with colour */
    unsigned skew; int32_t start;                /* first step in x; first pixel, in steps << 16 from there */
    const uint8_t *level;
    float c, s, gu, gv;                          /* oscillator at the first step, turned back; gains of U and V */
    int8_t x[VIDEO_STEPS] __attribute__((aligned(4)));
} video_line_t;
typedef struct { int32_t uv[80]; } video_colour_t;                   /* of the row above */

typedef struct {
    /* Before the first row: where to draw it, or NULL to let this field pass */
    video_page_t *(*begin)(void *ctx, const video_field_t *f);
    video_strip_t *(*strip)(void *ctx);          /* a free one: it waits if there is none */
    void (*copy)(void *ctx, video_strip_t *s);   /* drawn: to its rows of page->image; then the strip is free and video_page_done */
    void (*end)(void *ctx, video_page_t *page);  /* all there (or broken), from the last video_page_done; it still needs video_page_finish */
    /* Room for a line and its delivery, for others to draw both parts; NULL: drawn at once by video_feed */
    video_line_t *(*slot)(void *ctx);
    void (*put)(void *ctx);
    void *ctx;
} video_out_t;

typedef struct { uint32_t lines, synced, drawn, relocks, fields, passed; bool locked, colour; } video_stats_t;

typedef struct video video_t;
size_t video_size(void);                         /* memory of a video_t */
void video_init(video_t *v, const video_out_t *out, video_order_t order);
void video_feed(video_t *v, const uint8_t *phase, unsigned n, uint32_t index);      /* n multiple of 4, up to PHASE_CODES */
void video_stop(video_t *v);                     /* before another video_init: gives the field in progress back, broken */
/* The two parts of a line, and what to call after each one (strip) and after each copy (page) */
void video_draw_luma(const video_line_t *l);
void video_draw_colour(const video_line_t *l, video_colour_t *above);          /* in order */
void video_strip_done(video_strip_t *strip, const video_out_t *out);
void video_page_done(video_page_t *page, const video_out_t *out);
void video_page_finish(video_page_t *page);      /* what did not arrive repeats what is above */
video_stats_t video_stats(const video_t *v);
/* Eight bars of known colours, to see that the JPEG encoder takes the bytes in this order; from left to right: */
#define VIDEO_BARS 8u
void video_bars(uint8_t *image, unsigned rows, video_order_t order);
