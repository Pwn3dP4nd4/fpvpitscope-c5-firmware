/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "bridge.h"
#include <stdio.h>
#include <string.h>

#define LINES_MAX 64u
#define PX_MAX 256u

/* ---- C5 -> host ---------------------------------------------------------- */
void br_c5_init(br_c5_t *b, br_crc_t crc_fn, br_out_t out, void *ctx) {
    memset(b, 0, sizeof(*b));
    b->crc_fn = crc_fn; b->out = out; b->ctx = ctx;
}

static void release_header(br_c5_t *b) {
    if (b->hn) b->out(b->ctx, b->hdr, b->hn);
    b->hn = 0;
}

/* Can the first b->hn bytes of the line still be "VFS ", "VFL ", "VFC ", "VFZ " or PHASE_MAGIC? */
static bool may_be_frame(const br_c5_t *b) {
    const char *const want[4] = { "V", "F", "SLCZP", b->hdr[2] == 'P' ? "1" : " " };
    for (unsigned k = 0; k < b->hn && k < 4; k++) if (!b->hdr[k] || !strchr(want[k], b->hdr[k])) return false;
    return true;
}

/* A complete header line in b->hdr: payload length and checksum */
static bool parse_header(br_c5_t *b, uint32_t *len) {
    char line[BR_HDR_MAX + 1];
    memcpy(line, b->hdr, b->hn); line[b->hn] = 0;
    unsigned seq, records, px, x, crc, st, bytes; int tip, blank, at = 0, end = 0; long long t;
    const int m = sscanf(line + 4, "%u %lld %u %u %u %n%x%n %d %d %u %u", &seq, &t, &records, &px, &x, &at, &crc, &end, &tip, &blank, &st, &bytes);
    if (m < 6 || end - at != 8 || records > LINES_MAX || px > PX_MAX) return false;
    if (line[2] == 'Z' && (m != 10 || bytes > BR_PAYLOAD_MAX)) return false;
    *len = line[2] == 'Z' ? bytes : records * (BR_REC + px);
    b->frame = (br_lines_t){ .seq = seq, .t_us = t, .px = px, .records = records, .tip = tip, .blank = blank, .payload = b->payload };
    b->want = crc; b->sum_at = 4 + at;
    return true;
}

/* The held VFS frame leaves as VFL, or goes to b->lines */
static void send_lines(br_c5_t *b) {
    word_sum_t s = {0};
    word_sum_add(&s, b->payload, b->pn);
    const bool good = word_sum_end(&s) == b->want;
    b->frames++; b->bad += !good;
    b->state = BR_LINE;
    if (b->lines && good && b->lines(b->ctx, &b->frame)) { b->hn = 0; return; }
    uint32_t crc = b->crc_fn(0, b->payload, b->pn);
    if (!good) crc = ~crc;                                     /* damaged on the way: the host must see it */
    for (unsigned k = 0; k < 8; k++) b->hdr[b->sum_at + (int)k] = (uint8_t) "0123456789abcdef"[(crc >> (28 - 4 * k)) & 15u];
    b->hdr[2] = 'L';
    release_header(b);
    if (b->pn) b->out(b->ctx, b->payload, b->pn);
}

/* The binary header of a packet of phases, not a line of text */
static void phase_header(br_c5_t *b) {
    if (b->hn < PHASE_HDR) return;
    memcpy(&b->phase, b->hdr, PHASE_HDR);
    b->hn = 0;
    const uint32_t n = b->phase.count_lsb & 0xffffu;
    if (!n || n > PHASE_CODES || (n & 3)) { b->bad++; return; }
    b->state = BR_PHASE; b->left = n; b->pn = 0;
}

static void end_phases(br_c5_t *b) {
    const bool good = b->phase.check == phase_check(&b->phase, phase_sum((const uint32_t *)b->payload, b->pn / 4));
    b->frames++; b->bad += !good;
    b->state = BR_LINE;
    if (good && b->phases) b->phases(b->ctx, &b->phase, b->payload);
}

static void header_byte(br_c5_t *b, uint8_t c) {
    b->hdr[b->hn++] = c;
    if (b->hn >= 4 && b->hdr[2] == 'P' && may_be_frame(b)) { phase_header(b); return; }
    if (!may_be_frame(b) || (c != '\n' && b->hn == BR_HDR_MAX)) {
        release_header(b);
        b->state = c == '\n' ? BR_LINE : BR_TEXT;
        return;
    }
    if (c != '\n') return;
    uint32_t len;
    if (!parse_header(b, &len)) { release_header(b); return; }
    if (b->hdr[2] == 'S') {
        b->state = BR_VFS; b->left = len; b->pn = 0;
        if (!len) send_lines(b);
        return;
    }
    release_header(b);
    b->left = len;
    if (len) b->state = BR_BINARY;
}

void br_c5_feed(br_c5_t *b, const uint8_t *p, size_t n) {
    while (n) {
        size_t k = n;
        const uint8_t *nl;
        switch (b->state) {
        case BR_LINE:
            k = 1;
            header_byte(b, *p);
            break;
        case BR_TEXT:
            if ((nl = memchr(p, '\n', n))) { k = (size_t)(nl - p) + 1; b->state = BR_LINE; }
            b->out(b->ctx, p, k);
            break;
        case BR_BINARY:
            if (k > b->left) k = b->left;
            b->out(b->ctx, p, k);
            if (!(b->left -= (uint32_t)k)) b->state = BR_LINE;
            break;
        case BR_VFS:
        case BR_PHASE:
            if (k > b->left) k = b->left;
            memcpy(b->payload + b->pn, p, k);
            b->pn += (uint32_t)k;
            if (b->left -= (uint32_t)k) break;
            if (b->state == BR_VFS) send_lines(b);
            else end_phases(b);
            break;
        }
        p += k; n -= k;
    }
}

void br_c5_idle(br_c5_t *b) {
    if (b->state == BR_TEXT || (b->state == BR_LINE && !b->hn)) return;
    if (b->state == BR_PHASE || (b->hn >= 4 && b->hdr[2] == 'P')) b->hn = 0;      /* half a packet is of no use to the host */
    release_header(b);
    if (b->state == BR_VFS && b->pn) b->out(b->ctx, b->payload, b->pn);
    b->state = BR_LINE;
}

bool br_c5_between(const br_c5_t *b) { return b->state == BR_LINE && !b->hn; }

/* ---- host -> C5 ---------------------------------------------------------- */
void br_host_init(br_host_t *h, br_out_t to_c5, br_command_t command, void *ctx) {
    memset(h, 0, sizeof(*h));
    h->to_c5 = to_c5; h->command = command; h->ctx = ctx;
}

/* Nothing of this line has been sent and it starts (so far) like a command of the bridge */
static bool for_bridge(const br_host_t *h) { return !h->sent && h->n && !memcmp(h->line, "P4", h->n < 2 ? h->n : 2); }

static void pass_line(br_host_t *h) {
    if (h->n > h->sent) h->to_c5(h->ctx, (const uint8_t *)h->line + h->sent, h->n - h->sent);
    h->sent = h->n;
}

void br_host_feed(br_host_t *h, const uint8_t *p, size_t n) {
    for (; n; n--, p++) {
        if (h->n == sizeof(h->line)) { pass_line(h); h->n = h->sent = 1; }     /* sent stays set: not a bridge command */
        h->line[h->n++] = (char)*p;
        if (*p != '\n') continue;
        if (h->n >= 3 && for_bridge(h)) {
            h->n--;
            if (h->line[h->n - 1] == '\r') h->n--;
            h->line[h->n] = 0;
            h->command(h->ctx, h->line);
        } else pass_line(h);
        h->n = h->sent = 0;
    }
    if (!for_bridge(h)) pass_line(h);        /* the C5 stops a run on any byte: do not wait for the end of the line */
}
