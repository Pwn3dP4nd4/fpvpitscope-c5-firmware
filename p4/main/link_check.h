/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Checks the byte stream of the C5: test blocks (sdio_test_proto.h) and the VFL video line frames of
 * docs/espsoup-c5.md.  Every frame has a sequence number and a CRC-32; VFS frames are VFL frames with the word sum of
 * VFMZ instead (SDIOVFM 3).  Plain C, tested on the host. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t (*lc_crc_t)(uint32_t crc, const uint8_t *p, uint32_t n);   /* esp_rom_crc32_le / zlib crc32 */

typedef struct {
    uint64_t bytes;      /* received, everything */
    uint64_t skipped;    /* of them, outside any frame */
    uint32_t frames;     /* complete, good or bad CRC */
    uint32_t lines;      /* video lines in good VFL frames */
    uint32_t lost;       /* missing sequence numbers */
    uint32_t crc_err;
    uint32_t resync;     /* times the framing was lost */
} lc_stats_t;

typedef struct {
    lc_crc_t crc_fn;
    lc_stats_t st;
    uint32_t expect;             /* next sequence number */
    uint8_t hdr[128]; unsigned hn;
    uint32_t left, crc, crc_want, nlines;   /* payload being received */
    bool word_sum; unsigned wn; uint32_t w, sa, sb;   /* VFS: bytes of the word being received, running sums */
    bool skipping;
} lc_t;

void lc_init(lc_t *c, lc_crc_t crc_fn);
void lc_feed(lc_t *c, const uint8_t *p, size_t n);
