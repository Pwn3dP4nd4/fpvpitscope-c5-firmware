/* Runs p4/main/h264_rate.c: <bytes at QP 30> <QP that halve them> <target> [<frame of a burst>], two fields per frame.
 * Prints the QP and the bytes of each frame. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "h264_rate.h"

int main(int argc, char **argv) {
    const double at30 = atof(argv[1]), halve = atof(argv[2]);
    const unsigned target = (unsigned)atoi(argv[3]);
    const int burst = argc > 4 ? atoi(argv[4]) : -1;
    h264_rate_t r;
    h264_rate_init(&r, 20, 40, 15);
    for (int k = 0; k < 150; k++) {
        const unsigned qp = h264_rate_qp(&r);
        const double much = (k % 15 ? 1 : 2) * (k >= burst && k < burst + 5 && burst >= 0 ? 8 : 1);
        const unsigned bytes = (unsigned)(at30 * much * pow(2, (30.0 - qp) / halve));
        for (int f = 0; f < 2; f++) h264_rate_coded(&r, !(k % 15), bytes, target);
        printf("%u %u\n", qp, bytes);
    }
    return 0;
}
