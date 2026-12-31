/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "h264_rate.h"
#include <math.h>

/* QP per doubling of the bytes.  6 QP halve them in a detailed picture, but the noise of an analogue one goes in 2 or 3:
 * more than this and it would swing */
#define GAIN 0.6f
#define GAIN_BURST 1.8f           /* from the double on: noise all of a sudden */

static float clip(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

void h264_rate_init(h264_rate_t *r, unsigned qp_min, unsigned qp_max, unsigned gop) {
    *r = (h264_rate_t){ .qp = (float)(qp_min + qp_max) / 2, .qp_min = qp_min, .qp_max = qp_max, .gop = gop };
}

unsigned h264_rate_qp(const h264_rate_t *r) { return (unsigned)lroundf(r->qp); }

void h264_rate_coded(h264_rate_t *r, bool key, uint32_t bytes, uint32_t target) {
    /* a whole picture takes more: the predicted ones make up for it, but it does not change the QP by itself */
    if (key) { r->key_bytes = (float)bytes; if (bytes < 4 * target) return; }
    const float budget = (float)target, rest = ((float)r->gop * budget - r->key_bytes) / (float)(r->gop - 1);
    const float over = clip(log2f((float)(bytes + 1) / (rest > budget / 2 ? rest : budget / 2)), -2, 3);
    r->qp = clip(r->qp + over * (over > 1 ? GAIN_BURST : GAIN), (float)r->qp_min, (float)r->qp_max);
}
