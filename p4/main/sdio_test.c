/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * SDIO speed test, ESP32-P4 side (Wireless-Tag WTDKP4C5-S1): resets the C5, reads everything it queues with ESSL and
 * checks sequence numbers and CRCs (link_check.c).  Prints one line per second while data arrives:
 *   SDIO t_ms MBps frames lines lost crc resync ioerr khz phase
 * Commands on UART0 (115200) or USB Serial/JTAG: CLK <khz> [<phase 0..3>] | ZERO | STAT? | RESETPIN <13|54>
 * CLK resets the C5 and opens the link again: whatever was set up on the C5 is gone. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "c5_link.h"
#include "link_check.h"

#define RD_SIZE 32768u
#define RD_BUFS 4u

typedef struct { uint8_t *buf; size_t n; } piece_t;

static QueueHandle_t q_free, q_full, q_cfg;
static SemaphoreHandle_t check_lock;
/* under check_lock: */
static lc_t check;
static int64_t t_first, t_last;       /* first and last piece since ZERO */
/* one writer, the reader task: */
static volatile unsigned io_err, buf_wait;

static void link_open(const c5_link_cfg_t *cfg) {
    const esp_err_t e = c5_link_open(cfg, true);
    if (e) printf("LINK down 0x%x %s\n", (unsigned)e, esp_err_to_name(e));
    else printf("LINK up khz %d phase %u\n", c5_link_khz(), c5_link_phase());
}

/* ---- tasks -------------------------------------------------------------- */
/* Core 0: reads whatever the C5 has queued */
static void reader_task(void *arg) {
    (void)arg;
    piece_t p = {0};
    c5_link_cfg_t cfg;
    for (;;) {
        if (xQueueReceive(q_cfg, &cfg, c5_link_khz() ? 0 : pdMS_TO_TICKS(100))) link_open(&cfg);
        if (!c5_link_khz()) continue;
        if (!p.buf && !xQueueReceive(q_free, &p, 0)) { buf_wait++; xQueueReceive(q_free, &p, portMAX_DELAY); }
        const esp_err_t e = c5_link_read(p.buf, RD_SIZE, &p.n);
        if (e == ESP_ERR_NOT_FOUND) continue;
        if (e != ESP_OK) { io_err++; vTaskDelay(1); continue; }
        xQueueSend(q_full, &p, portMAX_DELAY);
        p.buf = NULL;
    }
}

/* Core 1: checks what has been read */
static void check_task(void *arg) {
    (void)arg;
    piece_t p;
    for (;;) {
        xQueueReceive(q_full, &p, portMAX_DELAY);
        xSemaphoreTake(check_lock, portMAX_DELAY);
        t_last = esp_timer_get_time();
        if (!t_first) t_first = t_last;
        lc_feed(&check, p.buf, p.n);
        xSemaphoreGive(check_lock);
        xQueueSend(q_free, &p, portMAX_DELAY);
    }
}

static lc_stats_t snapshot(int64_t *us) {
    xSemaphoreTake(check_lock, portMAX_DELAY);
    const lc_stats_t s = check.st;
    if (us) *us = t_last - t_first;
    xSemaphoreGive(check_lock);
    return s;
}

/* Core 1, below the check: one line per second with data */
static void print_task(void *arg) {
    (void)arg;
    TickType_t wake = xTaskGetTickCount();
    lc_stats_t a = {0}; int64_t ta = esp_timer_get_time();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
        const int64_t tb = esp_timer_get_time();
        const lc_stats_t b = snapshot(NULL);
        if (b.bytes > a.bytes)
            printf("SDIO t_ms %" PRId64 " MBps %.3f frames %" PRIu32 " lines %" PRIu32 " lost %" PRIu32 " crc %" PRIu32 " resync %" PRIu32 " ioerr %u khz %d phase %u\n",
                   tb / 1000, (double)(b.bytes - a.bytes) / (double)(tb - ta), b.frames - a.frames, b.lines - a.lines, b.lost - a.lost, b.crc_err - a.crc_err,
                   b.resync - a.resync, io_err, c5_link_khz(), c5_link_phase());
        a = b; ta = tb;
    }
}

static void zero(void) {
    xSemaphoreTake(check_lock, portMAX_DELAY);
    lc_init(&check, esp_rom_crc32_le);
    t_first = t_last = 0;
    io_err = buf_wait = 0;
    xSemaphoreGive(check_lock);
}

/* ---- commands ----------------------------------------------------------- */
static void command(const char *line) {
    c5_link_cfg_t cfg = { .phase = C5_LINK_FAST_PHASE };
    int gpio; char x;
    const int m = sscanf(line, "CLK %u %u %c", &cfg.khz, &cfg.phase, &x);
    if ((m == 1 || m == 2) && cfg.khz >= 400 && cfg.khz <= 50000 && cfg.phase <= 3) {
        if (m == 1 && cfg.khz <= 20000) cfg.phase = 0;
        xQueueOverwrite(q_cfg, &cfg);
        printf("OK CLK\n");
    } else if (!strcmp(line, "ZERO")) {
        zero();
        printf("OK ZERO\n");
    } else if (!strcmp(line, "STAT?")) {
        int64_t us;
        const lc_stats_t s = snapshot(&us);
        printf("STAT bytes %" PRIu64 " us %" PRId64 " frames %" PRIu32 " lines %" PRIu32 " lost %" PRIu32 " crc %" PRIu32 " resync %" PRIu32 " skipped %" PRIu64 " ioerr %u bufwait %u khz %d phase %u\n",
               s.bytes, us, s.frames, s.lines, s.lost, s.crc_err, s.resync, s.skipped, io_err, buf_wait, c5_link_khz(), c5_link_phase());
    } else if (sscanf(line, "RESETPIN %d %c", &gpio, &x) == 1 && (gpio == 13 || gpio == 54)) {
        c5_link_set_reset_pin(gpio);
        printf("OK RESETPIN\n");
    } else if (*line) {
        printf("ERR command\n");
    }
}

/* Core 1: core 0 belongs to the reader, which never sleeps.  Commands from UART0 and from the USB Serial/JTAG (USB-C
 * J1 on board version 1V3), whose output is ESP-IDF's secondary console. */
typedef struct { char line[64]; unsigned n; } line_t;

static void line_add(line_t *l, const uint8_t *p, int n) {
    for (; n > 0; n--, p++) {
        if (*p == '\r') continue;
        if (*p != '\n') { if (l->n < sizeof(l->line) - 1) l->line[l->n++] = (char)*p; continue; }
        l->line[l->n] = 0; l->n = 0;
        command(l->line);
    }
}

static void console_task(void *arg) {
    (void)arg;
    static line_t uart, usb;
    uint8_t b[64];
    for (;;) {
        line_add(&uart, b, uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, b, sizeof(b), pdMS_TO_TICKS(10)));
        line_add(&usb, b, usb_serial_jtag_ll_read_rxfifo(b, sizeof(b)));
    }
}

void app_main(void) {
    esp_log_level_set("*", ESP_LOG_NONE);        /* errors are counted, not logged: the console is slow */
    ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 512, 0, 0, NULL, 0));
    setvbuf(stdout, NULL, _IOLBF, 512);

    check_lock = xSemaphoreCreateMutex();
    q_free = xQueueCreate(RD_BUFS, sizeof(piece_t));
    q_full = xQueueCreate(RD_BUFS, sizeof(piece_t));
    q_cfg = xQueueCreate(1, sizeof(c5_link_cfg_t));
    for (unsigned k = 0; k < RD_BUFS; k++) {
        const piece_t p = { .buf = heap_caps_aligned_alloc(128, RD_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) };
        if (!p.buf) { printf("ERR memory\n"); return; }
        xQueueSend(q_free, &p, 0);
    }
    zero();
    printf("P4 SDIO test, reset gpio %d\n", c5_link_reset_pin());
    const c5_link_cfg_t cfg = { .khz = 20000 };
    xQueueSend(q_cfg, &cfg, 0);
    xTaskCreatePinnedToCore(check_task, "check", 4096, NULL, 6, NULL, 1);
    xTaskCreatePinnedToCore(print_task, "print", 4096, NULL, 3, NULL, 1);
    xTaskCreatePinnedToCore(console_task, "console", 4096, NULL, 4, NULL, 1);
    xTaskCreatePinnedToCore(reader_task, "reader", 6144, NULL, 6, NULL, 0);

}
