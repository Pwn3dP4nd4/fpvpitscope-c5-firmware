/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "c5_link.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_serial_slave_link/essl_sdio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"

/* Inside the module, P4 pad -> C5 pad (datasheet of the WT01P4C5-S1) */
#define PIN_CLK 18    /* -> 9 */
#define PIN_CMD 19    /* -> 10 */
#define PIN_D0 14     /* -> 8 */
#define PIN_D1 15     /* -> 7 */
#define PIN_D2 16     /* -> 14 */
#define PIN_D3 17     /* -> 13 */

#define OPEN_TIMEOUT_US 8000000

static volatile unsigned cur_phase;
static volatile int cur_khz;
static volatile int reset_gpio = CONFIG_C5_RESET_GPIO;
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

static esp_err_t link_try(const c5_link_cfg_t *cfg) {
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
    const essl_sdio_config_t ec = { .card = &card, .recv_buffer_size = C5_LINK_RX_BUF };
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

esp_err_t c5_link_open(const c5_link_cfg_t *cfg, bool reset) {
    const int64_t end = esp_timer_get_time() + OPEN_TIMEOUT_US;
    esp_err_t e;
    link_close();
    if (reset) c5_reset();
    do {                                              /* until the C5 has started */
        vTaskDelay(pdMS_TO_TICKS(200));
        if (!(e = link_try(cfg))) break;
        link_close();
    } while (esp_timer_get_time() < end);
    return e;
}

/* ESSL says "not finished" when more is queued than fits: what it has read is good */
esp_err_t c5_link_read(uint8_t *buf, size_t size, size_t *n) {
    const esp_err_t e = essl_get_packet(essl, buf, size, n, 0);
    return e == ESP_ERR_NOT_FINISHED ? ESP_OK : e;
}
esp_err_t c5_link_send(const uint8_t *p, size_t n, unsigned wait_ms) { return essl_send_packet(essl, p, n, wait_ms); }

int c5_link_khz(void) { return cur_khz; }
unsigned c5_link_phase(void) { return cur_phase; }
void c5_link_set_reset_pin(int gpio) { gpio_reset_pin(reset_gpio); reset_gpio = gpio; }
int c5_link_reset_pin(void) { return reset_gpio; }
