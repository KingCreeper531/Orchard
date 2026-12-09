// Clocks and timers agree with the kernel: mach_absolute_time across a 1 s sleep, a 1 s
// dispatch_after and a 1 s kevent timer, each measured with the wall clock. They have to take
// about a second, not none (deadlines in the wrong units fire at once) nor forever.
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <sys/event.h>
#include <sys/time.h>
#include <unistd.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

static int check(const char *what, double seconds) {
    int ok = seconds > 0.9 && seconds < 1.6;
    printf("%-26s %.3f s %s\n", what, seconds, ok ? "ok" : "WRONG");
    return ok;
}

int main(void) {
    int ok = 1;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t a = mach_absolute_time();
    double w = now();
    sleep(1);
    ok &= check("mach_absolute_time, sleep", (double)(mach_absolute_time() - a) * tb.numer / tb.denom / 1e9);
    ok &= check("wall clock, sleep", now() - w);

    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    w = now();
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(0, 0), ^{
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
    ok &= check("dispatch_after", now() - w);

    int kq = kqueue();
    struct kevent ev;
    EV_SET(&ev, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_MACHTIME | NOTE_ABSOLUTE, 0, NULL);
    ev.data = (int64_t)(mach_absolute_time() + 1000000000ull * tb.denom / tb.numer);
    w = now();
    kevent(kq, &ev, 1, &ev, 1, NULL);
    ok &= check("kevent, absolute mach time", now() - w);
    return ok ? 0 : 1;
}
