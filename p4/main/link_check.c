/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "link_check.h"
#include <stdio.h>
#include <string.h>
#include "sdio_test_proto.h"

#define SDT_LEN_MAX 4096u
#define VFL_LINES_MAX 64u     /* a frame of the C5 has up to 24 */
#define VFL_PX_MAX 256u
#define VFL_REC 8u            /* line record header */

typedef enum { HDR_MORE, HDR_BAD, HDR_OK } hdr_state_t;
typedef struct { unsigned size; uint32_t seq, len, crc, nlines; bool word_sum; } frame_t;

void lc_init(lc_t *c, lc_crc_t crc_fn) {
    memset(c, 0, sizeof(*c));
    c->crc_fn = crc_fn;
}

static hdr_state_t parse_block(const lc_t *c, frame_t *f) {
    sdt_hdr_t h;
    if (c->hn < SDT_HDR) return HDR_MORE;
    memcpy(&h, c->hdr, sizeof(h));
    if (h.check != sdt_check(&h) || h.len > SDT_LEN_MAX) return HDR_BAD;
    *f = (frame_t){ .size = SDT_HDR, .seq = h.seq, .len = h.len, .crc = h.crc };
    return HDR_OK;
}

static hdr_state_t parse_vfl(const lc_t *c, frame_t *f) {
    const uint8_t *nl = memchr(c->hdr, '\n', c->hn);
    if (!nl) return c->hn < sizeof(c->hdr) ? HDR_MORE : HDR_BAD;
    char line[sizeof(c->hdr)];
    const unsigned n = (unsigned)(nl - c->hdr);
    memcpy(line, c->hdr, n); line[n] = 0;
    unsigned seq, nlines, px, gap, crc; long long t;
    if (sscanf(line + 4, "%u %lld %u %u %u %x", &seq, &t, &nlines, &px, &gap, &crc) != 6) return HDR_BAD;
    if (nlines > VFL_LINES_MAX || px > VFL_PX_MAX) return HDR_BAD;
    *f = (frame_t){ .size = n + 1, .seq = seq, .len = nlines * (VFL_REC + px), .crc = crc, .nlines = nlines,
                    .word_sum = line[2] == 'S' };
    return HDR_OK;
}

static hdr_state_t parse_header(const lc_t *c, frame_t *f) {
    const unsigned n = c->hn < 4 ? c->hn : 4;
    if (!memcmp(c->hdr, "SDT1", n)) return n < 4 ? HDR_MORE : parse_block(c, f);
    if (!memcmp(c->hdr, "VFL ", n) || !memcmp(c->hdr, "VFS ", n)) return n < 4 ? HDR_MORE : parse_vfl(c, f);
    return HDR_BAD;
}

/* vfz_sum of the C5 (demod_dsp.h) in pieces of any size; payloads are whole words */
static void sum_feed(lc_t *c, const uint8_t *p, uint32_t n) {
    while (n--) {
        c->w |= (uint32_t)*p++ << (8 * c->wn);
        if (++c->wn < 4) continue;
        c->sa += c->w; c->sb += c->sa;
        c->w = 0; c->wn = 0;
    }
}

static void frame_end(lc_t *c) {
    if (c->word_sum) c->crc = c->sa ^ (c->sb << 16 | c->sb >> 16);
    c->st.frames++;
    if (c->crc == c->crc_want) c->st.lines += c->nlines;
    else c->st.crc_err++;
}

static void frame_begin(lc_t *c, const frame_t *f) {
    if (f->seq < c->expect) c->expect = 0;      /* a new run of the C5, which starts at 0 */
    c->st.lost += f->seq - c->expect;
    c->expect = f->seq + 1;
    c->skipping = false;
    c->left = f->len; c->crc = 0; c->crc_want = f->crc; c->nlines = f->nlines;
    c->word_sum = f->word_sum; c->wn = 0; c->w = c->sa = c->sb = 0;
    if (!c->left) frame_end(c);
}

static void feed(lc_t *c, const uint8_t *p, size_t n) {
    while (n) {
        if (c->left) {
            const uint32_t k = n < c->left ? (uint32_t)n : c->left;
            if (c->word_sum) sum_feed(c, p, k);
            else c->crc = c->crc_fn(c->crc, p, k);
            p += k; n -= k; c->left -= k;
            if (!c->left) frame_end(c);
            continue;
        }
        c->hdr[c->hn++] = *p++; n--;
        frame_t f; hdr_state_t s;
        while ((s = parse_header(c, &f)) == HDR_BAD) {      /* look for the next frame one byte further on */
            if (!c->skipping) { c->skipping = true; c->st.resync++; }
            c->st.skipped++;
            memmove(c->hdr, c->hdr + 1, --c->hn);
            if (!c->hn) break;
        }
        if (s != HDR_OK) continue;
        uint8_t rest[sizeof(c->hdr)]; const unsigned nr = c->hn - f.size;   /* only after a resync */
        memcpy(rest, c->hdr + f.size, nr);
        c->hn = 0;
        frame_begin(c, &f);
        feed(c, rest, nr);
    }
}

void lc_feed(lc_t *c, const uint8_t *p, size_t n) {
    c->st.bytes += n;
    feed(c, p, n);
}
