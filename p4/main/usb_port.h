/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * The two USB serial ports of the bridge:
 *   high speed   USB OTG 2.0, TinyUSB CDC; on USB-C J1 of the board version 1V1 (and of a 1V3 after rewiring)
 *   full speed   USB Serial/JTAG; on USB-C J1 of the version 1V3 as it comes, about 1 MB/s at most
 * Output goes to the port that spoke last.  One task uses it. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The driver of the USB Serial/JTAG drops, without a word, what the host sends and does not fit before the bridge reads it.
 * The longest that comes without waiting for an answer: a piece of a firmware for the C5, up to 2048 (ota_receive.h) */
#define USB_PORT_RX 4096u

void usb_port_init(void);
size_t usb_port_read(uint8_t *buf, size_t size);     /* does not wait */
/* Waits for room.  Without any progress for 500 ms (nobody reads) it gets stuck (told once) and drops everything until
 * the host speaks again. */
typedef enum { USB_PORT_SENT, USB_PORT_STUCK, USB_PORT_DROPPED } usb_port_result_t;
usb_port_result_t usb_port_write(const uint8_t *p, size_t n);
void usb_port_flush(void);
const char *usb_port_name(void);                     /* "hs", "fs" (OTG on a full speed host), "jtag", "none" */
/* USB Serial/JTAG only, to compare: straight into its FIFO, waiting on the CPU, instead of the driver of ESP-IDF */
void usb_port_direct(bool on);
uint64_t usb_port_dropped(void);                     /* bytes */
