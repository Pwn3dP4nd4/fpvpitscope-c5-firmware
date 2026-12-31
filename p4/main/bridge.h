/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * What the USB <-> SDIO bridge does with the bytes.  Plain C, tested on the host (tests/test_p4_bridge.py).
 *
 * C5 -> host: everything passes unchanged except the frames VFS, video lines that the C5 sends to the P4 with a cheap
 * word sum.  They are checked and leave as VFL with the CRC-32 the hosts expect (docs/espsoup-c5.md).
 * The packets of VFMRAW (phase_proto.h) never reach the host: they go to br_c5_t.phases.
 * Host -> C5: everything passes unchanged except lines that start with "P4", which are commands of the bridge. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "phase_proto.h"
#include "word_sum.h"

typedef uint32_t (*br_crc_t)(uint32_t crc, const uint8_t *p, uint32_t n);   /* esp_rom_crc32_le / zlib crc32 */
typedef void (*br_out_t)(void *ctx, const uint8_t *p, size_t n);
typedef void (*br_command_t)(void *ctx, const char *line);

#define BR_HDR_MAX 128u
#define BR_PAYLOAD_MAX (64u * 264u)       /* a VFM frame of the C5 has up to 24 lines */
#define BR_REC 8u                         /* bytes in front of the pixels of each line */
#define BR_LINE_MAX 128u                  /* command line of the C5 */

/* The lines of a good VFS frame */
typedef struct { uint32_t seq; int64_t t_us; unsigned px, records; int tip, blank; const uint8_t *payload; } br_lines_t;

typedef struct {
    br_crc_t crc_fn; br_out_t out; void *ctx;
    bool (*lines)(void *ctx, const br_lines_t *l);     /* NULL, or takes the lines instead of the host; false: not these */
    void (*phases)(void *ctx, const phase_hdr_t *h, const uint8_t *codes);        /* good packets; NULL: dropped */
    br_lines_t frame;                     /* of the last header */
    uint32_t frames, bad;                 /* VFS frames and VFMRAW packets; of them, with a wrong sum (the lines are sent with a wrong CRC) */
    enum { BR_LINE, BR_TEXT, BR_BINARY, BR_VFS, BR_PHASE } state;   /* line start, rest of a line, payload to pass, payloads to check */
    uint8_t hdr[BR_HDR_MAX]; unsigned hn; /* start of a line; of a VFS frame it has not been sent yet */
    uint32_t left, want, pn;
    int sum_at;                           /* where the 8 digits of the sum are in hdr */
    phase_hdr_t phase;
    uint8_t payload[BR_PAYLOAD_MAX] __attribute__((aligned(4)));
} br_c5_t;

void br_c5_init(br_c5_t *b, br_crc_t crc_fn, br_out_t out, void *ctx);
void br_c5_feed(br_c5_t *b, const uint8_t *p, size_t n);
/* Nothing has come for a while (BR_IDLE_MS): lets go what was held back waiting for the rest of a frame. */
#define BR_IDLE_MS 100
void br_c5_idle(br_c5_t *b);
/* Between two lines or frames, where a reply of the bridge breaks nothing. */
bool br_c5_between(const br_c5_t *b);

typedef struct {
    br_out_t to_c5; br_command_t command; void *ctx;
    char line[BR_LINE_MAX]; unsigned n, sent;
} br_host_t;

void br_host_init(br_host_t *h, br_out_t to_c5, br_command_t command, void *ctx);
void br_host_feed(br_host_t *h, const uint8_t *p, size_t n);
