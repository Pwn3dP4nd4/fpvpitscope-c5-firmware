/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * USB bridge of the Wireless-Tag WTDKP4C5-S1: the host talks to the ESP32-C5 as if its USB were that of the C5
 * (usb_port.c, c5_link.c).  bridge.c says what is not passed unchanged.  Commands of the bridge itself:
 *   P4?               version, USB port in use, state of the link and counters
 *   P4USB <seconds> [direct]   test blocks (sdio_test_proto.h) as fast as the USB takes them; any byte stops it.
 *                     direct: past the driver of the USB Serial/JTAG, to compare
 *   P4JPEG <kB/s>     the lines of the C5 (VFMZ 0) leave as JPEG fields of that many bytes a second (picture.h); 0: as lines
 *   P4RAW <kB/s> <quality> [<yuv>]   what VFMRAW brings from the C5 is decoded here and leaves as JPEG fields in colour,
 *                     544 px (raw_video.h), of that many bytes a second but never below that quality: fields are
 *                     skipped first.  yuv: places of Y, U and V in the picture the encoder takes, 013 if not given; 0 0: off
 *   P4H264 <kB/s> <QP> <yuv>   the same in H.264, two streams (h264_enc.h), never above that QP (1 to 51)
 *   P4BARS <yuv> [h264]   one such field with known colours, to find out that order
 *   P4RAW?            counters of the last VFMRAW
 *   P4VEC             draws rows known to the tests on the host: their CRC-32, and the cycles of each part
 *   P4RESET           resets the C5 and opens the link again
 * UART0 (115200) only shows a log. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "bridge.h"
#include "c5_link.h"
#include "jpeg_enc.h"
#include "picture.h"
#include "raw_video.h"
#include "sdio_test_proto.h"
#include "usb_port.h"

#define BRIDGE_VERSION "0.8.1"
#define LINK_KHZ 40000u          /* measured without errors; the video needs 4.2 MB/s and this gives 11.9 */
#define RD_SIZE 16384u
#define RD_BUFS 4u
#define TO_C5_SIZE 2048u
#define ERRORS_MAX 100u          /* failed reads in a row, 1 ms each: the C5 has restarted */
#define NAP_US 100               /* while drawing.  The C5 shows its next buffers only when the last ones have been read: with 1 ms of
                                    pause its buffers (16, 3.2 ms) did not last and 8 % of the packets were lost */
#define QUIET_US 1000000         /* after this long without data the C5 is asked every tick, not all the time */

typedef struct { uint8_t *buf; size_t n; } piece_t;

static QueueHandle_t q_free, q_full;
static StreamBufferHandle_t to_c5;            /* bridge task -> link task */
static SemaphoreHandle_t usb_lock;            /* the sender of raw_video.c writes whole frames between the lines of the C5 */
static bool usb_held;                         /* by the bridge task */
static volatile bool stop_c5;                 /* from the sender: nobody reads */
static volatile bool drawing;                 /* P4RAW: the core of the link is also needed to draw */
static volatile bool reopen;                  /* P4RESET */
static volatile unsigned io_err, opened;      /* one writer: the link task */
static br_c5_t from_c5;
static br_host_t from_host;
static picture_t picture;
static char command[BR_LINE_MAX];             /* waiting for the end of the frame that is passing */

/* ---- link task, core 0 --------------------------------------------------- */
static TaskHandle_t link_handle;
static esp_timer_handle_t nap_timer;
static void nap_over(void *arg) { (void)arg; xTaskNotifyGive(link_handle); }
/* Less than a tick, for the painter of this core */
static void nap(void) {
    if (esp_timer_start_once(nap_timer, NAP_US) == ESP_OK) ulTaskNotifyTake(pdTRUE, 2);
}
static void link_up(bool reset) {
    static const c5_link_cfg_t cfg = { .khz = LINK_KHZ, .phase = C5_LINK_FAST_PHASE };
    esp_err_t e;
    while ((e = c5_link_open(&cfg, reset))) {
        printf("LINK down 0x%x %s\n", (unsigned)e, esp_err_to_name(e));
        reset = reopen; reopen = false;
    }
    opened++;
    printf("LINK up khz %d phase %u\n", c5_link_khz(), c5_link_phase());
}

static bool send_to_c5(void) {
    static DMA_ATTR __attribute__((aligned(128))) uint8_t b[C5_LINK_RX_BUF];
    const size_t n = xStreamBufferReceive(to_c5, b, sizeof(b), 0);
    if (n && c5_link_send(b, n, 100) != ESP_OK) io_err++;
    return n;
}

static void link_task(void *arg) {
    (void)arg;
    piece_t p = {0};
    unsigned errors = 0;
    int64_t busy = 0;
    const esp_timer_create_args_t t = { .callback = nap_over, .name = "nap" };
    link_handle = xTaskGetCurrentTaskHandle();
    ESP_ERROR_CHECK(esp_timer_create(&t, &nap_timer));
    link_up(true);
    for (;;) {
        if (reopen || errors >= ERRORS_MAX) { const bool reset = reopen; reopen = false; link_up(reset); errors = 0; }
        const int64_t now = esp_timer_get_time();
        if (send_to_c5()) busy = now;
        if (!p.buf) xQueueReceive(q_free, &p, portMAX_DELAY);     /* the host does not read: the C5 has to wait */
        const esp_err_t e = c5_link_read(p.buf, RD_SIZE, &p.n);
        if (e == ESP_ERR_NOT_FOUND) { errors = 0; if (now - busy > QUIET_US) vTaskDelay(1); else if (drawing) nap(); continue; }
        if (e != ESP_OK) { io_err++; errors++; vTaskDelay(1); continue; }
        errors = 0; busy = now;
        xQueueSend(q_full, &p, portMAX_DELAY);
        p.buf = NULL;
    }
}

/* ---- bridge task, core 1 ------------------------------------------------- */
static void out_c5(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    (void)xStreamBufferSend(to_c5, p, n, pdMS_TO_TICKS(100));      /* full only without a link */
}
/* Nobody reads at the other end: the C5 stops, as it does when its own USB takes no more */
static void send_stop(void) { out_c5(NULL, (const uint8_t *)"\nSTOP\n", 6); }
static void hold_usb(bool on) {
    if (on == usb_held) return;
    if (on) xSemaphoreTake(usb_lock, portMAX_DELAY); else xSemaphoreGive(usb_lock);
    usb_held = on;
}
static void out_usb(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    hold_usb(true);                                    /* until the line or frame has gone: feed_c5 */
    if (usb_port_write(p, n) == USB_PORT_STUCK) send_stop();
}
static void feed_c5(const piece_t *p) {
    br_c5_feed(&from_c5, p->buf, p->n);
    if (from_c5.state != BR_TEXT && from_c5.state != BR_BINARY) hold_usb(false);
}
/* From the sender task */
static bool out_frame(const uint8_t *h, size_t hn, const uint8_t *p, size_t n) {
    xSemaphoreTake(usb_lock, portMAX_DELAY);
    usb_port_result_t r = usb_port_write(h, hn);
    if (r == USB_PORT_SENT) r = usb_port_write(p, n);
    usb_port_flush();
    xSemaphoreGive(usb_lock);
    if (r == USB_PORT_STUCK) stop_c5 = true;
    return r == USB_PORT_SENT;
}
static bool to_picture(void *ctx, const br_lines_t *l) { (void)ctx; return picture_lines(&picture, l); }
static void keep_command(void *ctx, const char *line) { (void)ctx; snprintf(command, sizeof(command), "%s", line); }
static void say(const char *s) {
    const bool held = usb_held;
    hold_usb(true);
    (void)usb_port_write((const uint8_t *)s, strlen(s)); usb_port_flush();
    hold_usb(held);
}

static void usb_test(unsigned seconds, bool direct) {
    enum { BLOCKS = 4, SIZE = 4096 };                              /* header included */
    static uint8_t block[BLOCKS][SIZE] __attribute__((aligned(64)));
    uint32_t crc[BLOCKS], seq = 0, r = 0x2545f491u;
    for (unsigned j = 0; j < BLOCKS; j++) {
        for (unsigned k = SDT_HDR; k < SIZE; k++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; block[j][k] = (uint8_t)r; }
        crc[j] = esp_rom_crc32_le(0, block[j] + SDT_HDR, SIZE - SDT_HDR);
    }
    say("OK P4USB\n");
    usb_port_direct(direct);
    const int64_t t0 = esp_timer_get_time(), end = t0 + (int64_t)seconds * 1000000;
    const char *why = "limit"; uint8_t b[64];
    for (; esp_timer_get_time() < end; seq++) {
        const unsigned j = seq % BLOCKS;
        const sdt_hdr_t h = sdt_hdr(seq, SIZE - SDT_HDR, crc[j]);
        memcpy(block[j], &h, sizeof(h));
        if (usb_port_write(block[j], SIZE) != USB_PORT_SENT) { why = "stalled"; break; }
        if (usb_port_read(b, sizeof(b))) { why = "stop"; break; }
    }
    usb_port_direct(false);
    char s[96];
    snprintf(s, sizeof(s), "END P4USB blocks %" PRIu32 " size %u us %" PRId64 " %s\n", seq, (unsigned)SIZE, esp_timer_get_time() - t0, why);
    say(s);
}

static void jpeg_mode(unsigned kBps) {
    uint8_t *image;
    from_c5.lines = NULL;
    if (kBps) {
        if (!jpeg_enc_init(&image)) { say("ERR p4_memory\n"); return; }
        picture_init(&picture, image, jpeg_enc_run, esp_rom_crc32_le, out_usb, NULL);
        picture_start(&picture, kBps * 1000);
        (void)jpeg_enc_max_us();
        from_c5.lines = to_picture;
    }
    say("OK\n");
}

/* "013": one digit each */
static bool parse_order(const char *s, video_order_t *o) {
    if (strlen(s) != 3 || strspn(s, "0123") != 3 || s[0] > '1') return false;
    *o = (video_order_t){ (uint8_t)(s[0] - '0'), (uint8_t)(s[1] - '0'), (uint8_t)(s[2] - '0') };
    return (o->u & 1) != o->y && (o->v & 1) != o->y && o->u != o->v;
}

static void raw_mode(raw_video_cfg_t c, const char *order) {
    from_c5.phases = NULL; drawing = false;
    if (!parse_order(order, &c.order) || c.quality_min > 95) { say("ERR p4_command\n"); return; }
    if (c.kBps) {
        if (!raw_video_start(&c, out_frame)) { say("ERR p4_memory\n"); return; }
        from_c5.phases = raw_video_packet; drawing = true;
    } else raw_video_off();
    say("OK\n");
}

static void bars(const char *order, bool h264) {
    video_order_t o;
    if (!parse_order(order, &o)) say("ERR p4_command\n");
    else say(raw_video_bars(o, h264, out_frame) ? "\nOK\n" : "ERR p4_bars\n");
}

static void run_command(void) {
    unsigned n, q; char x, how[8], as[8], s[1024];
    if (!strcmp(command, "P4?")) {
        snprintf(s, sizeof(s), "P4 " BRIDGE_VERSION " usb %s caps P4JPEG P4RAW P4H264 link_khz %d opened %u ioerr %u frames %" PRIu32 " bad %" PRIu32 " dropped %" PRIu64
                 " jpeg_failed %" PRIu32 " jpeg_quality %u jpeg_max_us %" PRIu32 "\n",
                 usb_port_name(), c5_link_khz(), opened, io_err, from_c5.frames, from_c5.bad, usb_port_dropped(),
                 picture.failed, picture.quality, jpeg_enc_max_us());
        say(s);
    } else if (sscanf(command, "P4USB %u %c", &n, &x) == 1 && n && n <= 60) usb_test(n, false);
    else if (sscanf(command, "P4USB %u %7s %c", &n, how, &x) == 2 && n && n <= 60 && !strcmp(how, "direct")) usb_test(n, true);
    else if (sscanf(command, "P4JPEG %u %c", &n, &x) == 1 && n <= 20000) jpeg_mode(n);
    else if (!strcmp(command, "P4RAW?")) { (void)raw_video_stats(s, sizeof(s)); say(s); }
    else if (sscanf(command, "P4RAW %u %u %c", &n, &q, &x) == 2 && n <= 20000) raw_mode((raw_video_cfg_t){ .kBps = n, .quality_min = q }, "013");
    else if (sscanf(command, "P4RAW %u %u %7s %c", &n, &q, how, &x) == 3 && n <= 20000) raw_mode((raw_video_cfg_t){ .kBps = n, .quality_min = q }, how);
    else if (sscanf(command, "P4H264 %u %u %7s %c", &n, &q, how, &x) == 3 && n && n <= 20000 && q && q <= 51) raw_mode((raw_video_cfg_t){ .kBps = n, .qp_max = q }, how);
    else if (sscanf(command, "P4BARS %7s %c", how, &x) == 1) bars(how, false);
    else if (sscanf(command, "P4BARS %7s %7s %c", how, as, &x) == 2 && !strcmp(as, "h264")) bars(how, true);
    else if (!strcmp(command, "P4VEC")) say(raw_video_draw_test(s, sizeof(s)) ? s : "ERR p4_memory\n");
    else if (!strcmp(command, "P4RESET")) { reopen = true; say("OK\n"); }
    else say("ERR p4_command\n");
    command[0] = 0;
}

static void bridge_task(void *arg) {
    (void)arg;
    piece_t p; uint8_t b[256];
    int64_t last = 0;
    for (;;) {
        const size_t n = usb_port_read(b, sizeof(b));
        if (n) br_host_feed(&from_host, b, n);
        if (xQueueReceive(q_full, &p, n ? 0 : 1)) {
            feed_c5(&p);
            usb_port_flush();
            last = esp_timer_get_time();
            xQueueSend(q_free, &p, portMAX_DELAY);
        } else if (esp_timer_get_time() - last > BR_IDLE_MS * 1000) {
            br_c5_idle(&from_c5);
            hold_usb(false);
            usb_port_flush();
            last = esp_timer_get_time();
        }
        if (stop_c5) { stop_c5 = false; send_stop(); }
        /* after other commands of the C5 the parser may be inside a line that never ends: a pause is enough then */
        if (command[0] && (br_c5_between(&from_c5) || esp_timer_get_time() - last > BR_IDLE_MS * 500)) run_command();
    }
}

void app_main(void) {
    esp_log_level_set("*", ESP_LOG_WARN);
    q_free = xQueueCreate(RD_BUFS, sizeof(piece_t));
    q_full = xQueueCreate(RD_BUFS, sizeof(piece_t));
    usb_lock = xSemaphoreCreateMutex();
    to_c5 = xStreamBufferCreate(TO_C5_SIZE, 1);
    for (unsigned k = 0; k < RD_BUFS; k++) {
        const piece_t p = { .buf = heap_caps_aligned_alloc(128, RD_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) };
        if (!p.buf) { printf("ERR memory\n"); return; }
        xQueueSend(q_free, &p, 0);
    }
    br_c5_init(&from_c5, esp_rom_crc32_le, out_usb, NULL);
    br_host_init(&from_host, out_c5, keep_command, NULL);
    printf("P4 USB bridge " BRIDGE_VERSION "\n");
    usb_port_init();
    xTaskCreatePinnedToCore(bridge_task, "bridge", 6144, NULL, 4, NULL, 1);     /* below the TinyUSB task (5) */
    xTaskCreatePinnedToCore(link_task, "link", 6144, NULL, 6, NULL, 0);
}
