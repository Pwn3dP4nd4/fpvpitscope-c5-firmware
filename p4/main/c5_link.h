/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * SDIO link to the ESP32-C5 of the WT01P4C5-S1 module, host side (ESSL).  One task owns it: open, read and send are
 * not to be mixed between tasks; the rest can be read from any. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define C5_LINK_RX_BUF 512u       /* SDIO_LINK_RX_BUF of the C5: longest piece of c5_link_send */

typedef struct { unsigned khz, phase; } c5_link_cfg_t;     /* clock; input delay phase 0..3 */
/* Input delay above 20 MHz: what ESP-IDF's own P4 + C5 SDIO test uses, and right on the board */
#define C5_LINK_FAST_PHASE 2u

/* Waits up to 8 s for the C5.  reset: restarts it first; never on our own after losing the link, somebody may be
 * flashing the C5 through its UART. */
esp_err_t c5_link_open(const c5_link_cfg_t *cfg, bool reset);
esp_err_t c5_link_read(uint8_t *buf, size_t size, size_t *n);    /* ESP_ERR_NOT_FOUND: nothing queued */
esp_err_t c5_link_send(const uint8_t *p, size_t n, unsigned wait_ms);
int c5_link_khz(void);                                     /* real clock, 0: no link */
unsigned c5_link_phase(void);
void c5_link_set_reset_pin(int gpio);
int c5_link_reset_pin(void);
