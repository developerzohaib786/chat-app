#define _GNU_SOURCE
#include "stats.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

#include "common.h"
#include "config.h"
#include "services.h"

#define STALE_MS 5000 /* an instance that stops reporting disappears */

static atomic_ullong g_counter[STAT_COUNT];
static atomic_ullong g_room[MAX_ROOMS];
static const char *const NAME[STAT_COUNT] = {"received", "blocked", "published",
                                             "queued",   "saved",   "failed"};

void stats_add(int which, unsigned long long n) {
    atomic_fetch_add_explicit(&g_counter[which], n, memory_order_relaxed);
}

void stats_room(int idx) { atomic_fetch_add_explicit(&g_room[idx], 1, memory_order_relaxed); }

static const char *instance_id(void) {
    static _Thread_local char host[64];
    if (!host[0] && gethostname(host, sizeof host - 1) != 0) host[0] = '?';
    return host;
}

static cJSON *local_snapshot(void) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", instance_id());
    cJSON_AddNumberToObject(o, "at", (double)wall_ms());
    for (int i = 0; i < STAT_COUNT; i++)
        cJSON_AddNumberToObject(o, NAME[i], (double)atomic_load(&g_counter[i]));
    cJSON_AddNumberToObject(o, "backlog", (double)outbound_backlog());
    cJSON *rooms = cJSON_AddArrayToObject(o, "rooms");
    for (int i = 0; i < cfg.nrooms; i++)
        cJSON_AddItemToArray(rooms, cJSON_CreateNumber((double)atomic_load(&g_room[i])));
    return o;
}

void stats_publish(void) {
    if (!redis_enabled()) return;
    cJSON *o = local_snapshot();
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (json) redis_stats_put(instance_id(), json);
    free(json);
}

cJSON *stats_instances(void) {
    cJSON *all = redis_enabled() ? redis_stats_all() : NULL;
    cJSON *out = cJSON_CreateArray();
    long long now = wall_ms();
    cJSON *it;
    cJSON_ArrayForEach(it, all) {
        cJSON *o = cJSON_Parse(cJSON_GetStringValue(it));
        const cJSON *at = cJSON_GetObjectItemCaseSensitive(o, "at");
        if (cJSON_IsNumber(at) && now - (long long)at->valuedouble < STALE_MS)
            cJSON_AddItemToArray(out, o);
        else
            cJSON_Delete(o);
    }
    cJSON_Delete(all);
    if (cJSON_GetArraySize(out) == 0) cJSON_AddItemToArray(out, local_snapshot());
    return out;
}
