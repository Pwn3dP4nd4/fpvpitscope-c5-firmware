// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 pitscope-c5 contributors
/* A board for tests/test_c5_usb.py: what the host writes goes through the line filter of the real bridge (bridge.c) to a C5 that
 * receives with the real ota_receive.c.  The flash and the start of the C5 are imitated.
 *   c5_ota_host <file of the other slot> [old | oldp4 | mute | badwrite | damaged] */
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif
#include "bridge.h"
#include "ota_receive.h"
#include "usb_port.h"

static uint8_t fifo[1 << 16];
static size_t fifo_n, fifo_at;
static uint32_t now;
static bool gone;                 /* the host */
static size_t unanswered;         /* bytes of the file since the last answer: all of them may come before the bridge reads any */
static const char *slot_file, *mode;
static char running[17] = "00000000000000aa", other[17] = "00000000000000bb";
static bool receiving;            /* a file */
static bool in_first = true, pending, chosen;    /* chosen: the other slot starts next */
static br_host_t host;

static void say(const char *s) { fputs(s, stdout); fflush(stdout); }
static bool is(const char *m) { return !strcmp(mode, m); }

static void to_c5(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    if (fifo_at == fifo_n) fifo_at = fifo_n = 0;
    if (fifo_n + n > sizeof(fifo)) { say("ERR host_fifo\n"); _exit(1); }
    memcpy(fifo + fifo_n, p, n); fifo_n += n;
}

static void swap(void) {
    char t[17];
    memcpy(t, running, 17); memcpy(running, other, 17); memcpy(other, t, 17);
    in_first = !in_first;
}

static void for_p4(void *ctx, const char *line) {
    (void)ctx;
    if (!strcmp(line, "P4?")) say(is("oldp4") ? "P4 0.8.0 usb jtag caps P4RAW link_khz 40000\n" : "P4 0.8.1 usb jtag caps P4RAW link_khz 40000\n");
    else if (!strcmp(line, "P4RESET")) {
        if (chosen) { swap(); chosen = false; pending = true; }
        else if (pending) { swap(); pending = false; }       /* nobody confirmed it */
        say("OK\n");
    } else say("OK\n");
}

static int c5_read(void *ctx, void *buf, size_t n) {
    (void)ctx;
    if (fifo_at == fifo_n) {
        uint8_t b[256];
        const int got = read(0, b, sizeof(b));
        if (got <= 0) { gone = true; return 0; }
        unanswered += (size_t)got;
        if (receiving && unanswered > USB_PORT_RX) { say("ERR host_usb_rx\n"); _exit(1); }
        br_host_feed(&host, b, (size_t)got);
    }
    if (n > fifo_n - fifo_at) n = fifo_n - fifo_at;
    memcpy(buf, fifo + fifo_at, n); fifo_at += n;
    return (int)n;
}
static void c5_wait(void *ctx) { (void)ctx; now += 100; }
static uint32_t c5_ms(void *ctx) { (void)ctx; return now; }
static void c5_say(void *ctx, const char *line) { (void)ctx; unanswered = 0; say(line); }
static int c5_write(void *ctx, const void *p, size_t n) { return is("badwrite") || fwrite(p, 1, n, ctx) != n; }

static void update(unsigned size) {
    FILE *f = fopen(slot_file, "wb");
    const ota_io_t io = { f, c5_read, c5_wait, c5_ms, c5_say, c5_write };
    char answer[48];
    say("OTA ready\n");
    unanswered = 0; receiving = true;
    const ota_result_t r = ota_receive(&io, size);
    receiving = false;
    fclose(f);
    if (r != OTA_RECEIVED) { snprintf(answer, sizeof(answer), "ERR ota_data 0x%x\n", r); say(answer); return; }
    if (is("damaged")) { say("ERR ota_image 0x1503\n"); return; }
    uint8_t elf[8];
    f = fopen(slot_file, "rb");
    fseek(f, 0xb0, SEEK_SET);
    if (fread(elf, 1, 8, f) == 8) for (int j = 0; j < 8; j++) snprintf(other + 2 * j, 3, "%02x", elf[j]);
    fclose(f);
    chosen = true;
    say("OTA done\n");
}

static void c5_line(const char *line) {
    char answer[128]; unsigned size;
    if (is("mute") && !in_first) return;
    if (!strcmp(line, "CAPS")) say(is("old") ? "CAPS SPEC VFMRAW\n" : "CAPS SPEC OTA VFMRAW\n");
    else if (!strcmp(line, "OTA?")) {
        snprintf(answer, sizeof(answer), "OTA ota_%d %s elf %s room 1966080\n", !in_first, pending ? "new" : "kept", running);
        say(answer);
    } else if (!strcmp(line, "OTA KEEP")) { pending = false; say("OK\n"); }
    else if (sscanf(line, "OTA %u", &size) == 1) update(size);
    else if (*line) say("ERR command\n");
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(0, _O_BINARY); _setmode(1, _O_BINARY);
#endif
    if (argc < 2) return 2;
    slot_file = argv[1];
    mode = argc > 2 ? argv[2] : "";
    br_host_init(&host, to_c5, for_p4, NULL);
    char line[128], c;
    for (size_t n = 0; !gone;) {
        if (c5_read(NULL, &c, 1) != 1) continue;             /* it was for the bridge */
        if (c == '\n') { line[n] = 0; n = 0; c5_line(line); }
        else if (n < sizeof(line) - 1) line[n++] = c;
    }
    return 0;
}
