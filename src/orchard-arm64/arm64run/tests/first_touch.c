// Atomics on memory a thread touches for the first time. arm64run's processors map memory as
// they touch it, so on every fresh page each thread's first access is the one that maps it; for
// an atomic instruction that access has to stay atomic too. Threads race their first atomic adds
// on a new page, round after round; every total has to come out exact.
//   first_touch [rounds, default 3000]
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#define THREADS 4
#define ADDS 8

static atomic_long *volatile page;
static atomic_int arrived, round_no;

static void *worker(void *arg) {
    long rounds = (long)arg;
    for (int r = 1; r <= rounds; ++r) {
        while (atomic_load(&round_no) < r) {}
        atomic_long *p = page;
        for (int k = 0; k < ADDS; ++k) atomic_fetch_add(p, 1);
        atomic_fetch_add(&arrived, 1);
    }
    return NULL;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 3000, wrong = 0;
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; ++i) pthread_create(&t[i], NULL, worker, (void *)rounds);
    for (int r = 1; r <= rounds; ++r) {
        atomic_long *p = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        page = p;
        atomic_store(&arrived, 0);
        atomic_store(&round_no, r);
        while (atomic_load(&arrived) < THREADS) {}
        if (atomic_load(p) != THREADS * ADDS) ++wrong;
        // Kept until the end: a page unmapped now could come back at the same address next
        // round, one the threads have mapped already.
    }
    for (int i = 0; i < THREADS; ++i) pthread_join(t[i], NULL);
    printf("first-touch atomics: %ld wrong of %ld rounds\n", wrong, rounds);
    return wrong != 0;
}
