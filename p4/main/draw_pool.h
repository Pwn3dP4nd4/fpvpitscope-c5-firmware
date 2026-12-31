/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The lines waiting to be drawn, between the task that finds them and those that draw them (another, and the
 * same one when it can go no further).  Each
 * line has two parts: the luma can be drawn by anybody in any order; the colour needs that of the line above, so
 * only one at a time draws it, in order.  Whoever is free takes what there is.
 * Plain C11, without waiting: who calls sleeps when there is nothing to do.  Tested with threads (tests/video_host.c). */
#pragma once
#include <stdatomic.h>
#include "video.h"

#define DRAW_LINES 32u                  /* 2 ms of video */

typedef struct {
    video_line_t line[DRAW_LINES]; _Atomic unsigned left[DRAW_LINES];       /* left: parts to draw */
    _Atomic uint32_t in, luma, colour;                                      /* free-running: next to put and to draw */
    atomic_flag colour_busy;
    video_colour_t above;
    const video_out_t *out;
} draw_pool_t;

typedef enum { DRAW_NOTHING, DRAW_LUMA, DRAW_COLOUR } draw_part_t;

void draw_pool_init(draw_pool_t *p, const video_out_t *out);        /* nobody inside */
video_line_t *draw_pool_slot(draw_pool_t *p);                       /* where to put the next line; NULL: full */
void draw_pool_put(draw_pool_t *p);                                 /* the slot has been filled */
draw_part_t draw_pool_work(draw_pool_t *p);                         /* draws one part and says which */
