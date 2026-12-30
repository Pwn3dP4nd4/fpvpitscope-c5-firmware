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
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_serial_slave_link/essl_sdio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "sdmmc_cmd.h"
#include "link_check.h"

/* Inside the module, P4 pad -> C5 pad (datasheet of the WT01P4C5-S1) */
#define PIN_CLK 18    /* -> 9 */
#define PIN_CMD 19    /* -> 10 */
#define PIN_D0 14     /* -> 8 */
#define PIN_D1 15     /* -> 7 */
#define PIN_D2 16     /* -> 14 */
#define PIN_D3 17     /* -> 13 */

#define RD_SIZE 32768u
#define RD_BUFS 4u
#define C5_RX_BUF 512u        /* SDIO_LINK_RX_BUF of the C5 */
#define OPEN_TIMEOUT_US 8000000
#define DEFAULT_PHASE 2u      /* above 20 MHz: what ESP-IDF's own P4 + C5 SDIO test uses */

typedef struct { uint8_t *buf; size_t n; } piece_t;
typedef struct { unsigned khz, phase; } link_cfg_t;

static QueueHandle_t q_free, q_full, q_cfg;
static SemaphoreHandle_t check_lock;
/* under check_lock: */
static lc_t check;
static int64_t t_first, t_last;       /* first and last piece since ZERO */
/* one writer, the reader task: */
static volatile unsigned io_err, buf_wait, cur_phase;
static volatile int cur_khz;          /* real clock, 0: no link */
static volatile int reset_gpio = CONFIG_C5_RESET_GPIO;

/* ---- link --------------------------------------------------------------- */
static sdmmc_card_t card;
static essl_handle_t essl;

static void c5_reset(void) {
    const gpio_config_t c = { .pin_bit_mask = 1ull << reset_gpio, .mode = GPIO_MODE_OUTPUT_OD };   /* the board pulls it up */
    gpio_set_level(reset_gpio, 0);
    gpio_config(&c);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(reset_gpio, 1);
}

static void link_close(void) {
    cur_khz = 0;
    if (essl) { essl_sdio_deinit_dev(essl); essl = NULL; }
    heap_caps_free(card.host.dma_aligned_buffer);
    memset(&card, 0, sizeof(card));
    (void)sdmmc_host_deinit();
}

static esp_err_t link_try(const link_cfg_t *cfg) {
    esp_err_t e = sdmmc_host_init();
    if (e) return e;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = PIN_CLK; slot.cmd = PIN_CMD;
    slot.d0 = PIN_D0; slot.d1 = PIN_D1; slot.d2 = PIN_D2; slot.d3 = PIN_D3;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if ((e = sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slot))) return e;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.flags = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_ALLOC_ALIGNED_BUF | SDMMC_HOST_FLAG_DEINIT_ARG;
    host.max_freq_khz = cfg->khz > SDMMC_FREQ_DEFAULT ? SDMMC_FREQ_HIGHSPEED : SDMMC_FREQ_DEFAULT;
    host.input_delay_phase = (sdmmc_delay_phase_t)cfg->phase;
    if ((e = sdmmc_card_init(&host, &card))) return e;
    const essl_sdio_config_t ec = { .card = &card, .recv_buffer_size = C5_RX_BUF };
    if ((e = essl_sdio_init_dev(&essl, &ec)) || (e = essl_init(essl, 1000)) || (e = essl_reset_cnt(essl))) return e;
    /* 50 MHz is out of the reach of sdmmc_card_init (its 50000 means DDR50): same high-speed mode, faster clock */
    if (cfg->khz > SDMMC_FREQ_HIGHSPEED && ((e = sdmmc_host_set_card_clk(SDMMC_HOST_SLOT_1, cfg->khz)) ||
                                            (e = sdmmc_host_set_input_delay(SDMMC_HOST_SLOT_1, host.input_delay_phase)))) return e;
    int real = 0;
    e = sdmmc_host_get_real_freq(SDMMC_HOST_SLOT_1, &real);
    cur_phase = cfg->phase;
    cur_khz = real;
    return e;
}

static void link_open(const link_cfg_t *cfg) {
    const int64_t end = esp_timer_get_time() + OPEN_TIMEOUT_US;
    esp_err_t e;
    link_close();
    c5_reset();
    do {                                              /* until the C5 has started */
        vTaskDelay(pdMS_TO_TICKS(200));
        if (!(e = link_try(cfg))) break;
        link_close();
    } while (esp_timer_get_time() < end);
    if (e) printf("LINK down 0x%x %s\n", (unsigned)e, esp_err_to_name(e));
    else printf("LINK up khz %d phase %u\n", cur_khz, cur_phase);
}

/* ---- tasks -------------------------------------------------------------- */
/* Core 0: reads whatever the C5 has queued */
static void reader_task(void *arg) {
    (void)arg;
    piece_t p = {0};
    link_cfg_t cfg;
    for (;;) {
        if (xQueueReceive(q_cfg, &cfg, cur_khz ? 0 : pdMS_TO_TICKS(100))) link_open(&cfg);
        if (!cur_khz) continue;
        if (!p.buf && !xQueueReceive(q_free, &p, 0)) { buf_wait++; xQueueReceive(q_free, &p, portMAX_DELAY); }
        const esp_err_t e = essl_get_packet(essl, p.buf, RD_SIZE, &p.n, 0);
        if (e == ESP_ERR_NOT_FOUND) continue;
        if (e != ESP_OK && e != ESP_ERR_NOT_FINISHED) { io_err++; vTaskDelay(1); continue; }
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
                   b.resync - a.resync, io_err, cur_khz, cur_phase);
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
    link_cfg_t cfg = { .phase = DEFAULT_PHASE };
    int gpio; char x;
    const int m = sscanf(line, "CLK %u %u %c", &cfg.khz, &cfg.phase, &x);
    if ((m == 1 || m == 2) && cfg.khz >= 400 && cfg.khz <= 50000 && cfg.phase <= 3) {
        if (m == 1 && cfg.khz <= SDMMC_FREQ_DEFAULT) cfg.phase = 0;
        xQueueOverwrite(q_cfg, &cfg);
        printf("OK CLK\n");
    } else if (!strcmp(line, "ZERO")) {
        zero();
        printf("OK ZERO\n");
    } else if (!strcmp(line, "STAT?")) {
        int64_t us;
        const lc_stats_t s = snapshot(&us);
        printf("STAT bytes %" PRIu64 " us %" PRId64 " frames %" PRIu32 " lines %" PRIu32 " lost %" PRIu32 " crc %" PRIu32 " resync %" PRIu32 " skipped %" PRIu64 " ioerr %u bufwait %u khz %d phase %u\n",
               s.bytes, us, s.frames, s.lines, s.lost, s.crc_err, s.resync, s.skipped, io_err, buf_wait, cur_khz, cur_phase);
    } else if (sscanf(line, "RESETPIN %d %c", &gpio, &x) == 1 && (gpio == 13 || gpio == 54)) {
        gpio_reset_pin(reset_gpio);
        reset_gpio = gpio;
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
    q_cfg = xQueueCreate(1, sizeof(link_cfg_t));
    for (unsigned k = 0; k < RD_BUFS; k++) {
        const piece_t p = { .buf = heap_caps_aligned_alloc(128, RD_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) };
        if (!p.buf) { printf("ERR memory\n"); return; }
        xQueueSend(q_free, &p, 0);
    }
    zero();
    printf("P4 SDIO test, reset gpio %d\n", reset_gpio);
    const link_cfg_t cfg = { .khz = SDMMC_FREQ_DEFAULT };
    xQueueSend(q_cfg, &cfg, 0);
    xTaskCreatePinnedToCore(check_task, "check", 4096, NULL, 6, NULL, 1);
    xTaskCreatePinnedToCore(print_task, "print", 4096, NULL, 3, NULL, 1);
    xTaskCreatePinnedToCore(console_task, "console", 4096, NULL, 4, NULL, 1);
    xTaskCreatePinnedToCore(reader_task, "reader", 6144, NULL, 6, NULL, 0);

}
