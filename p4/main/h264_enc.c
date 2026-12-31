/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "h264_enc.h"
#include <string.h>
#include "esp_h264_enc_dual.h"
#include "esp_h264_enc_dual_hw.h"
#include "esp_timer.h"
#include "h264_rate.h"

/* Not in the public headers of esp_h264; the same names in 1.5.2, the version of idf_component.yml.  Its own rate control
 * (h264_rate.h says why not) keeps to the QP that it gets here */
esp_h264_err_t esp_h264_enc_hw_get_rc_hd(esp_h264_enc_param_hw_handle_t handle, void **rc);
void esp_h264_enc_hw_rc_set_qp(void *rc, uint8_t qp_max, uint8_t qp_min);

#define QP_MIN 20u                /* below it, only the noise gets better */
#define GOP 15u                   /* frames from one whole picture to the next, under a second: what a lost one spoils */
#define FPS_MIN 15u               /* what the decoder gives in detail, and to start with.  Through a USB slower than kBps fewer come,
                                   * and larger ones for that would make them fewer still */

static esp_h264_enc_dual_handle_t enc;
static esp_h264_enc_param_hw_handle_t stream[2];
static h264_enc_cfg_t cfg;
static unsigned fps;
static bool turn;                 /* the second field is next */
static uint32_t max_us;
static h264_rate_t rate;
static unsigned qp;               /* of the frame */
static int error;

void h264_enc_close(void) {
    if (enc) (void)esp_h264_enc_dual_del(enc);
    enc = NULL;
}

bool h264_enc_is_open(void) { return enc; }

bool h264_enc_open(const h264_enc_cfg_t *c) {
    h264_enc_close();
    /* opened again after a field that failed: it goes on with its QP */
    if (memcmp(&cfg, c, sizeof(cfg))) h264_rate_init(&rate, QP_MIN < c->qp_max ? QP_MIN : c->qp_max - 1, c->qp_max, GOP);
    cfg = *c; fps = FPS_MIN; turn = false;
    const esp_h264_enc_cfg_t one = {
        .pic_type = ESP_H264_RAW_FMT_UYVY, .gop = GOP, .fps = FPS_MIN,
        .res = { .width = (uint16_t)cfg.px, .height = (uint16_t)cfg.rows },
        .rc = { .bitrate = cfg.kBps * 1000 * 8 / 2, .qp_min = (uint8_t)rate.qp_min, .qp_max = (uint8_t)cfg.qp_max },
    };
    const esp_h264_enc_cfg_dual_hw_t both = { .cfg0 = one, .cfg1 = one };
    if (esp_h264_enc_dual_hw_new(&both, &enc) != ESP_H264_ERR_OK) { enc = NULL; return false; }
    if (esp_h264_enc_dual_hw_get_param_hd0(enc, &stream[0]) != ESP_H264_ERR_OK || esp_h264_enc_dual_hw_get_param_hd1(enc, &stream[1]) != ESP_H264_ERR_OK ||
        esp_h264_enc_dual_open(enc) != ESP_H264_ERR_OK) { h264_enc_close(); return false; }
    return true;
}

size_t h264_enc_field(bool second, const uint8_t *image, uint8_t *out, size_t size, bool *key, unsigned *used_qp) {
    if (!enc || second != turn) return 0;
    void *rc = NULL;
    if (!second) qp = h264_rate_qp(&rate);
    if (esp_h264_enc_hw_get_rc_hd(stream[second], &rc) != ESP_H264_ERR_OK || !rc) return 0;
    esp_h264_enc_hw_rc_set_qp(rc, (uint8_t)qp, (uint8_t)qp);
    esp_h264_enc_in_frame_t in = { .raw_data = { .buffer = (uint8_t *)image, .len = 2 * cfg.px * cfg.rows } };
    esp_h264_enc_out_frame_t to = { .raw_data = { .buffer = out, .len = (uint32_t)size } };
    const int64_t t0 = esp_timer_get_time();
    const esp_h264_err_t e = esp_h264_enc_dual_process_one(enc, second, &in, &to);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > max_us) max_us = us;
    if (e != ESP_H264_ERR_OK) { error = e; return 0; }
    turn = !second;
    *key = to.frame_type == ESP_H264_FRAME_TYPE_IDR;
    *used_qp = qp;
    h264_rate_coded(&rate, *key, to.length, cfg.kBps * 1000 / (2 * fps));
    return to.length;
}

void h264_enc_fps(unsigned n) {
    if (n < FPS_MIN) n = FPS_MIN;
    if (!enc || n == fps || n > 60) return;
    fps = n;
}

int h264_enc_error(void) { const int e = error; error = 0; return e; }
uint32_t h264_enc_max_us(void) { const uint32_t us = max_us; max_us = 0; return us; }
