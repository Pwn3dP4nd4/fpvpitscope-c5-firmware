/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * H.264 peripheral of the ESP32-P4, for the fields of raw_video.c (UYVY).  The two fields of a frame go to two streams,
 * each predicted from its own last field: as one stream, the half line between them cost 20 to 50 % more bytes
 * (measured with x264 on fields recorded from the board).  Uses 82 kB of internal memory while it is open. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { unsigned px, rows, kBps, qp_max; } h264_enc_cfg_t;      /* kBps: of both streams together */

bool h264_enc_open(const h264_enc_cfg_t *cfg);      /* closes the one before; the next field of each stream is a whole picture */
void h264_enc_close(void);
bool h264_enc_is_open(void);
/* No field takes more, whatever it has.  The encoder stops for a second, and starts again, when one does not fit: with 96 kB
 * it happened with the noise of a weak signal (three times in 36 s, 2026-12-31) */
#define H264_ENC_ROOM (256u * 1024)
/* image: 2 bytes per pixel; image and out aligned to 128 bytes.  Fields in turns, the first one of a frame first: 0 if it
 * is not its turn, if it did not fit or if it failed, and then it has to be opened again */
size_t h264_enc_field(bool second, const uint8_t *image, uint8_t *out, size_t size, bool *key, unsigned *qp);
void h264_enc_fps(unsigned frames_per_s);           /* those that really come: the bytes are shared among them, or among 15 */
int h264_enc_error(void);                           /* the last one of esp_h264 since the last call, 0 if none */
uint32_t h264_enc_max_us(void);                     /* the slowest since the last call */
