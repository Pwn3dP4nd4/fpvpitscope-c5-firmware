/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 ESPsoup contributors / Peter Holzhauser
 *
 * SDIO slave transport of an ESP32-C5 behind an ESP32-P4 host.  Taken from main/common/sdio_link of the ESPsoup
 * branch p4-sdio (ESP32-C6, commit 356b5ae); here the number and size of the send buffers can be changed between
 * runs, and a buffer can be filled in place.
 *
 * Polled on the SDIO slave HAL only, no interrupt handler: the capture loops call it once per block.  Nothing here
 * blocks.  The host side is ESSL (esp_serial_slave_link); sending runs in stream mode (the host reads any length of
 * what is queued), receiving uses SDIO_LINK_RX_BUF byte buffers. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SDIO_LINK_RX_BUF 512u      /* receive buffer size negotiated with the host */
#define SDIO_LINK_SLOTS_MAX 32u
#define SDIO_LINK_BUF_MAX 4092u    /* DMA descriptor limit, multiple of 4 */

bool sdio_link_init(void);                       /* pads, slave and receive buffers; no send buffers yet */
bool sdio_link_ready(void);
bool sdio_link_config(size_t size, unsigned n);  /* send buffers; false: still sending, or no memory (then none) */
size_t sdio_link_buf_size(void);
unsigned sdio_link_slots(void);
void sdio_link_poll(void);                       /* recycle finished TX, start queued, flush stale; harmless without init */

int sdio_link_write(const void *p, size_t n);    /* copies; bytes accepted, 0 if the link is full */
void sdio_link_flush(void);                      /* end of a reply: do not wait for more to fill the buffer */
unsigned sdio_link_pending(void);                /* buffers queued or open, 0 when idle */

/* In place, not to be mixed with sdio_link_write: a free slot (or -1), its buffer, and queueing it.  The contents of
 * a buffer survive the transfer. */
int sdio_link_acquire(void);
uint8_t *sdio_link_buf(unsigned slot);
bool sdio_link_commit(unsigned slot, size_t n);

int sdio_link_read(void *buf, size_t n);         /* bytes copied, 0 if none */
