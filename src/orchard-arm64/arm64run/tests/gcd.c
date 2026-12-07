// GCD: work on the global queues, dispatch_apply, a serial queue, a timer source, and the main
// queue under dispatch_main.
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

static atomic_int done_async;

int main(void) {
    dispatch_group_t g = dispatch_group_create();
    for (int i = 0; i < 100; ++i)
        dispatch_group_async(g, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{ atomic_fetch_add(&done_async, 1); });
    dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
    printf("global queue: %d of 100 blocks ran\n", (int)done_async);

    __block atomic_long sum = 0;
    dispatch_apply(1000, DISPATCH_APPLY_AUTO, ^(size_t i) { atomic_fetch_add(&sum, (long)i); });
    printf("dispatch_apply: sum %ld (want 499500)\n", (long)sum);

    dispatch_queue_t serial = dispatch_queue_create("arm64run.serial", NULL);
    __block int order_ok = 1, last = -1;
    for (int i = 0; i < 50; ++i)
        dispatch_async(serial, ^{ if (i != last + 1) order_ok = 0; last = i; });
    dispatch_sync(serial, ^{});
    printf("serial queue: %s\n", order_ok && last == 49 ? "in order" : "OUT OF ORDER");

    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    __block int ticks = 0;
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_MSEC), 10 * NSEC_PER_MSEC, 0);
    dispatch_source_set_event_handler(timer, ^{
        if (++ticks == 5) {
            printf("timer on the main queue: %d ticks\n", ticks);
            exit(done_async == 100 && sum == 499500 && order_ok ? 0 : 1);
        }
    });
    dispatch_resume(timer);
    dispatch_main();
}
