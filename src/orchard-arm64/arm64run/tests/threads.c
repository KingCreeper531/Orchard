// Threads: pthread_create/join, a mutex and condition variable, atomics and os_unfair_lock under
// contention, and a 16-byte compare-and-swap. Every count must come out exact.
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>

#define THREADS 4
#define ROUNDS 200000

static atomic_long counter;
static long locked_counter, mutex_counter;
static os_unfair_lock ulock = OS_UNFAIR_LOCK_INIT;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int started;
static _Alignas(16) __int128 pair;

static void *work(void *arg) {
    pthread_mutex_lock(&mutex);
    ++started;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mutex);
    for (int i = 0; i < ROUNDS; ++i) {
        atomic_fetch_add(&counter, 1);
        os_unfair_lock_lock(&ulock);
        ++locked_counter;
        os_unfair_lock_unlock(&ulock);
        if (i % 16 == 0) {
            pthread_mutex_lock(&mutex);
            ++mutex_counter;
            pthread_mutex_unlock(&mutex);
        }
        __int128 old = __atomic_load_n(&pair, __ATOMIC_RELAXED), want;
        do want = old + ((__int128)1 << 64 | 1);
        while (!__atomic_compare_exchange_n(&pair, &old, want, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    }
    return arg;
}

int main(void) {
    pthread_t t[THREADS];
    for (long i = 0; i < THREADS; ++i) pthread_create(&t[i], NULL, work, (void *)i);
    pthread_mutex_lock(&mutex);
    while (started < THREADS) pthread_cond_wait(&cond, &mutex);
    pthread_mutex_unlock(&mutex);
    long joined = 0;
    for (int i = 0; i < THREADS; ++i) {
        void *r;
        pthread_join(t[i], &r);
        joined += (long)r;
    }
    long want = (long)THREADS * ROUNDS;
    long lo = (long)(uint64_t)pair, hi = (long)(uint64_t)(pair >> 64);
    int ok = counter == want && locked_counter == want && mutex_counter == THREADS * ((ROUNDS + 15) / 16) &&
             lo == want && hi == want && joined == 0 + 1 + 2 + 3;
    printf("atomic %ld, unfair lock %ld, mutex %ld, 16-byte CAS %ld/%ld, joined %ld: %s\n", (long)counter,
           locked_counter, mutex_counter, lo, hi, joined, ok ? "all exact" : "WRONG");
    return ok ? 0 : 1;
}
