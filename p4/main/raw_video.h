/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * P4RAW (docs/p4-bridge.md): the packets of VFMRAW decoded by video.c and sent in colour as JPEG or H.264, in the VFJ and
 * VFH frames of picture.h.  Between the packets and the decoder there is a ring, so that the C5 never waits; one task
 * finds the lines and draws what it can, another on the other core only draws (draw_pool.h) and another compresses and sends.  Whole frames (both fields) are skipped when the USB or the decoder cannot
 * keep up. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "phase_proto.h"
#include "video.h"

/* Writes a whole frame to the host; false if nobody reads */
typedef bool (*raw_video_send_t)(const uint8_t *header, size_t hn, const uint8_t *data, size_t n);
/* qp_max: H.264, that never goes above it; 0: JPEG, never below quality_min.  Fields are skipped first */
typedef struct { unsigned kBps, quality_min, qp_max; video_order_t order; } raw_video_cfg_t;

bool raw_video_start(const raw_video_cfg_t *cfg, raw_video_send_t send);     /* false: no memory.  Again to change cfg */
void raw_video_packet(void *ctx, const phase_hdr_t *h, const uint8_t *codes);   /* br_c5_t.phases; a seq that goes back starts a run */
void raw_video_off(void);                                            /* gives back the memory of H.264 */
bool raw_video_bars(video_order_t order, bool h264, raw_video_send_t send);     /* a field with the bars of video_bars; not during a run */
int raw_video_stats(char *s, size_t size);
bool raw_video_draw_test(char *s, size_t size);                      /* P4VEC: video_draw_test, its CRC-32 and cycles */
