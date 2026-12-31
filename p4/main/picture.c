/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "picture.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define F_FIELD2 2u               /* flags of a line, demod_dsp.h */
#define F_VLOCK 8u
#define F_NTSC 32u
#define WRAPPED 40u               /* below: white past 255.  Black is 64 and its noise stays above 48 (measured, FPV-PitScope) */
#define BLOCK 8u                  /* JPEG, grey */
#define QUALITY_MIN 5
#define QUALITY_MAX 90            /* above it the size grows fast and nothing is seen */

void picture_init(picture_t *p, uint8_t *image, picture_encode_t encode, br_crc_t crc_fn, br_out_t out, void *ctx) {
    memset(p, 0, sizeof(*p));
    p->image = image; p->encode = encode; p->crc_fn = crc_fn; p->out = out; p->ctx = ctx;
}

void picture_start(picture_t *p, uint32_t bytes_per_s) {
    p->bytes_per_s = bytes_per_s; p->quality = PICTURE_QUALITY_START;
    p->seq = 0; p->got = 0;
}

unsigned picture_quality(unsigned quality, uint32_t size, uint32_t target) {
    const int q = (int)quality;
    int step = (int)(((int64_t)target - size) * q / (2 * (int64_t)target));
    if (size > target) step = step < -20 ? -20 : step > -1 ? -1 : step;
    else if (size < target / 10 * 9) step = step > 5 ? 5 : step < 1 ? 1 : step;      /* up slowly: too big is worse */
    else step = 0;
    const int next = q + step;
    return (unsigned)(next < QUALITY_MIN ? QUALITY_MIN : next > QUALITY_MAX ? QUALITY_MAX : next);
}

static unsigned rows_of(const picture_t *p) { return p->ntsc ? 240 : 288; }

static void fill_missing(picture_t *p, unsigned rows) {
    unsigned last = 0;
    while (!p->have[last]) last++;
    for (unsigned r = 0; r < rows; r++) {
        if (p->have[r]) last = r;
        else memcpy(p->image + r * p->px, p->image + last * p->px, p->px);
    }
}

int picture_header(char h[BR_HDR_MAX], const picture_header_t *f, uint32_t crc, uint32_t bytes) {
    return snprintf(h, BR_HDR_MAX, "VF%c %" PRIu32 " %" PRId64 " %u %u %u %08" PRIx32 " %u %u %u %d %d %" PRIu32 "\n", f->h264 ? 'H' : 'J', f->seq, f->t_us, f->rows, f->px,
                    f->missing, crc, f->quality, f->field, f->state, f->tip, f->blank, bytes);
}

static void send_field(picture_t *p) {
    const unsigned rows = rows_of(p), quality = p->quality;
    const uint32_t target = p->bytes_per_s / (p->ntsc ? 60 : 50), seq = p->seq++;
    const uint8_t *data;
    char h[BR_HDR_MAX];
    fill_missing(p, rows);
    const size_t n = p->encode(p->image, p->px, rows, quality, &data);
    if (!n) p->failed++;                                       /* it may not have fitted */
    p->quality = picture_quality(quality, n ? (uint32_t)n : 2 * target, target);
    if (n) {
        const picture_header_t f = { .seq = seq, .t_us = p->t_us, .rows = rows, .px = p->px, .missing = rows - p->got, .quality = quality, .field = p->field,
                                     .state = p->second * 2u + p->ntsc * 4u, .tip = p->tip, .blank = p->blank };
        const int k = picture_header(h, &f, p->crc_fn(0, data, (uint32_t)n), (uint32_t)n);
        p->out(p->ctx, (const uint8_t *)h, (size_t)k);
        p->out(p->ctx, data, n);
    }
    p->got = 0;
}

static void start_field(picture_t *p, const br_lines_t *l, uint8_t flags, uint8_t field) {
    memset(p->have, 0, sizeof(p->have));
    p->px = l->px; p->t_us = l->t_us; p->tip = l->tip; p->blank = l->blank; p->field = field;
    p->second = flags & F_FIELD2; p->ntsc = flags & F_NTSC;
}

static void draw_line(picture_t *p, const br_lines_t *l, const uint8_t *rec) {
    const unsigned line = rec[0] | (unsigned)rec[1] << 8;
    const uint8_t flags = rec[2], field = rec[3];
    const bool second = flags & F_FIELD2, ntsc = flags & F_NTSC;
    const unsigned first = ntsc ? (second ? 285 : 22) : (second ? 336 : 23);
    if (!(flags & F_VLOCK) || line < first || line - first >= (ntsc ? 240u : 288u)) return;
    if (p->got && (field != p->field || second != p->second || ntsc != p->ntsc || l->px != p->px)) send_field(p);
    if (!p->got) start_field(p, l, flags, field);
    const unsigned row = line - first;
    uint8_t *to = p->image + row * p->px;
    for (unsigned x = 0; x < p->px; x++) { const uint8_t v = rec[BR_REC + x]; to[x] = v < WRAPPED ? 255 : v; }
    if (!p->have[row]) p->got++;
    p->have[row] = true;
}

bool picture_lines(picture_t *p, const br_lines_t *l) {
    if (!l->px || l->px % BLOCK || l->px > PICTURE_PX_MAX) return false;
    if (!l->seq) { p->got = 0; p->seq = 0; }                   /* a new VFM */
    for (unsigned k = 0; k < l->records; k++) draw_line(p, l, l->payload + k * (BR_REC + l->px));
    return true;
}
