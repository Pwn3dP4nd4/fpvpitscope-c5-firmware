#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "sdkconfig.h"
typedef enum {
    BURST_SERIAL_USB, BURST_SERIAL_UART,
#if CONFIG_ESP_SDR_SDIO
    BURST_SERIAL_SDIO,      /* to the ESP32-P4, sdio_link.h */
#endif
    BURST_SERIAL_COUNT
} burst_serial_port_t;

void burst_serial_init(void);
/* 1: complete line, -1: overlong line, 0: idle. Each port has its own parser.
 * A complete line selects the port for all subsequent replies and payloads.
 * BAUD? and BAUD <1000000|2000000> are consumed internally. Baud changes
 * last until reset; OK BAUD <rate> is sent at the previous rate. */
int burst_serial_poll_line(char *line, size_t capacity);
burst_serial_port_t burst_serial_port(void);
unsigned burst_serial_baud(void);
bool burst_serial_send(const void *data, size_t size);

/* Consume a stream stop request on the owning port only. */
bool burst_serial_stop_requested(void);

/* Helpers for long-running commands (active port only):
 * try_send: non-blocking, returns the bytes accepted by the hardware FIFO.
 * poll_run_line: non-blocking line reader, true once a complete line is in buf.
 * drain_stop: discard the rest of a stop request and any partial line.
 * ring_*: native USB only, an ISR drains a caller-owned byte ring (head/tail
 * are free-running byte counters); start returns false on other ports. */
#include <stdint.h>
int burst_serial_try_send(const void *data, size_t size);
int burst_serial_read(void *buf, size_t size);      /* without waiting: bytes copied */
bool burst_serial_poll_run_line(char *buf, size_t capacity);
void burst_serial_drain_stop(void);
bool burst_serial_ring_start(const uint8_t *buf, unsigned size, volatile unsigned *head, volatile unsigned *tail);
void burst_serial_ring_kick(void);
void burst_serial_ring_stop(void);
/* CONFIG_ESP_SDR_SDIO: the send buffers for replies and VFM, at the start and after a run with others (VFMRAW) */
bool burst_serial_sdio_buffers(void);
/* CONFIG_ESP_SDR_SDIO_TEST: where try_send goes: the active port, the SDIO link (sdio_link.h) or nowhere;
 * SDIO_SUM: SDIO, and VFM checks its frames with the word sum of VFMZ (name VFS) instead of the CRC-32 (VFL) */
typedef enum { BURST_FRAMES_PORT, BURST_FRAMES_SDIO, BURST_FRAMES_DISCARD, BURST_FRAMES_SDIO_SUM } burst_frames_t;
void burst_serial_set_frames(burst_frames_t to);
burst_frames_t burst_serial_frames(void);
