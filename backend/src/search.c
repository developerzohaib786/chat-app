#define _GNU_SOURCE
#include "search.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "common.h"
#include "db.h"
#include "invindex.h"

/* PostgreSQL stays the source of truth. Before each search the index pulls the
 * rows added since the last one, so it also sees messages saved by other
 * instances of the service, and it is rebuilt by itself after a restart.
 *
 * g_sync_mu  : only one worker refreshes at a time.
 * g_index_lk : many concurrent searches (readers) or one update (writer). */

static pthread_mutex_t g_sync_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_index_lk = PTHREAD_RWLOCK_INITIALIZER;
static invindex_t *g_index = NULL;
static char g_newest[32] = ""; /* createdAt of the newest indexed row */

static int refresh(PGconn **db, char *errbuf, size_t en) {
    pthread_mutex_lock(&g_sync_mu);
    /* the database query runs without the index lock, so searches continue */
    cJSON *rows = db_messages_since(db, g_newest, errbuf, en);
    if (!rows) {
        pthread_mutex_unlock(&g_sync_mu);
        return -1;
    }

    size_t added = 0;
    pthread_rwlock_wrlock(&g_index_lk);
    if (!g_index) g_index = index_new();
    cJSON *m;
    cJSON_ArrayForEach(m, rows) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "id"));
        const char *room = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "roomId"));
        const char *at = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "createdAt"));
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "text"));
        if (!id || !room || !at || !text) continue;
        char *json = cJSON_PrintUnformatted(m);
        if (!json) continue;
        added += (size_t)index_add(g_index, &(doc_t){id, room, at, json}, text);
        free(json);
        snprintf(g_newest, sizeof g_newest, "%s", at); /* rows are in time order */
    }
    if (added)
        LOGI("Search index: +%zu message(s), %zu indexed, %zu distinct words", added,
             index_docs(g_index), index_terms(g_index));
    pthread_rwlock_unlock(&g_index_lk);
    pthread_mutex_unlock(&g_sync_mu);
    cJSON_Delete(rows);
    return 0;
}

cJSON *search_messages(PGconn **db, const char *room_id, const char *query, size_t limit,
                       size_t *total, char *errbuf, size_t en) {
    if (refresh(db, errbuf, en) != 0) return NULL;

    const doc_t **hits = xrealloc(NULL, limit * sizeof *hits);
    cJSON *arr = cJSON_CreateArray();
    pthread_rwlock_rdlock(&g_index_lk);
    *total = index_search(g_index, room_id, query, hits, limit);
    for (size_t i = 0; i < *total && i < limit; i++)
        cJSON_AddItemToArray(arr, cJSON_Parse(hits[i]->payload));
    pthread_rwlock_unlock(&g_index_lk);
    free(hits);
    return arr;
}
