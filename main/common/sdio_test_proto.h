/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Test blocks of the C5 -> P4 SDIO link, shared by both firmwares and the host tests: a 20-byte little-endian header
 * and the payload.  The payload of a send buffer stays the same for a whole run (its CRC-32 is computed once), so that
 * a block costs the C5 only its header; the sequence number and the header check catch a buffer sent twice or half. */
#pragma once
#include <stdint.h>

#define SDT_MAGIC 0x31544453u   /* "SDT1" */
#define SDT_HDR 20u

typedef struct { uint32_t magic, seq, len, crc, check; } sdt_hdr_t;   /* len, crc: of the payload */

static inline uint32_t sdt_check(const sdt_hdr_t *h) { return ~(h->magic ^ h->seq ^ h->len ^ h->crc); }
static inline sdt_hdr_t sdt_hdr(uint32_t seq, uint32_t len, uint32_t crc) {
    sdt_hdr_t h = { SDT_MAGIC, seq, len, crc, 0 };
    h.check = sdt_check(&h);
    return h;
}
