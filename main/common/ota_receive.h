// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 pitscope-c5 contributors
/* The firmware file of an update, as it comes from the host behind the line "OTA <size>" (ota_command.h).  No ESP-IDF here.
 *
 * The file is sent in pieces of OTA_PIECE bytes of it, each answered with a line "+", and a line feed ends it.  There is never
 * another line feed: 0x0a goes as 0x1b 0x01 and 0x1b as 0x1b 0x02.  So nothing in a firmware can look like a command of the
 * bridge of the ESP32-P4, which holds back what starts a line with "P4", and a line feed before the end is the host giving up. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define OTA_PIECE 1024u
#define OTA_ESCAPE 0x1b
#define OTA_QUIET_MS 3000u            /* without a byte for so long, the host has gone */

typedef struct {
    void *ctx;
    int (*read)(void *ctx, void *buf, size_t n);              /* what has come, without waiting */
    void (*wait)(void *ctx);                                  /* a moment without anything to read */
    uint32_t (*ms)(void *ctx);
    void (*say)(void *ctx, const char *line);
    int (*write)(void *ctx, const void *p, size_t n);         /* to the flash, in order; 0 if it went well */
} ota_io_t;

typedef enum { OTA_RECEIVED, OTA_HOST_GONE, OTA_CUT, OTA_BAD_BYTE, OTA_NOT_WRITTEN } ota_result_t;

ota_result_t ota_receive(const ota_io_t *io, size_t size);
