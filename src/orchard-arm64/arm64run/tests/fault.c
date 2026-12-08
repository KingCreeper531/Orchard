// A program that crashes: arm64run has to report the fault and end it (exit 134), never carry on
// or exit 0. fault 0: read through NULL, 1: write through NULL, 2: call a bad address.
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    int mode = argc > 1 ? atoi(argv[1]) : 0;
    volatile int *volatile null = 0;
    fprintf(stderr, "fault %d\n", mode);
    if (mode == 0) printf("read %d\n", *null);
    if (mode == 1) *null = 1;
    if (mode == 2) ((void (*volatile)(void))0x10)();
    printf("still running after fault %d\n", mode);
    return 0;
}
