#ifndef STATS_H
#define STATS_H

#include <cjson/cJSON.h>

/* Pipeline counters. Updated with relaxed atomics from any thread. */
enum {
    STAT_RECEIVED,  /* accepted from clients              */
    STAT_BLOCKED,   /* rejected by the spam filter        */
    STAT_PUBLISHED, /* published to Redis                 */
    STAT_QUEUED,    /* handed to Kafka                    */
    STAT_SAVED,     /* written to PostgreSQL              */
    STAT_FAILED,    /* lost: queue full or Kafka error    */
    STAT_COUNT
};

void stats_add(int which, unsigned long long n);
void stats_room(int room_idx); /* one accepted message for this room */

/* Shares this instance's counters through Redis; call about once a second. */
void stats_publish(void);
/* One object per live instance (from Redis, or just this one). Caller owns it. */
cJSON *stats_instances(void);

#endif
