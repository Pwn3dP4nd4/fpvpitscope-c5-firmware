/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The QP of each frame of h264_enc.c, for a number of bytes per field.  The one of esp_h264 1.5.2 swung from QP 10 to 40
 * and back every 25 frames on the board (2026-12-31): sharp and blurred in turns, and fields that did not fit. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct { float qp, key_bytes; unsigned qp_min, qp_max, gop; } h264_rate_t;

void h264_rate_init(h264_rate_t *r, unsigned qp_min, unsigned qp_max, unsigned gop);
unsigned h264_rate_qp(const h264_rate_t *r);                   /* for both fields of a frame */
/* after each field: its bytes, and those that each one should have on average */
void h264_rate_coded(h264_rate_t *r, bool key, uint32_t bytes, uint32_t target);
