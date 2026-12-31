/* Feeds stdin to p4/main/link_check.c in pieces of argv[1] bytes and prints the counters.
 * "make": writes one test block (seq 7, payload 0..255) as the C5 does. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "link_check.h"
#include "sdio_test_proto.h"

static uint32_t crc32_le(uint32_t c, const uint8_t *p, uint32_t n) {
    for (c = ~c; n--; ) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1; }
    return ~c;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "make")) {
        uint8_t pl[256]; for (int k = 0; k < 256; k++) pl[k] = (uint8_t)k;
        sdt_hdr_t h = sdt_hdr(7, sizeof(pl), crc32_le(0, pl, sizeof(pl)));
        fwrite(&h, 1, sizeof(h), stdout); fwrite(pl, 1, sizeof(pl), stdout);
        return 0;
    }
    size_t chunk = (size_t)atoi(argv[1]), n;
    uint8_t *b = malloc(chunk);
    static lc_t c; lc_init(&c, crc32_le);
    while ((n = fread(b, 1, chunk, stdin)) > 0) lc_feed(&c, b, n);
    printf("bytes %" PRIu64 " skipped %" PRIu64 " frames %" PRIu32 " lines %" PRIu32 " lost %" PRIu32 " crc_err %" PRIu32 " resync %" PRIu32 "\n",
           c.st.bytes, c.st.skipped, c.st.frames, c.st.lines, c.st.lost, c.st.crc_err, c.st.resync);
    free(b);
    return 0;
}
