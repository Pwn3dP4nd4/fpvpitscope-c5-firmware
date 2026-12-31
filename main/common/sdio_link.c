/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 ESPsoup contributors / Peter Holzhauser
 *
 * Polled SDIO slave on the HAL; see sdio_link.h.  Modelled on ESP-IDF's esp_driver_sdio/src/sdio_slave.c (Apache-2.0,
 * Espressif Systems) with the interrupt handler replaced by sdio_link_poll(). */
#include "sdkconfig.h"
#if CONFIG_ESP_SDR_SDIO
#include "sdio_link.h"
#include <string.h>
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_private/gpio.h"
#include "esp_private/periph_ctrl.h"
#include "esp_timer.h"
#include "hal/sdio_slave_hal.h"
#include "hal/sdio_slave_ll.h"
#include "hal/sdio_slave_periph.h"

#define RX_SLOTS 2u               /* commands only: the memory is needed for sending */
#define TX_FLUSH_US 300          /* coalesce small writes for at most this long */
#define DMA_MEM (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT | MALLOC_CAP_DMA)

static sdio_slave_context_t hal;
static bool ready;                               /* sdio_link_init succeeded */
static uint8_t *tx_buf[SDIO_LINK_SLOTS_MAX];
static bool tx_busy[SDIO_LINK_SLOTS_MAX];        /* queued to the HAL, not yet returned */
static size_t tx_size;
static unsigned tx_slots, tx_queued;
static int tx_open = -1;                         /* slot collecting written bytes, -1 none */
static size_t tx_open_len;
static int64_t tx_open_t0;

static sdio_slave_ll_desc_t *rx_desc[RX_SLOTS];
static uint8_t *rx_buf[RX_SLOTS];
static sdio_slave_ll_desc_t *rx_ready[RX_SLOTS]; /* FIFO of filled descriptors */
static unsigned rx_head, rx_tail;                /* free-running */
static size_t rx_off;                            /* consumed bytes of rx_ready[tail] */

static void configure_pin(int pin, uint32_t func, bool pullup) {
    gpio_input_enable(pin);
    gpio_func_sel(pin, func);                    /* pads 13 and 14: also takes them from the USB Serial/JTAG */
    gpio_set_drive_capability(pin, GPIO_DRIVE_CAP_3);
    gpio_pulldown_dis(pin);
    if (pullup) gpio_pullup_en(pin);
}

static bool alloc_queues(void) {
    hal.send_queue_size = SDIO_LINK_SLOTS_MAX;
    hal.send_desc_queue.size = SDIO_SLAVE_SEND_DESC_SIZE * (SDIO_LINK_SLOTS_MAX + 1);
    hal.send_desc_queue.data = heap_caps_malloc(hal.send_desc_queue.size, DMA_MEM);
    if (!hal.send_desc_queue.data) return false;
    for (unsigned j = 0; j < RX_SLOTS; j++) {
        rx_buf[j] = heap_caps_malloc(SDIO_LINK_RX_BUF, DMA_MEM);
        rx_desc[j] = heap_caps_calloc(1, sizeof(sdio_slave_ll_desc_t), DMA_MEM);
        if (!rx_buf[j] || !rx_desc[j]) return false;
    }
    return true;
}

bool sdio_link_init(void) {
    memset(&hal, 0, sizeof(hal));
    /* Stream mode: everything queued so far is exposed to the host as one chain and read in any length. */
    hal.sending_mode = SDIO_SLAVE_SEND_STREAM;
    hal.timing = SDIO_SLAVE_TIMING_PSEND_PSAMPLE;
    hal.no_highspeed = 0;
    hal.recv_buffer_size = SDIO_LINK_RX_BUF;
    if (!alloc_queues()) return false;
    sdio_slave_hal_init(&hal);

    const sdio_slave_slot_info_t *slot = &sdio_slave_slot_info[0];
    configure_pin(slot->clk_gpio, slot->func, false);
    configure_pin(slot->cmd_gpio, slot->func, true);
    configure_pin(slot->d0_gpio, slot->func, true);
    configure_pin(slot->d1_gpio, slot->func, true);
    configure_pin(slot->d2_gpio, slot->func, true);
    configure_pin(slot->d3_gpio, slot->func, true);
    PERIPH_RCC_ATOMIC() {
        sdio_slave_ll_enable_bus_clock(true);
        sdio_slave_ll_reset_register();
    }
    sdio_slave_hal_hw_init(&hal);
    sdio_slave_hal_send_reset_counter(&hal);
    sdio_slave_hal_recv_reset_counter(&hal);

    for (unsigned j = 0; j < RX_SLOTS; j++) {
        sdio_slave_hal_recv_init_desc(&hal, rx_desc[j], rx_buf[j]);
        sdio_slave_hal_load_buf(&hal, rx_desc[j]);
    }
    sdio_slave_hostint_t all = (sdio_slave_hostint_t)UINT32_MAX;
    sdio_slave_hal_hostint_clear(&hal, &all);
    sdio_slave_hal_send_start(&hal);
    sdio_slave_hal_recv_start(&hal);
    sdio_slave_hal_set_ioready(&hal, true);
    ready = true;
    return true;
}

/* ---- transmit ----------------------------------------------------------- */
/* Take back finished buffers and expose what is queued as the next chain. */
static void tx_recycle(void) {
    sdio_slave_hal_send_handle_isr_invoke(&hal);
    if (hal.send_state == STATE_SENDING && sdio_slave_hal_send_eof_happened(&hal)) {
        void *arg;
        uint32_t cnt;
        while (sdio_slave_hal_send_get_next_finished_arg(&hal, &arg, &cnt) == ESP_OK) {
            const unsigned slot = (unsigned)(uintptr_t)arg - 1u;
            if (slot < tx_slots && tx_busy[slot]) { tx_busy[slot] = false; tx_queued--; }
        }
    }
    (void)sdio_slave_hal_send_new_packet_if_exist(&hal);   /* not while the previous chain is being read */
}

bool sdio_link_ready(void) { return ready; }

bool sdio_link_config(size_t size, unsigned n) {
    sdio_link_poll();
    if (sdio_link_pending() || !size || size > SDIO_LINK_BUF_MAX || (size & 3) || !n || n > SDIO_LINK_SLOTS_MAX) return false;
    for (unsigned j = 0; j < tx_slots; j++) { free(tx_buf[j]); tx_buf[j] = NULL; }
    tx_size = size;
    for (tx_slots = 0; tx_slots < n; tx_slots++) {
        tx_buf[tx_slots] = heap_caps_malloc(size, DMA_MEM);
        if (!tx_buf[tx_slots]) {
            while (tx_slots) { free(tx_buf[--tx_slots]); tx_buf[tx_slots] = NULL; }
            return false;
        }
    }
    return true;
}
size_t sdio_link_buf_size(void) { return tx_size; }
unsigned sdio_link_slots(void) { return tx_slots; }
uint8_t *sdio_link_buf(unsigned slot) { return tx_buf[slot]; }

int sdio_link_acquire(void) {
    tx_recycle();
    for (unsigned j = 0; j < tx_slots; j++) if (!tx_busy[j]) return (int)j;
    return -1;
}

bool sdio_link_commit(unsigned slot, size_t n) {
    if (sdio_slave_hal_send_queue(&hal, tx_buf[slot], n, (void *)(uintptr_t)(slot + 1)) != ESP_OK) return false;
    tx_busy[slot] = true;
    tx_queued++;
    tx_recycle();
    return true;
}

static void tx_queue_open(void) {
    if (tx_open < 0 || !tx_open_len) return;
    if (sdio_link_commit((unsigned)tx_open, tx_open_len)) { tx_open = -1; tx_open_len = 0; }
}

int sdio_link_write(const void *p, size_t n) {
    if (tx_open >= 0 && tx_open_len == tx_size) tx_queue_open();
    if (tx_open < 0) {
        tx_open = sdio_link_acquire();
        if (tx_open < 0) return 0;
        tx_open_len = 0;
        tx_open_t0 = esp_timer_get_time();
    }
    const size_t room = tx_size - tx_open_len;
    if (n > room) n = room;
    memcpy(tx_buf[tx_open] + tx_open_len, p, n);
    tx_open_len += n;
    if (tx_open_len == tx_size) tx_queue_open();
    return (int)n;
}

void sdio_link_flush(void) {
    tx_queue_open();
    tx_recycle();
}

unsigned sdio_link_pending(void) { return tx_queued + (tx_open >= 0 && tx_open_len ? 1u : 0u); }

/* ---- receive ------------------------------------------------------------ */
static void rx_poll(void) {
    sdio_slave_hal_recv_done(&hal);
    unsigned done = 0;
    while (sdio_slave_hal_recv_has_next_item(&hal)) done++;
    while (done--) {
        sdio_slave_ll_desc_t *d = sdio_slave_hal_recv_unload_desc(&hal);
        if (!d) break;
        rx_ready[rx_head++ % RX_SLOTS] = d;
    }
}

int sdio_link_read(void *buf, size_t n) {
    if (!ready) return 0;
    rx_poll();
    uint8_t *out = buf;
    size_t got = 0;
    while (got < n && rx_head != rx_tail) {
        sdio_slave_ll_desc_t *d = rx_ready[rx_tail % RX_SLOTS];
        const size_t avail = d->length - rx_off, k = n - got < avail ? n - got : avail;
        memcpy(out + got, (const uint8_t *)d->buf + rx_off, k);
        got += k;
        rx_off += k;
        if (rx_off >= d->length) {
            rx_off = 0;
            rx_tail++;
            sdio_slave_hal_load_buf(&hal, d);    /* back to the host */
        }
    }
    return (int)got;
}

void sdio_link_poll(void) {
    if (!ready) return;
    if (tx_open >= 0 && tx_open_len && esp_timer_get_time() - tx_open_t0 >= TX_FLUSH_US) tx_queue_open();
    tx_recycle();
    rx_poll();
}
#endif
