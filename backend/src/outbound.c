#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "affinity.h"
#include "common.h"
#include "config.h"
#include "ring.h"
#include "server.h"
#include "services.h"
#include "stats.h"

/* The Node service awaits Redis PUBLISH and then Kafka send inside the socket
 * handler. Doing a network round trip inside our epoll loop would stall every
 * connection, so the I/O thread hands the message to this Kafka producer thread
 * through a lock-free ring, and this thread does the work, preserving the same
 * order: Redis first, then Kafka.
 *
 * Producer of the ring: the I/O thread (only caller of outbound_publish).
 * Consumer of the ring: the outbound thread.
 *
 * The ring itself never blocks. The semaphore only lets the consumer sleep
 * while the ring is empty; its count equals the number of queued items (glibc
 * implements it with a futex, so sem_post costs no system call when nobody is
 * waiting). */

#define SHUTDOWN_DRAIN_MS 5000
#define BATCH 256

typedef struct {
    int room;
    char json[];
} ob_t;

static spsc_ring_t ring;
static sem_t items;
static atomic_int stopping;
static pthread_t thread;
static unsigned long long dropped; /* touched by the I/O thread only */

void outbound_publish(int room_idx, const char *json) {
    size_t n = strlen(json) + 1;
    ob_t *o = malloc(sizeof *o + n);
    if (!o) return;
    o->room = room_idx;
    memcpy(o->json, json, n);
    if (ring_push(&ring, o) != 0) {
        /* Backpressure: the network thread must never wait for Kafka/Redis. */
        free(o);
        stats_add(STAT_FAILED, 1);
        if (dropped++ % 1000 == 0)
            LOGE("Outbound ring full (%u entries), dropped %llu message(s)", RING_CAP, dropped);
        return;
    }
    sem_post(&items);
}

size_t outbound_backlog(void) { return ring_size(&ring); }

/* The margin of a quarter of the ring is far more than one read can produce. */
int outbound_congested(void) { return ring_size(&ring) > RING_CAP / 4 * 3; }

/* Takes up to BATCH messages off the ring: one Redis round trip for all of
 * them, and Kafka groups them into few requests. Returns how many. */
static int deliver_batch(void) {
    ob_t *o[BATCH];
    int n = 0;
    while (n < BATCH && (o[n] = ring_pop(&ring))) n++;
    if (!n) return 0;

    if (redis_enabled()) {
        static char names[BATCH][80];
        const char *channel[BATCH], *msg[BATCH];
        for (int i = 0; i < n; i++) {
            snprintf(names[i], sizeof names[i], "MESSAGES:%s", cfg.rooms[o[i]->room]);
            channel[i] = names[i];
            msg[i] = o[i]->json;
        }
        stats_add(STAT_PUBLISHED, (unsigned long long)redis_publish_batch(channel, msg, n));
    } else {
        /* single-instance mode: deliver straight to local sockets */
        for (int i = 0; i < n; i++)
            if (server_room_has_members(o[i]->room))
                server_post_broadcast(o[i]->room, strdup(o[i]->json));
    }

    for (int i = 0; i < n; i++) {
        if (kafka_enabled()) {
            if (kafka_produce(cfg.rooms[o[i]->room], o[i]->json) == 0) stats_add(STAT_QUEUED, 1);
            else stats_add(STAT_FAILED, 1);
        }
        free(o[i]);
    }
    return n;
}

/* Waits up to 500 ms so delivery reports are served while idle. */
static int wait_for_item(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 500 * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return sem_timedwait(&items, &ts);
}

static void *run(void *arg) {
    (void)arg;
    thread_setup("kafka-producer", CPU_SLOT_OUTBOUND);
    long long deadline = 0, next_stats = 0;
    for (;;) {
        if (mono_ms() >= next_stats) {
            next_stats = mono_ms() + 1000;
            stats_publish();
        }
        int woken = wait_for_item() == 0;
        kafka_poll_producer();

        if (atomic_load(&stopping)) {
            /* Drain what is left, but do not hang shutdown on a dead broker. */
            if (!deadline) deadline = mono_ms() + SHUTDOWN_DRAIN_MS;
            while (mono_ms() < deadline && deliver_batch() > 0) {}
            break;
        }
        if (!woken) continue;

        /* keep the semaphore count in step with what the batch removed */
        for (int n = deliver_batch(); n > 1; n--) sem_trywait(&items);
    }
    kafka_flush_producer(SHUTDOWN_DRAIN_MS);
    return NULL;
}

void outbound_start(void) {
    sem_init(&items, 0, 0);
    int rc = pthread_create(&thread, NULL, run, NULL);
    if (rc != 0) {
        LOGE("Cannot start outbound thread: %s", strerror(rc));
        exit(1);
    }
}

void outbound_stop(void) {
    atomic_store(&stopping, 1);
    sem_post(&items);
    pthread_join(thread, NULL);
}
