/* Runs p4/main/picture.c behind bridge.c.
 * "fields": the stream of the C5 on stdin, what goes to the host on stdout; the encoder copies the picture.
 * "quality" <size> <target>: 60 fields of a picture of that size at quality 50; prints quality and size of each. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "bridge.h"
#include "picture.h"

static uint32_t crc32_le(uint32_t c, const uint8_t *p, uint32_t n) {
    for (c = ~c; n--; ) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1; }
    return ~c;
}
static void out(void *ctx, const uint8_t *p, size_t n) { (void)ctx; fwrite(p, 1, n, stdout); }
static size_t copy(const uint8_t *image, unsigned px, unsigned rows, unsigned quality, const uint8_t **data) {
    (void)quality; *data = image; return (size_t)px * rows;
}
static picture_t pic;
static bool to_picture(void *ctx, const br_lines_t *l) { (void)ctx; return picture_lines(&pic, l); }

int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc == 4 && !strcmp(argv[1], "quality")) {
        unsigned q = PICTURE_QUALITY_START;
        for (int k = 0; k < 60; k++) {
            const double scale = q < 50 ? 50.0 / q : 2 - q / 50.0;
            const unsigned n = (unsigned)(atof(argv[2]) * pow(scale, -0.65));
            printf("%u %u\n", q, n);
            q = picture_quality(q, n, (unsigned)atoi(argv[3]));
        }
        return 0;
    }
    static br_c5_t c5; static uint8_t image[PICTURE_PX_MAX * PICTURE_ROWS_MAX], b[777];
    size_t n;
    br_c5_init(&c5, crc32_le, out, NULL);
    picture_init(&pic, image, copy, crc32_le, out, NULL);
    picture_start(&pic, 100000);
    c5.lines = to_picture;
    while ((n = fread(b, 1, sizeof(b), stdin)) > 0) br_c5_feed(&c5, b, n);
    return 0;
}
