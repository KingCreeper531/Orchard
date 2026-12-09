// Memory whose protection another thread changes: a worker reads a read-only page (its processor
// maps it read-only), the main thread makes it writable, then the worker writes to it without
// entering arm64run in between. The write has to land where it was aimed, round after round
// (the processor finds out about the change in the middle of that write).
//   prot_change [rounds, default 2000]
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

static volatile long *volatile page;
static atomic_int step;
static volatile long sink;

static void *worker(void *arg) {
    long rounds = (long)arg;
    for (long r = 0; r < rounds; ++r) {
        while (atomic_load(&step) != 1) {}
        volatile long *p = page;
        sink = p[100];                 // maps the page, read-only
        atomic_store(&step, 2);
        while (atomic_load(&step) != 3) {}
        p[100] = 0x5eed0000 + r;       // writable now: the processor learns that here
        atomic_store(&step, 4);
    }
    return NULL;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 2000, wrong = 0;
    pthread_t t;
    pthread_create(&t, NULL, worker, (void *)rounds);
    for (long r = 0; r < rounds; ++r) {
        long *p = mmap(NULL, 16384, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
        page = p;
        atomic_store(&step, 1);
        while (atomic_load(&step) != 2) {}
        mprotect(p, 16384, PROT_READ | PROT_WRITE);
        atomic_store(&step, 3);
        while (atomic_load(&step) != 4) {}
        if (p[100] != 0x5eed0000 + r || p[99] != 0 || p[101] != 0) ++wrong;
        atomic_store(&step, 0);
    }
    pthread_join(t, NULL);
    printf("protection changes: %ld wrong of %ld rounds\n", wrong, rounds);
    return wrong != 0;
}
