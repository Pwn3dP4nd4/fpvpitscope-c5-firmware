// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 pitscope-c5 contributors
#include "ota_receive.h"
#include <stdbool.h>

/* The next byte as it came, or -1 if the host has gone */
typedef struct { const ota_io_t *io; uint8_t b[256]; int n, at; } source_t;

static int next_byte(source_t *s) {
    if (s->at == s->n) {
        const uint32_t t0 = s->io->ms(s->io->ctx);
        s->at = 0;
        while ((s->n = s->io->read(s->io->ctx, s->b, sizeof(s->b))) <= 0) {
            s->n = 0;
            if (s->io->ms(s->io->ctx) - t0 >= OTA_QUIET_MS) return -1;
            s->io->wait(s->io->ctx);
        }
    }
    return s->b[s->at++];
}

ota_result_t ota_receive(const ota_io_t *io, size_t size) {
    uint8_t piece[OTA_PIECE];
    source_t s = { .io = io };
    for (size_t left = size; left;) {
        const size_t want = left < OTA_PIECE ? left : OTA_PIECE;
        for (size_t k = 0; k < want; k++) {
            int c = next_byte(&s);
            if (c < 0) return OTA_HOST_GONE;
            if (c == '\n') return OTA_CUT;
            if (c == OTA_ESCAPE) {
                c = next_byte(&s);
                if (c < 0) return OTA_HOST_GONE;
                if (c != 1 && c != 2) return c == '\n' ? OTA_CUT : OTA_BAD_BYTE;
                c = c == 1 ? '\n' : OTA_ESCAPE;
            }
            piece[k] = (uint8_t)c;
        }
        if (io->write(io->ctx, piece, want)) return OTA_NOT_WRITTEN;
        left -= want;
        io->say(io->ctx, "+\n");
    }
    const int end = next_byte(&s);
    return end == '\n' ? OTA_RECEIVED : end < 0 ? OTA_HOST_GONE : OTA_BAD_BYTE;
}
