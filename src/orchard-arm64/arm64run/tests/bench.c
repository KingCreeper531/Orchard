// A small CPU benchmark: build it for arm64 (run under arm64run) and for x86_64 (native) and
// compare. Each part prints its time in milliseconds.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int cmp(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

int main(void) {
    double t, total = now_ms();
    uint64_t check = 0;

    t = now_ms();
    enum { N = 1000000 };
    int *v = malloc(N * sizeof *v);
    uint32_t r = 12345;
    for (int i = 0; i < N; ++i) { r = r * 1103515245 + 12345; v[i] = (int)(r >> 1); }
    qsort(v, N, sizeof *v, cmp);
    check += (uint64_t)v[N / 2];
    printf("qsort 1M ints     %7.0f ms\n", now_ms() - t);

    t = now_ms();
    check += (uint64_t)fib(30);
    printf("fib(30) calls     %7.0f ms\n", now_ms() - t);

    t = now_ms();
    char *a = malloc(1 << 20), *b = malloc(1 << 20);
    memset(a, 'x', (1 << 20) - 1);
    a[(1 << 20) - 1] = 0;
    for (int i = 0; i < 200; ++i) { memcpy(b, a, 1 << 20); check += strlen(b); }
    printf("memcpy+strlen     %7.0f ms\n", now_ms() - t);

    t = now_ms();
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 50000000; ++i) h = (h ^ (uint64_t)(i & 0xff)) * 1099511628211ull;
    check += h;
    printf("hash loop 50M     %7.0f ms\n", now_ms() - t);

    printf("total             %7.0f ms (check %llu)\n", now_ms() - total, (unsigned long long)check);
    return 0;
}
