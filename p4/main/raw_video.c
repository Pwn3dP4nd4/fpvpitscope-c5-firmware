/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "raw_video.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_async_memcpy.h"
#include "esp_cache.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "draw_pool.h"
#include "h264_enc.h"
#include "jpeg_enc.h"
#include "picture.h"

/* The PSRAM only has whole pictures, that the DMA writes and the JPEG encoder reads: measured, a core that touches it waits
 * some 600 cycles for each 64 bytes, and that was most of the time of the bridge, the decoder and the painter */
#define RING 40u                  /* packets: 8 ms of video, 82 kB */
#define STRIPS 6u                 /* being drawn and copied: 3 ms, 52 kB */
#define FIELDS 6u                 /* being drawn, waiting and being sent: three frames */
#define FIELD_BYTES (VIDEO_LINE_BYTES * VIDEO_ROWS_MAX)
#define CODED_SIZE (96u * 1024)   /* the most that the host takes */
#define ROOM (H264_ENC_ROOM > CODED_SIZE ? H264_ENC_ROOM : CODED_SIZE)
#define ALIGN 128u
#define STATE_COLOUR 8u
#define STATE_KEY 16u
#define PACE_FRAMES 16u           /* H.264: to know how many come in a second */

typedef struct { bool first; uint32_t index, count; uint8_t codes[PHASE_CODES]; } packet_t;
typedef struct { video_page_t *page; uint32_t seq; } drawn_t;

static packet_t *ring;
static _Atomic uint32_t ring_in, ring_out;        /* free-running; one writer each */
static TaskHandle_t decoder;
static QueueHandle_t q_empty, q_drawn, q_strips;
static async_memcpy_handle_t dma;
static video_t *video;
static uint8_t *coded;             /* JPEG or H.264 */
static SemaphoreHandle_t h264_lock;               /* the sender, or raw_video_bars */
static raw_video_cfg_t cfg;
static raw_video_send_t send_fn;
static draw_pool_t *pool;
static TaskHandle_t painter; static _Atomic bool painter_asleep;            /* on core 0; the decoder draws on core 1 */
static bool frame_on;
static uint32_t field_seq;
static volatile unsigned quality;
/* of the last run */
static struct { uint32_t packets, lost, full, backlog_max, sent, failed, waits, by_hand, big; int64_t t0, t1, busy_us, drew_us[2]; uint32_t parts[2]; } st;
static uint32_t least[4];         /* cycles of each work without interruptions: LEAST_* */
enum { LEAST_FEED, LEAST_LUMA = DRAW_LUMA, LEAST_COLOUR = DRAW_COLOUR };
static uint32_t next_seq; static bool restart;    /* a new run whose first packet has not entered the ring */

/* ---- time of each task --------------------------------------------------- */
static const char *const task_name[] = { "link", "bridge", "decoder", "sender", "painter" };
#define TASKS (sizeof(task_name) / sizeof(task_name[0]))
static uint32_t task_t0[TASKS];            /* us; the counter may wrap */
static uint32_t task_time(unsigned k) {
    const TaskHandle_t t = xTaskGetHandle(task_name[k]);
    TaskStatus_t i = {0};
    if (t) vTaskGetInfo(t, &i, pdFALSE, eRunning);         /* a state given: it does not look for it */
    return (uint32_t)i.ulRunTimeCounter;
}

/* ---- packets, from the bridge task --------------------------------------- */
void raw_video_packet(void *ctx, const phase_hdr_t *h, const uint8_t *codes) {
    (void)ctx;
    const int64_t now = esp_timer_get_time();
    if (h->seq < next_seq || !next_seq) {
        memset(&st, 0, sizeof(st));
        st.t0 = now; next_seq = 0; restart = true;
        for (unsigned k = 0; k < TASKS; k++) task_t0[k] = task_time(k);
    }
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
static void keep_least(unsigned what, uint32_t cycles) { if (!least[what] || cycles < least[what]) least[what] = cycles; }

/* Two fields or none, so that the host can put them together */
static video_page_t *begin_field(void *ctx, const video_field_t *f) {
    (void)ctx;
    if (!f->second) frame_on = uxQueueMessagesWaiting(q_empty) >= 2 && ring_in - ring_out < RING / 2;
    drawn_t d;
    return frame_on && xQueueReceive(q_empty, &d, 0) == pdTRUE ? d.page : NULL;
}
static const video_out_t to_painters;
/* As long as there are fields and strips, the queues have room.  From a task or from the interrupt of the DMA */
static bool give(QueueHandle_t q, const void *item) {
    BaseType_t woken = pdFALSE;
    if (xPortInIsrContext()) xQueueSendFromISR(q, item, &woken); else xQueueSend(q, item, 0);
    return woken;
}
static bool switch_task;                              /* of the interrupt */
static void end_field(void *ctx, video_page_t *page) {
    (void)ctx;
    const drawn_t d = { .page = page, .seq = page->broken ? 0 : field_seq++ };
    if (give(page->broken ? q_empty : q_drawn, &d)) switch_task = true;
}
static bool copied(async_memcpy_handle_t h, async_memcpy_event_t *e, void *arg) {
    (void)h; (void)e;
    video_strip_t *s = arg;
    video_page_t *page = s->page;                     /* the strip may be taken again right after */
    switch_task = give(q_strips, &s);
    video_page_done(page, &to_painters);
    return switch_task;
}
static void copy_strip(void *ctx, video_strip_t *s) {
    (void)ctx;
    uint8_t *to = s->page->image + s->first * VIDEO_LINE_BYTES;
    if (esp_async_memcpy(dma, to, s->image, VIDEO_STRIP_BYTES, copied, s) == ESP_OK) return;
    st.by_hand++;
    memcpy(to, s->image, VIDEO_STRIP_BYTES);
    (void)esp_cache_msync(to, VIDEO_STRIP_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    (void)copied(dma, NULL, s);
}
/* One part of a line, by the task of that core */
static bool draw(unsigned core) {
    const int64_t t0 = esp_timer_get_time();
    const uint32_t c0 = esp_cpu_get_cycle_count();
    const draw_part_t part = draw_pool_work(pool);
    if (part == DRAW_NOTHING) return false;
    keep_least(part, esp_cpu_get_cycle_count() - c0);
    st.drew_us[core] += esp_timer_get_time() - t0;
    st.parts[core]++;
    return true;
}
/* The pool is full: this core draws as well.  With nothing to take, the other core is ending the line that is missing */
static video_strip_t *wait_strip(void *ctx) {
    (void)ctx;
    video_strip_t *s;
    while (xQueueReceive(q_strips, &s, 0) != pdTRUE) if (!draw(1)) st.waits++;
    return s;
}
static video_line_t *wait_slot(void *ctx) {
    (void)ctx;
    video_line_t *l;
    while (!(l = draw_pool_slot(pool))) if (!draw(1)) st.waits++;
    return l;
}
static void put_line(void *ctx) {
    (void)ctx;
    draw_pool_put(pool);
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_exchange(&painter_asleep, false)) xTaskNotifyGive(painter);
}
static const video_out_t to_painters = { .begin = begin_field, .strip = wait_strip, .copy = copy_strip, .end = end_field, .slot = wait_slot, .put = put_line };

static void start_decoder(void) {
    video_stop(video);                                /* the run before ended in the middle of a field */
    frame_on = false; field_seq = 0;
    memset(least, 0, sizeof(least));
    video_init(video, &to_painters, cfg.order);
}

static void decoder_task(void *arg) {
    (void)arg;
    for (;;) {
        const uint32_t out = atomic_load_explicit(&ring_out, memory_order_relaxed);
        if (out == atomic_load_explicit(&ring_in, memory_order_acquire)) {
            if (!draw(1)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);      /* what is left, the other core has it in hand */
            continue;
        }
        const packet_t *p = &ring[out % RING];
        const int64_t t0 = esp_timer_get_time();
        if (p->first) start_decoder();
        const uint32_t c0 = esp_cpu_get_cycle_count();
        video_feed(video, p->codes, p->count, p->index);
        keep_least(LEAST_FEED, esp_cpu_get_cycle_count() - c0);
        st.busy_us += esp_timer_get_time() - t0;
        atomic_store_explicit(&ring_out, out + 1, memory_order_release);
    }
}

/* ---- painter task, core 0 ------------------------------------------------ */
static void painter_task(void *arg) {
    (void)arg;
    for (;;) {
        if (draw(0)) atomic_store(&painter_asleep, false);
        else if (!atomic_exchange(&painter_asleep, true)) atomic_thread_fence(memory_order_seq_cst);      /* and looks once more */
        else ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

/* ---- sender task --------------------------------------------------------- */
static bool send_coded(const drawn_t *d, unsigned coded_as, unsigned state, size_t n) {
    const video_field_t *w = &d->page->f;
    char h[BR_HDR_MAX];
    const picture_header_t f = { .seq = d->seq, .t_us = w->t_us, .rows = w->rows, .px = VIDEO_PX, .missing = w->missing, .quality = coded_as, .field = w->field,
                                 .state = w->second * 2u + w->ntsc * 4u + STATE_COLOUR + state, .tip = w->tip_khz, .blank = w->blank_khz, .h264 = cfg.qp_max };
    const int k = picture_header(h, &f, esp_rom_crc32_le(0, coded, (uint32_t)n), (uint32_t)n);
    if (!send_fn((const uint8_t *)h, (size_t)k, coded, n)) return false;
    st.sent++;
    return true;
}

static void send_h264(const drawn_t *d) {
    static unsigned rows, frames; static int64_t since;
    static bool again;                                /* the host did not get a field: the next ones would be of no use to it */
    const video_field_t *w = &d->page->f;
    if (!d->seq || again || !h264_enc_is_open() || w->rows != rows) {
        if (w->second) return;                        /* it starts with the first of a frame */
        const h264_enc_cfg_t c = { .px = VIDEO_PX, .rows = w->rows, .kBps = cfg.kBps, .qp_max = cfg.qp_max };
        rows = w->rows; frames = 0; since = w->t_us;
        again = !h264_enc_open(&c);
        if (again) { st.failed++; return; }
    }
    if (!w->second && ++frames > PACE_FRAMES) {
        const int64_t us = w->t_us - since;
        if (us > 0) h264_enc_fps((unsigned)((PACE_FRAMES * 1000000ll + us / 2) / us));
        frames = 1; since = w->t_us;
    }
    bool key = false; unsigned qp = 0;
    const size_t n = h264_enc_field(w->second, d->page->image, coded, ROOM, &key, &qp);
    if (!n) st.failed++;
    if (n > CODED_SIZE) st.big++;
    again = !n || n > CODED_SIZE || !send_coded(d, qp, key * STATE_KEY, n);
}

static void send_jpeg(const drawn_t *d) {
    const video_field_t *w = &d->page->f;
    const uint32_t target = cfg.kBps * 1000 / (w->ntsc ? 60 : 50);
    if (!d->seq || quality < cfg.quality_min) quality = PICTURE_QUALITY_START > cfg.quality_min ? PICTURE_QUALITY_START : cfg.quality_min;
    const unsigned q = quality;
    const size_t n = jpeg_enc_colour(d->page->image, VIDEO_PX, w->rows, q, coded, CODED_SIZE);
    const unsigned next = picture_quality(q, n ? (uint32_t)n : 2 * target, target);
    quality = next < cfg.quality_min ? cfg.quality_min : next;
    if (n) (void)send_coded(d, q, 0, n); else st.failed++;
}

static void sender_task(void *arg) {
    (void)arg;
    drawn_t d;
    for (;;) {
        xQueueReceive(q_drawn, &d, portMAX_DELAY);
        xSemaphoreTake(h264_lock, portMAX_DELAY);
        if (!d.page || !cfg.qp_max) h264_enc_close();
        xSemaphoreGive(h264_lock);
        if (!d.page) continue;                        /* raw_video_off */
        /* it reads the picture when a strip is missing: from what the DMA wrote, not from what the cache had */
        (void)esp_cache_msync(d.page->image, FIELD_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
        video_page_finish(d.page);
        if (cfg.qp_max) {
            xSemaphoreTake(h264_lock, portMAX_DELAY);
            send_h264(&d);
            xSemaphoreGive(h264_lock);
        } else send_jpeg(&d);
        xQueueSend(q_empty, &d, portMAX_DELAY);
    }
}

/* ---- set up -------------------------------------------------------------- */
static void *psram(size_t n) { return heap_caps_aligned_calloc(ALIGN, 1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static void *internal(size_t n) { return heap_caps_aligned_calloc(ALIGN, 1, n, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT); }

static bool allocate_strips(void) {
    if (!q_strips && !(q_strips = xQueueCreate(STRIPS, sizeof(video_strip_t *)))) return false;
    while (uxQueueMessagesWaiting(q_strips) < STRIPS) {
        video_strip_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!s) return false;
        if (!(s->image = internal(VIDEO_STRIP_BYTES))) { heap_caps_free(s); return false; }
        xQueueSend(q_strips, &s, 0);
    }
    async_memcpy_config_t c = ASYNC_MEMCPY_DEFAULT_CONFIG();
    c.backlog = STRIPS + 1;      /* a strip is free a little before its transfer is */
    c.dma_burst_size = 64;
    return dma || esp_async_memcpy_install_gdma_axi(&c, &dma) == ESP_OK;
}

static bool allocate(void) {
    static bool done;
    if (done) return true;
    if (!q_empty && !(q_empty = xQueueCreate(FIELDS, sizeof(drawn_t)))) return false;
    if (!q_drawn && !(q_drawn = xQueueCreate(FIELDS + 1, sizeof(drawn_t)))) return false;
    if (!ring && !(ring = internal(RING * sizeof(packet_t)))) return false;
    if (!h264_lock && !(h264_lock = xSemaphoreCreateMutex())) return false;
    if (!coded && !(coded = psram(ROOM))) return false;
    if (!video && !(video = heap_caps_aligned_calloc(16, 1, video_size(), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) return false;
    if (!pool) {
        if (!(pool = heap_caps_aligned_calloc(16, 1, sizeof(*pool), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) return false;
        draw_pool_init(pool, &to_painters);
    }
    while (uxQueueMessagesWaiting(q_empty) < FIELDS) {
        const drawn_t d = { .page = heap_caps_calloc(1, sizeof(video_page_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) };
        if (!d.page) return false;
        if (!(d.page->image = psram(FIELD_BYTES))) { heap_caps_free(d.page); return false; }
        /* its zeros must not leave the cache later, over what the DMA writes */
        (void)esp_cache_msync(d.page->image, FIELD_BYTES, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        xQueueSend(q_empty, &d, 0);
    }
    if (!allocate_strips() || !jpeg_enc_engine()) return false;
    /* below the bridge (4), which only copies packets here, and the sender, which mostly waits; the painter, below the link (6) */
    if (!painter && xTaskCreatePinnedToCore(painter_task, "painter", 6144, NULL, 2, &painter, 0) != pdPASS) return false;
    if (!decoder && xTaskCreatePinnedToCore(decoder_task, "decoder", 6144, NULL, 3, &decoder, 1) != pdPASS) return false;
    return done = xTaskCreatePinnedToCore(sender_task, "sender", 6144, NULL, 4, NULL, 1) == pdPASS;
}

bool raw_video_start(const raw_video_cfg_t *c, raw_video_send_t send) {
    if (!allocate()) return false;
    cfg = *c; send_fn = send;
    return true;
}

void raw_video_off(void) {
    const drawn_t d = { .page = NULL };
    if (q_drawn) xQueueSend(q_drawn, &d, pdMS_TO_TICKS(100));
}

static size_t code_bars(const uint8_t *image, unsigned rows, unsigned quality, bool h264) {
    if (!h264) return jpeg_enc_colour(image, VIDEO_PX, rows, quality, coded, CODED_SIZE);
    const h264_enc_cfg_t c = { .px = VIDEO_PX, .rows = rows, .kBps = 2000, .qp_max = 20 };
    bool key; unsigned qp;
    xSemaphoreTake(h264_lock, portMAX_DELAY);
    const size_t n = h264_enc_open(&c) ? h264_enc_field(false, image, coded, ROOM, &key, &qp) : 0;
    h264_enc_close();
    xSemaphoreGive(h264_lock);
    return n;
}

bool raw_video_bars(video_order_t order, bool h264, raw_video_send_t send) {
    drawn_t d;
    if (!allocate() || !xQueueReceive(q_empty, &d, pdMS_TO_TICKS(500))) return false;
    const picture_header_t f = { .rows = 240, .px = VIDEO_PX, .quality = 90, .state = STATE_COLOUR, .h264 = h264 };
    char h[BR_HDR_MAX];
    video_bars(d.page->image, f.rows, order);
    const size_t n = code_bars(d.page->image, f.rows, f.quality, h264);
    if (n) (void)send((const uint8_t *)h, (size_t)picture_header(h, &f, esp_rom_crc32_le(0, coded, (uint32_t)n), (uint32_t)n), coded, n);
    xQueueSend(q_empty, &d, 0);
    return n;
}

int raw_video_stats(char *s, size_t size) {
    const video_stats_t v = video ? video_stats(video) : (video_stats_t){0};
    const int64_t us = st.t1 - st.t0;
    int n = snprintf(s, size, "P4RAW packets %" PRIu32 " lost %" PRIu32 " full %" PRIu32 " backlog_max %" PRIu32 " decoder_busy %u lines %" PRIu32 " synced %" PRIu32
                    " drawn %" PRIu32 " fields %" PRIu32 " passed %" PRIu32 " sent %" PRIu32 " failed %" PRIu32 " relocks %" PRIu32 " colour %d quality %u jpeg_max_us %" PRIu32
                    " painter0 %u painter1 %u waits %" PRIu32 " packet_cycles %" PRIu32 " luma_cycles %" PRIu32 " colour_cycles %" PRIu32
                    " parts0 %" PRIu32 " parts1 %" PRIu32 " by_hand %" PRIu32 " memory %u h264_max_us %" PRIu32 " h264_big %" PRIu32 " h264_error %d",
                    st.packets, st.lost, st.full, st.backlog_max, us > 0 ? (unsigned)(100 * st.busy_us / us) : 0, v.lines, v.synced, v.drawn, v.fields, v.passed, st.sent,
                    st.failed, v.relocks, v.colour, quality, jpeg_enc_max_us(),
                    us > 0 ? (unsigned)(100 * st.drew_us[0] / us) : 0, us > 0 ? (unsigned)(100 * st.drew_us[1] / us) : 0, st.waits,
                    least[LEAST_FEED], least[LEAST_LUMA], least[LEAST_COLOUR], st.parts[0], st.parts[1], st.by_hand,
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA), h264_enc_max_us(), st.big, h264_enc_error());
    /* % of a core during the run, interruptions included */
    for (unsigned k = 0; k < TASKS; k++) n += snprintf(s + n, size - (size_t)n, " cpu_%s %u", task_name[k], us > 0 ? (unsigned)(100ull * (task_time(k) - task_t0[k]) / (uint64_t)us) : 0);
    return n + snprintf(s + n, size - (size_t)n, "\n");
}

static uint32_t cycles(void) { return esp_cpu_get_cycle_count(); }

bool raw_video_draw_test(char *s, size_t size) {
    video_draw_test_t *t = heap_caps_aligned_calloc(16, 1, sizeof(*t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!t) return false;
    video_draw_test(t, cycles);
    snprintf(s, size, "P4VEC crc %08" PRIx32 " luma_cycles %" PRIu32 " colour_cycles %" PRIu32 " end_cycles %" PRIu32 "\n",
             esp_rom_crc32_le(0, t->image, sizeof(t->image)), t->least[0], t->least[1], t->least[2]);
    heap_caps_free(t);
    return true;
}
