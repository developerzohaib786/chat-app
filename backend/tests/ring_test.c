/* Stress test for src/ring.h: one producer thread, one consumer thread.
 * Run with `make test`; `make tsan` checks it under ThreadSanitizer. */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>

#include "../src/ring.h"

#define ITEMS 5000000u

static spsc_ring_t ring;

static void *producer(void *arg) {
    (void)arg;
    for (uintptr_t i = 1; i <= ITEMS; i++)
        while (ring_push(&ring, (void *)i) != 0) sched_yield(); /* full */
    return NULL;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, NULL, producer, NULL);
    for (uintptr_t expect = 1; expect <= ITEMS; expect++) {
        void *p;
        while (!(p = ring_pop(&ring))) sched_yield(); /* empty */
        if ((uintptr_t)p != expect) {
            printf("FAIL: expected %zu, got %zu\n", (size_t)expect, (size_t)(uintptr_t)p);
            return 1;
        }
    }
    pthread_join(t, NULL);
    printf("OK: %u items passed through the ring in order\n", ITEMS);
    return 0;
}
