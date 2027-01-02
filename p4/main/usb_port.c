/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors */
#include "usb_port.h"
#include "driver/usb_serial_jtag.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"

#define STUCK_US 500000

static enum { PORT_NONE, PORT_OTG, PORT_JTAG } active;
static bool stuck;                       /* the host does not read: drop until it speaks */
static bool direct;
static uint64_t dropped;
static TaskHandle_t volatile writer;     /* waits for room in the CDC FIFO */

/* TinyUSB, from its task: a transfer has gone out, there is room */
void tud_cdc_tx_complete_cb(uint8_t itf) {
    (void)itf;
    if (writer) xTaskNotifyGive(writer);
}

void usb_port_init(void) {
    const tinyusb_config_t usb = TINYUSB_DEFAULT_CONFIG();          /* the high speed port */
    ESP_ERROR_CHECK(tinyusb_driver_install(&usb));
    const tinyusb_config_cdcacm_t cdc = { .cdc_port = TINYUSB_CDC_ACM_0 };
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&cdc));
    usb_serial_jtag_driver_config_t jtag = { .tx_buffer_size = 32768,     /* two fields of P4JPEG */
                                             .rx_buffer_size = USB_PORT_RX };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&jtag));
}

size_t usb_port_read(uint8_t *buf, size_t size) {
    size_t n = tud_cdc_n_read(0, buf, size);
    if (n) active = PORT_OTG;
    else {
        const int k = usb_serial_jtag_read_bytes(buf, size, 0);
        if (k <= 0) return 0;
        n = (size_t)k; active = PORT_JTAG;
    }
    stuck = false;
    return n;
}

void usb_port_direct(bool on) {
    direct = on;
    if (on) (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));     /* idle, the driver leaves the FIFO alone */
}

static size_t write_fifo(const uint8_t *p, size_t n) {
    if (!usb_serial_jtag_ll_txfifo_writable()) return 0;
    const int k = usb_serial_jtag_ll_write_txfifo(p, n > 64 ? 64 : n);
    usb_serial_jtag_ll_txfifo_flush();
    return (size_t)k;
}

static size_t write_some(const uint8_t *p, size_t n) {
    if (active == PORT_JTAG && direct) return write_fifo(p, n);
    if (active == PORT_JTAG) {
        /* all or nothing (a ring buffer): pieces that fit */
        const int k = usb_serial_jtag_write_bytes(p, n > 4096 ? 4096 : n, pdMS_TO_TICKS(10));
        return k > 0 ? (size_t)k : 0;
    }
    const size_t room = tud_cdc_n_write_available(0), k = tud_cdc_n_write(0, p, n > room ? room : n);
    if (!k) { tud_cdc_n_write_flush(0); ulTaskNotifyTake(pdTRUE, 1); }
    return k;
}

usb_port_result_t usb_port_write(const uint8_t *p, size_t n) {
    writer = xTaskGetCurrentTaskHandle();
    if (!n) return USB_PORT_SENT;
    if (active == PORT_NONE || stuck) { dropped += n; return USB_PORT_DROPPED; }
    int64_t moved = esp_timer_get_time();
    while (n) {
        const size_t k = write_some(p, n);
        const int64_t now = esp_timer_get_time();
        p += k; n -= k;
        if (k) moved = now;
        else if (now - moved > STUCK_US) { stuck = true; dropped += n; return USB_PORT_STUCK; }
    }
    return USB_PORT_SENT;
}

void usb_port_flush(void) { if (active == PORT_OTG) tud_cdc_n_write_flush(0); }

const char *usb_port_name(void) {
    if (active == PORT_JTAG) return "jtag";
    return active == PORT_NONE ? "none" : tud_speed_get() == TUSB_SPEED_HIGH ? "hs" : "fs";
}
uint64_t usb_port_dropped(void) { return dropped; }
