/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "raw_video.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "jpeg_enc.h"
#include "picture.h"

#define RING 512u                 /* packets: 105 ms of video, 1 MB */
#define FIELDS 4u                 /* being drawn, waiting and being sent: two frames */
#define FIELD_BYTES (VIDEO_LINE_BYTES * VIDEO_ROWS_MAX)
#define JPEG_SIZE (96u * 1024)
#define ALIGN 128u
#define STATE_COLOUR 8u

typedef struct { bool first; uint32_t index, count; uint8_t codes[PHASE_CODES]; } packet_t;
typedef struct { uint8_t *image; video_field_t f; uint32_t seq; } drawn_t;

static packet_t *ring;
static _Atomic uint32_t ring_in, ring_out;        /* free-running; one writer each */
static TaskHandle_t decoder;
static QueueHandle_t q_empty, q_drawn;
static video_t *video;
static uint8_t *jpeg;
static raw_video_cfg_t cfg;
static raw_video_send_t send_fn;
static drawn_t drawing; static bool frame_on;
static uint32_t field_seq;
static volatile unsigned quality;
/* of the last run */
static struct { uint32_t packets, lost, full, backlog_max, sent, failed; int64_t t0, t1, busy_us; } st;
static uint32_t next_seq; static bool restart;    /* a new run whose first packet has not entered the ring */

/* ---- packets, from the bridge task --------------------------------------- */
void raw_video_packet(void *ctx, const phase_hdr_t *h, const uint8_t *codes) {
    (void)ctx;
    const int64_t now = esp_timer_get_time();
    if (h->seq < next_seq || !next_seq) { memset(&st, 0, sizeof(st)); st.t0 = now; next_seq = 0; restart = true; }
    st.packets++; st.lost += h->seq - next_seq; st.t1 = now;
    next_seq = h->seq + 1;
    const uint32_t in = atomic_load_explicit(&ring_in, memory_order_relaxed), used = in - atomic_load_explicit(&ring_out, memory_order_acquire);
    if (used > st.backlog_max) st.backlog_max = used;
    if (used >= RING) { st.full++; return; }
    packet_t *p = &ring[in % RING];
    p->first = restart; restart = false;
    p->index = h->index; p->count = h->count_lsb & 0xffffu;
    memcpy(p->codes, codes, p->count);
    atomic_store_explicit(&ring_in, in + 1, memory_order_release);
    xTaskNotifyGive(decoder);
}

/* ---- decoder task -------------------------------------------------------- */
/* Two fields or none, so that the host can put them together */
static uint8_t *begin_field(void *ctx, const video_field_t *f) {
    (void)ctx;
    if (!f->second) frame_on = uxQueueMessagesWaiting(q_empty) >= 2 && ring_in - ring_out < RING / 2;
    if (!frame_on || xQueueReceive(q_empty, &drawing, 0) != pdTRUE) return NULL;
    return drawing.image;
}
static void end_field(void *ctx, const video_field_t *f, uint8_t *image) {
    (void)ctx; (void)image;
    drawing.f = *f; drawing.seq = field_seq++;
    xQueueSend(q_drawn, &drawing, 0);                 /* as long as there are fields: it does not wait */
    drawing.image = NULL;
}

static void start_decoder(void) {
    const video_out_t out = { begin_field, end_field, NULL };
    if (drawing.image) xQueueSend(q_empty, &drawing, 0);      /* the run before ended in the middle of a field */
    drawing.image = NULL;
    frame_on = false; field_seq = 0;
    video_init(video, &out, cfg.order);
}

static void decoder_task(void *arg) {
    (void)arg;
    for (;;) {
        const uint32_t out = atomic_load_explicit(&ring_out, memory_order_relaxed);
        if (out == atomic_load_explicit(&ring_in, memory_order_acquire)) { ulTaskNotifyTake(pdTRUE, portMAX_DELAY); continue; }
        const packet_t *p = &ring[out % RING];
        const int64_t t0 = esp_timer_get_time();
        if (p->first) start_decoder();
        video_feed(video, p->codes, p->count, p->index);
        st.busy_us += esp_timer_get_time() - t0;
        atomic_store_explicit(&ring_out, out + 1, memory_order_release);
    }
}

/* ---- sender task --------------------------------------------------------- */
static void send_field(const drawn_t *d) {
    const uint32_t target = cfg.kBps * 1000 / (d->f.ntsc ? 60 : 50);
    if (!d->seq || quality < cfg.quality_min) quality = PICTURE_QUALITY_START > cfg.quality_min ? PICTURE_QUALITY_START : cfg.quality_min;
    const unsigned q = quality;
    const size_t n = jpeg_enc_colour(d->image, VIDEO_PX, d->f.rows, q, jpeg, JPEG_SIZE);
    const unsigned next = picture_quality(q, n ? (uint32_t)n : 2 * target, target);
    quality = next < cfg.quality_min ? cfg.quality_min : next;
    if (!n) { st.failed++; return; }
    char h[BR_HDR_MAX];
    const picture_header_t f = { .seq = d->seq, .t_us = d->f.t_us, .rows = d->f.rows, .px = VIDEO_PX, .missing = d->f.missing, .quality = q, .field = d->f.field,
                                 .state = d->f.second * 2u + d->f.ntsc * 4u + STATE_COLOUR, .tip = d->f.tip_khz, .blank = d->f.blank_khz };
    const int k = picture_header(h, &f, esp_rom_crc32_le(0, jpeg, (uint32_t)n), (uint32_t)n);
    if (send_fn((const uint8_t *)h, (size_t)k, jpeg, n)) st.sent++;
}

static void sender_task(void *arg) {
    (void)arg;
    drawn_t d;
    for (;;) {
        xQueueReceive(q_drawn, &d, portMAX_DELAY);
        send_field(&d);
        xQueueSend(q_empty, &d, portMAX_DELAY);
    }
}

/* ---- set up -------------------------------------------------------------- */
static void *psram(size_t n) { return heap_caps_aligned_calloc(ALIGN, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

static bool allocate(void) {
    static bool done;
    if (done) return true;
    if (!q_empty && !(q_empty = xQueueCreate(FIELDS, sizeof(drawn_t)))) return false;
    if (!q_drawn && !(q_drawn = xQueueCreate(FIELDS, sizeof(drawn_t)))) return false;
    if (!ring && !(ring = psram(RING * sizeof(packet_t)))) return false;
    if (!jpeg && !(jpeg = psram(JPEG_SIZE))) return false;
    if (!video && !(video = heap_caps_calloc(1, video_size(), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) return false;
    while (uxQueueMessagesWaiting(q_empty) < FIELDS) {
        const drawn_t d = { .image = psram(FIELD_BYTES) };
        if (!d.image) return false;
        xQueueSend(q_empty, &d, 0);
    }
    if (!jpeg_enc_engine()) return false;
    /* below the bridge (4), which only copies packets here, and the sender, which mostly waits */
    if (!decoder && xTaskCreatePinnedToCore(decoder_task, "decoder", 6144, NULL, 3, &decoder, 1) != pdPASS) return false;
    return done = xTaskCreatePinnedToCore(sender_task, "sender", 6144, NULL, 4, NULL, 1) == pdPASS;
}

bool raw_video_start(const raw_video_cfg_t *c, raw_video_send_t send) {
    if (!allocate()) return false;
    cfg = *c; send_fn = send;
    return true;
}

bool raw_video_bars(video_order_t order, raw_video_send_t send) {
    drawn_t d;
    if (!allocate() || !xQueueReceive(q_empty, &d, pdMS_TO_TICKS(500))) return false;
    const picture_header_t f = { .rows = 240, .px = VIDEO_PX, .quality = 90, .state = STATE_COLOUR };
    char h[BR_HDR_MAX];
    video_bars(d.image, f.rows, order);
    const size_t n = jpeg_enc_colour(d.image, VIDEO_PX, f.rows, f.quality, jpeg, JPEG_SIZE);
    if (n) (void)send((const uint8_t *)h, (size_t)picture_header(h, &f, esp_rom_crc32_le(0, jpeg, (uint32_t)n), (uint32_t)n), jpeg, n);
    xQueueSend(q_empty, &d, 0);
    return n;
}

int raw_video_stats(char *s, size_t size) {
    const video_stats_t v = video ? video_stats(video) : (video_stats_t){0};
    const int64_t us = st.t1 - st.t0;
    return snprintf(s, size, "P4RAW packets %" PRIu32 " lost %" PRIu32 " full %" PRIu32 " backlog_max %" PRIu32 " decoder_busy %u lines %" PRIu32 " synced %" PRIu32
                    " drawn %" PRIu32 " fields %" PRIu32 " passed %" PRIu32 " sent %" PRIu32 " failed %" PRIu32 " relocks %" PRIu32 " colour %d quality %u jpeg_max_us %" PRIu32 "\n",
                    st.packets, st.lost, st.full, st.backlog_max, us > 0 ? (unsigned)(100 * st.busy_us / us) : 0, v.lines, v.synced, v.drawn, v.fields, v.passed, st.sent,
                    st.failed, v.relocks, v.colour, quality, jpeg_enc_max_us());
}
