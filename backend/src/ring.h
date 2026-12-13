#ifndef RING_H
#define RING_H

#include <stdalign.h>
#include <stdatomic.h>
#include <stddef.h>

/* Lock-free single-producer / single-consumer ring buffer of pointers.
 *
 * Exactly ONE thread may call ring_push() and exactly ONE thread may call
 * ring_pop(). With that rule no mutex is needed:
 *
 *   - only the producer writes `tail`, only the consumer writes `head`;
 *   - the producer's release store to `tail` pairs with the consumer's acquire
 *     load, so the slot contents are visible before the consumer reads them;
 *   - the consumer's release store to `head` pairs with the producer's acquire
 *     load, so a slot is not overwritten while it is still being read.
 *
 * head and tail only ever increase; (index & MASK) selects the slot, which is
 * why the capacity must be a power of two. They sit on separate cache lines so
 * the two cores do not invalidate each other's line (false sharing).
 */

#define RING_CAP 65536u /* power of two */
#define RING_MASK (RING_CAP - 1u)
#define CACHE_LINE 64

typedef struct {
    alignas(CACHE_LINE) atomic_size_t head; /* next slot to read  */
    alignas(CACHE_LINE) atomic_size_t tail; /* next slot to write */
    alignas(CACHE_LINE) void *slot[RING_CAP];
} spsc_ring_t;

_Static_assert((RING_CAP & RING_MASK) == 0, "RING_CAP must be a power of two");

/* A zero-initialised (static) ring is already empty and ready to use. */

/* 0 = queued, -1 = full. Never blocks. */
static inline int ring_push(spsc_ring_t *r, void *item) {
    size_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    size_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (t - h == RING_CAP) return -1;
    r->slot[t & RING_MASK] = item;
    atomic_store_explicit(&r->tail, t + 1, memory_order_release);
    return 0;
}

/* Approximate when the other thread is active. */
static inline size_t ring_size(spsc_ring_t *r) {
    size_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    return t >= h ? t - h : 0;
}

/* NULL = empty. Never blocks. */
static inline void *ring_pop(spsc_ring_t *r) {
    size_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (h == t) return NULL;
    void *item = r->slot[h & RING_MASK];
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
    return item;
}

#endif
