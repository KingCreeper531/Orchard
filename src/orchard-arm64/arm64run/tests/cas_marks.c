// The lock word pattern os_unfair_lock uses on arm64: CASA to take it, CAS to set a "waiters"
// mark in it, SWPL to release it, which has to see every mark set while the lock was held. A lost
// mark is a waiter that never gets woken (a hang in real programs).
//   cas_marks <rounds per thread>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static volatile uint32_t word;
static long c, n, marks, seen;

static inline uint32_t casa(uint32_t old, uint32_t new) {
    __asm__ volatile(".arch_extension lse\n casa %w0, %w2, [%1]" : "+r"(old) : "r"(&word), "r"(new) : "memory");
    return old;
}
static inline uint32_t cas(uint32_t old, uint32_t new) {
    __asm__ volatile(".arch_extension lse\n cas %w0, %w2, [%1]" : "+r"(old) : "r"(&word), "r"(new) : "memory");
    return old;
}
static inline uint32_t swpl0(void) {
    uint32_t o;
    __asm__ volatile(".arch_extension lse\n swpl wzr, %w0, [%1]" : "=r"(o) : "r"(&word) : "memory");
    return o;
}

static void *worker(void *arg) {
    uint32_t me = (uint32_t)(long)arg * 0x100 + 3;
    for (long i = 0; i < n; ++i) {
        for (;;) {
            uint32_t z = casa(0, me);
            if (z == 0) break;
            if ((z & 1) && cas(z, z & ~1u) == z) __atomic_fetch_add(&marks, 1, __ATOMIC_RELAXED);
        }
        ++c;
        if (swpl0() == (me & ~1u)) __atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED);
    }
    return 0;
}

int main(int argc, char **argv) {
    n = argc > 1 ? atol(argv[1]) : 100000;
    pthread_t t[4];
    for (long i = 0; i < 4; ++i) pthread_create(&t[i], 0, worker, (void *)(i + 1));
    for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
    printf("count %ld of %ld, marks %ld, lost %ld\n", c, n * 4, marks, marks - seen);
    return c == n * 4 && marks == seen ? 0 : 1;
}
