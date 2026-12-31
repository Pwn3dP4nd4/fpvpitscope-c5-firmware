/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * JPEG peripheral of the ESP32-P4, for picture.c (grey, internal memory) and raw_video.c (colour, PSRAM). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool jpeg_enc_init(uint8_t **image);        /* memory for the picture; false: not enough.  Once is enough */
size_t jpeg_enc_run(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, const uint8_t **data);
bool jpeg_enc_engine(void);                 /* the encoder alone */
/* YUV 4:2:2, 2 bytes per pixel; image and out aligned to 128 bytes.  0: it did not work or did not fit */
size_t jpeg_enc_colour(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, uint8_t *out, size_t size);
uint32_t jpeg_enc_max_us(void);             /* the slowest since the last call */
