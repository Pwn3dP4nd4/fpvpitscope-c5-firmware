/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "jpeg_enc.h"
#include "driver/jpeg_encode.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "picture.h"

#define OUT_SIZE 65536u           /* a field at 256 px takes 14-17 kB at 850 kB/s */
#define ALIGN 128u
#define TIMEOUT_MS 50

static jpeg_encoder_handle_t engine;
static uint8_t *picture, *out;
static uint32_t max_us;

bool jpeg_enc_engine(void) {
    const jpeg_encode_engine_cfg_t cfg = { .timeout_ms = TIMEOUT_MS };
    if (!engine && jpeg_new_encoder_engine(&cfg, &engine) != ESP_OK) engine = NULL;
    return engine;
}

/* P4RAW may have taken the internal memory */
static uint8_t *buffer(size_t n) {
    uint8_t *p = heap_caps_aligned_calloc(ALIGN, 1, n, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    return p ? p : heap_caps_aligned_calloc(ALIGN, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

bool jpeg_enc_init(uint8_t **image) {
    if (!picture) picture = buffer(PICTURE_PX_MAX * PICTURE_ROWS_MAX);
    if (!out) out = buffer(OUT_SIZE);
    *image = picture;
    return picture && out && jpeg_enc_engine();
}

static size_t encode(const jpeg_encode_cfg_t *cfg, const uint8_t *image, size_t bytes, uint8_t *to, size_t size) {
    uint32_t n = 0;
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t e = jpeg_encoder_process(engine, cfg, image, bytes, to, size, &n);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > max_us) max_us = us;
    return e == ESP_OK ? n : 0;
}

size_t jpeg_enc_run(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, const uint8_t **data) {
    const jpeg_encode_cfg_t cfg = {
        .width = px, .height = rows, .src_type = JPEG_ENCODE_IN_FORMAT_GRAY, .sub_sample = JPEG_DOWN_SAMPLING_GRAY, .image_quality = quality,
    };
    *data = out;
    return encode(&cfg, image, px * rows, out, OUT_SIZE);
}

size_t jpeg_enc_colour(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, uint8_t *to, size_t size) {
    const jpeg_encode_cfg_t cfg = {
        .width = px, .height = rows, .src_type = JPEG_ENCODE_IN_FORMAT_YUV422, .sub_sample = JPEG_DOWN_SAMPLING_YUV422, .image_quality = quality,
    };
    return encode(&cfg, image, 2 * px * rows, to, size);
}

uint32_t jpeg_enc_max_us(void) { const uint32_t us = max_us; max_us = 0; return us; }
