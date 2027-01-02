// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 pitscope-c5 contributors
/* Update of this firmware through the port that serves the protocol (tools/c5_usb.py):
 *   OTA?         OTA <slot> <new|kept> elf <first 8 bytes of the SHA-256 of the ELF> room <bytes of the other slot>
 *   OTA <size>   receives the file (ota_receive.h) into the other slot, checks its SHA-256 and leaves it for the next start
 *   OTA KEEP     the host has seen this firmware work: without it, the next start goes back to the previous one
 * The running firmware is never written. */
#pragma once
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "ota_receive.h"

static bool ota_is_new(void) {
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void ota_tell(void) {
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    const uint8_t *e = esp_app_get_description()->app_elf_sha256;
    char h[96];
    snprintf(h, sizeof(h), "OTA %s %s elf %02x%02x%02x%02x%02x%02x%02x%02x room %u\n", esp_ota_get_running_partition()->label,
             ota_is_new() ? "new" : "kept", e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], other ? (unsigned)other->size : 0);
    reply(h);
}

static void ota_error(const char *what, int code) {
    char h[48];
    snprintf(h, sizeof(h), "ERR ota_%s 0x%x\n", what, (unsigned)code);
    reply(h);
}

static int ota_read(void *ctx, void *buf, size_t n) { (void)ctx; return burst_serial_read(buf, n); }
static void ota_wait(void *ctx) { (void)ctx; vTaskDelay(1); }
static uint32_t ota_ms(void *ctx) { (void)ctx; return (uint32_t)(esp_timer_get_time() / 1000); }
static void ota_say(void *ctx, const char *line) { (void)ctx; reply(line); }
static int ota_write(void *ctx, const void *p, size_t n) { return esp_ota_write(*(esp_ota_handle_t *)ctx, p, n); }

static void ota_update(unsigned size) {
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    if (!other || !size || size > other->size) { ota_error("size", 0); return; }
    esp_ota_handle_t handle;
    esp_err_t e = esp_ota_begin(other, OTA_WITH_SEQUENTIAL_WRITES, &handle);      /* each sector is erased as it comes */
    if (e != ESP_OK) { ota_error("begin", e); return; }
    const ota_io_t io = { &handle, ota_read, ota_wait, ota_ms, ota_say, ota_write };
    reply("OTA ready\n");
    const ota_result_t r = ota_receive(&io, size);
    if (r != OTA_RECEIVED) {
        esp_ota_abort(handle);
        burst_serial_drain_stop();
        ota_error("data", r);
        return;
    }
    if ((e = esp_ota_end(handle)) != ESP_OK) { ota_error("image", e); return; }
    if ((e = esp_ota_set_boot_partition(other)) != ESP_OK) { ota_error("boot", e); return; }
    reply("OTA done\n");
}

static bool ota_command(const char *line) {
    unsigned size;
    char extra;
    if (!strcmp(line, "OTA?")) { ota_tell(); return true; }
    if (!strcmp(line, "OTA KEEP")) {
        const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
        if (e == ESP_OK) reply("OK\n"); else ota_error("keep", e);
        return true;
    }
    if (sscanf(line, "OTA %u %c", &size, &extra) == 1) { ota_update(size); return true; }
    return false;
}
