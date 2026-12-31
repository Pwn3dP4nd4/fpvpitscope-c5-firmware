/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Puts the video lines of the C5 together in fields and sends each one compressed (P4JPEG, docs/p4-bridge.md):
 *   VFJ <seq> <t_us> <rows> <px> <missing> <crc32> <quality> <field> <state> <tip_khz> <blank_khz> <bytes>\n
 *   + <bytes> of JPEG, grey
 * Of the pictures drawn from VFMRAW (raw_video.h), in colour, <px> is 544, <state> has 8 and black is 0 and white 255.
 * tip and blank: as in VFL, of the frame of the C5 that started the field.  state: 2 second field of the frame, 4 NTSC.  Row 0 is line 23 / 336 (PAL, 288 rows) or 22 / 285 (NTSC, 240 rows).
 * The fields in H.264 (raw_video.h) are VFH: the largest QP instead of the quality, and 16 in <state> if it is a whole picture.
 * Levels as in VFL, black 64 and white 213, but white past 255 is 255 (the C5 wraps it).
 * Plain C, tested on the host (tests/test_p4_picture.py); the encoder is jpeg_enc.c. */
#pragma once
#include "bridge.h"

#define PICTURE_PX_MAX 256u
#define PICTURE_ROWS_MAX 288u
#define PICTURE_QUALITY_START 50u

typedef struct { uint32_t seq; int64_t t_us; unsigned rows, px, missing, quality, field, state; int tip, blank; bool h264; } picture_header_t;
int picture_header(char h[BR_HDR_MAX], const picture_header_t *f, uint32_t crc, uint32_t bytes);    /* its length */

/* Returns the bytes at *data, 0 if it could not */
typedef size_t (*picture_encode_t)(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, const uint8_t **data);

typedef struct {
    picture_encode_t encode; br_crc_t crc_fn; br_out_t out; void *ctx;
    uint32_t bytes_per_s, seq, failed;
    unsigned quality;
    uint8_t *image;                       /* PICTURE_PX_MAX * PICTURE_ROWS_MAX */
    /* the field that is arriving; got 0: none */
    unsigned px, got; uint8_t field; bool second, ntsc; int64_t t_us; int tip, blank;
    bool have[PICTURE_ROWS_MAX];
} picture_t;

void picture_init(picture_t *p, uint8_t *image, picture_encode_t encode, br_crc_t crc_fn, br_out_t out, void *ctx);
void picture_start(picture_t *p, uint32_t bytes_per_s);
/* br_c5_t.lines: false if JPEG does not take that width */
bool picture_lines(picture_t *p, const br_lines_t *l);
/* Quality for the next field, after one of `size` bytes */
unsigned picture_quality(unsigned quality, uint32_t size, uint32_t target);
