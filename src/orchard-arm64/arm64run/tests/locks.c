// Threads sharing a counter four ways: atomic add, os_unfair_lock, pthread mutex and a 16-byte
// compare-and-swap. Every count has to come out exact.
//   locks <mode 0-3> <rounds per thread> [threads, default 4]
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static int mode;
static long n, c;
static atomic_long a;
static os_unfair_lock ul = OS_UNFAIR_LOCK_INIT;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static _Alignas(16) __int128 pair;

static void *worker(void *x) {
    for (long i = 0; i < n; ++i) {
        if (mode == 0) atomic_fetch_add(&a, 1);
        else if (mode == 1) { os_unfair_lock_lock(&ul); ++c; os_unfair_lock_unlock(&ul); }
        else if (mode == 2) { pthread_mutex_lock(&m); ++c; pthread_mutex_unlock(&m); }
        else {
            __int128 o = __atomic_load_n(&pair, __ATOMIC_RELAXED), v;
            do v = o + 1; while (!__atomic_compare_exchange_n(&pair, &o, v, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
        }
    }
    return x;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: locks <mode 0-3> <rounds> [threads]\n"); return 2; }
    mode = atoi(argv[1]);
    n = atol(argv[2]);
    int count = argc > 3 ? atoi(argv[3]) : 4;
    if (count < 1 || count > 16) count = 4;
    pthread_t t[16];
    for (int i = 0; i < count; ++i) pthread_create(&t[i], 0, worker, 0);
    for (int i = 0; i < count; ++i) pthread_join(t[i], 0);
    long got = mode == 0 ? (long)a : mode == 3 ? (long)pair : c;
    printf("mode %d: %ld of %ld%s\n", mode, got, n * count, got == n * count ? ", exact" : ", WRONG");
    return got == n * count ? 0 : 1;
}
