/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Colour video from the phase codes of the C5 (main/common/phase_proto.h): PAL and NTSC, fields of 640 pixels with
 * every line, YUV 4:2:2.  The lines come from the same logic as on the C5 (demod_dsp.h); here each one is drawn from
 * the 10 MS/s: luma through a filter with its zero at the colour subcarrier, colour by mixing what that filter leaves
 * with an oscillator locked to the bursts, and averaging two lines.
 * Plain C, tested on the host (tests/test_p4_video.py). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VIDEO_PX 640u
#define VIDEO_ROWS_MAX 288u
#define VIDEO_LINE_BYTES (2u * VIDEO_PX)

/* Where the first luma, U and V are in each group of four bytes */
typedef struct { uint8_t y, u, v; } video_order_t;

typedef struct {
    int64_t t_us;
    unsigned rows, missing; uint8_t field;       /* missing: rows that did not arrive (they repeat the one above) */
    bool second, ntsc, colour;
    int tip_khz, blank_khz;                      /* of the carrier against the tuned frequency */
} video_field_t;

typedef struct {
    /* Before the first row: where to draw it, or NULL to let this field pass */
    uint8_t *(*begin)(void *ctx, const video_field_t *f);
    void (*end)(void *ctx, const video_field_t *f, uint8_t *image);
    void *ctx;
} video_out_t;

typedef struct { uint32_t lines, synced, drawn, relocks, fields, passed; bool locked, colour; } video_stats_t;

typedef struct video video_t;
size_t video_size(void);                         /* memory of a video_t */
void video_init(video_t *v, const video_out_t *out, video_order_t order);
void video_feed(video_t *v, const uint8_t *phase, unsigned n, uint32_t index);      /* n even, up to PHASE_CODES */
video_stats_t video_stats(const video_t *v);
/* Eight bars of known colours, to see that the JPEG encoder takes the bytes in this order; from left to right: */
#define VIDEO_BARS 8u
void video_bars(uint8_t *image, unsigned rows, video_order_t order);
