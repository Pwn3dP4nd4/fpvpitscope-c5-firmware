/* Runs p4/main/bridge.c on stdin, in pieces of argv[2] bytes.
 * "c5": prints what goes to the host; "c5idle": with a pause at the end; "phases": and the packets of VFMRAW on stderr; "host": prints what goes to the C5, and each
 * bridge command as "[line]" on stderr. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "bridge.h"

static uint32_t crc32_le(uint32_t c, const uint8_t *p, uint32_t n) {
    for (c = ~c; n--; ) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1; }
    return ~c;
}
static void out(void *ctx, const uint8_t *p, size_t n) { (void)ctx; fwrite(p, 1, n, stdout); }
static void command(void *ctx, const char *line) { (void)ctx; fprintf(stderr, "[%s]", line); }

static void phases(void *ctx, const phase_hdr_t *h, const uint8_t *codes) { (void)ctx; fprintf(stderr, "<%u %u %u %u %u>", (unsigned)h->seq, (unsigned)h->index, (unsigned)(h->count_lsb & 0xffff), codes[0], codes[(h->count_lsb & 0xffff) - 1]); }

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc < 3) return 2;
    static br_c5_t c5; static br_host_t host;
    br_c5_init(&c5, crc32_le, out, NULL);
    if (!strcmp(argv[1], "phases")) c5.phases = phases;
    br_host_init(&host, out, command, NULL);
    const size_t chunk = (size_t)atoi(argv[2]); size_t n;
    uint8_t *b = malloc(chunk);
    while ((n = fread(b, 1, chunk, stdin)) > 0) {
        if (!strcmp(argv[1], "host")) br_host_feed(&host, b, n);
        else br_c5_feed(&c5, b, n);
    }
    if (!strcmp(argv[1], "c5idle")) br_c5_idle(&c5);
    if (strcmp(argv[1], "host")) fprintf(stderr, "%u %u %d", (unsigned)c5.frames, (unsigned)c5.bad, br_c5_between(&c5));
    free(b);
    return 0;
}
