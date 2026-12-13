#define _GNU_SOURCE
#include <hiredis/hiredis.h>
#include <hiredis/hiredis_ssl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "config.h"
#include "server.h"
#include "services.h"

typedef struct {
    int tls;
    char host[256];
    int port;
    char user[128];
    char pass[256];
    int db;
} redis_url_t;

static redisSSLContext *g_ssl = NULL;
static pthread_once_t g_ssl_once = PTHREAD_ONCE_INIT;

int redis_enabled(void) { return cfg.redis_url && *cfg.redis_url; }

/* redis[s]://[user[:pass]@]host[:port][/db] */
static int parse_url(const char *url, redis_url_t *u) {
    memset(u, 0, sizeof *u);
    u->port = 6379;
    const char *p = url;
    if (strncmp(p, "rediss://", 9) == 0) { u->tls = 1; p += 9; }
    else if (strncmp(p, "redis://", 8) == 0) { p += 8; }
    else return -1;

    const char *at = strrchr(p, '@');
    const char *slash = strchr(p, '/');
    if (at && (!slash || at < slash)) {
        char cred[400];
        size_t cl = (size_t)(at - p);
        if (cl >= sizeof cred) return -1;
        memcpy(cred, p, cl);
        cred[cl] = '\0';
        char *colon = strchr(cred, ':');
        if (colon) {
            *colon = '\0';
            snprintf(u->user, sizeof u->user, "%s", cred);
            snprintf(u->pass, sizeof u->pass, "%s", colon + 1);
        } else {
            snprintf(u->pass, sizeof u->pass, "%s", cred);
        }
        p = at + 1;
    }
    char hostport[300];
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (hl == 0 || hl >= sizeof hostport) return -1;
    memcpy(hostport, p, hl);
    hostport[hl] = '\0';
    if (slash && slash[1]) u->db = atoi(slash + 1);

    char *colon = strrchr(hostport, ':');
    if (colon) {
        *colon = '\0';
        u->port = atoi(colon + 1);
    }
    snprintf(u->host, sizeof u->host, "%s", hostport);
    return 0;
}

static void ssl_init_once(void) {
    redisInitOpenSSL();
    redisSSLContextError err = REDIS_SSL_CTX_NONE;
    g_ssl = redisCreateSSLContext(NULL, cfg.redis_ca_path, NULL, NULL, NULL, &err);
    if (!g_ssl) LOGE("Redis TLS context error: %s", redisSSLContextGetError(err));
}

static redisContext *redis_open(void) {
    redis_url_t u;
    if (parse_url(cfg.redis_url, &u) != 0) {
        LOGE("REDIS_URL is not a valid redis:// or rediss:// URL");
        return NULL;
    }
    struct timeval tv = {10, 0};
    redisContext *c = redisConnectWithTimeout(u.host, u.port, tv);
    if (!c || c->err) {
        LOGE("Redis connect failed: %s", c ? c->errstr : "alloc");
        if (c) redisFree(c);
        return NULL;
    }
    if (u.tls) {
        pthread_once(&g_ssl_once, ssl_init_once);
        if (!g_ssl || redisInitiateSSLWithContext(c, g_ssl) != REDIS_OK) {
            LOGE("Redis TLS handshake failed: %s", c->errstr);
            redisFree(c);
            return NULL;
        }
    }
    redisEnableKeepAlive(c);

    redisReply *r = NULL;
    if (u.pass[0]) {
        r = u.user[0] ? redisCommand(c, "AUTH %s %s", u.user, u.pass)
                      : redisCommand(c, "AUTH %s", u.pass);
        if (!r || r->type == REDIS_REPLY_ERROR) {
            LOGE("Redis AUTH failed: %s", r ? r->str : c->errstr);
            if (r) freeReplyObject(r);
            redisFree(c);
            return NULL;
        }
        freeReplyObject(r);
    }
    if (u.db > 0) {
        r = redisCommand(c, "SELECT %d", u.db);
        if (r) freeReplyObject(r);
    }
    return c;
}

/* ---- publisher (used only by the outbound thread) ----------------------- */
static redisContext *g_pub = NULL;

/* Pipelining: all commands are written together and the replies read after, so
 * a batch costs one network round trip. Reconnects once after an error. */
int redis_publish_batch(const char *const *channels, const char *const *msgs, int n) {
    int done = 0;
    for (int attempt = 0; attempt < 2 && done < n; attempt++) {
        if (!g_pub) g_pub = redis_open();
        if (!g_pub) break;
        int sent = done;
        for (int i = done; i < n; i++, sent++)
            if (redisAppendCommand(g_pub, "PUBLISH %s %b", channels[i], msgs[i],
                                   strlen(msgs[i])) != REDIS_OK)
                break;
        while (done < sent) {
            redisReply *r = NULL;
            if (redisGetReply(g_pub, (void **)&r) != REDIS_OK) break;
            int bad = r->type == REDIS_REPLY_ERROR;
            freeReplyObject(r);
            if (bad) break;
            done++;
        }
        if (done < n) {
            LOGE("Redis PUBLISH failed: %s", g_pub->errstr);
            redisFree(g_pub);
            g_pub = NULL;
        }
    }
    return done;
}

/* ---- shared statistics (own connection: used by several threads) -------- */
#define STATS_KEY "chat:stats"

static redisContext *g_stats = NULL;
static pthread_mutex_t g_stats_mu = PTHREAD_MUTEX_INITIALIZER;

static redisReply *stats_command(const char *cmd, const char *a, const char *b) {
    if (!g_stats) g_stats = redis_open();
    if (!g_stats) return NULL;
    redisReply *r = a ? redisCommand(g_stats, cmd, STATS_KEY, a, b) : redisCommand(g_stats, cmd, STATS_KEY);
    if (!r) {
        redisFree(g_stats);
        g_stats = NULL;
    }
    return r;
}

void redis_stats_put(const char *field, const char *json) {
    pthread_mutex_lock(&g_stats_mu);
    redisReply *r = stats_command("HSET %s %s %s", field, json);
    if (r) freeReplyObject(r);
    r = stats_command("EXPIRE %s 60", NULL, NULL);
    if (r) freeReplyObject(r);
    pthread_mutex_unlock(&g_stats_mu);
}

cJSON *redis_stats_all(void) {
    cJSON *arr = cJSON_CreateArray();
    pthread_mutex_lock(&g_stats_mu);
    redisReply *r = stats_command("HVALS %s", NULL, NULL);
    if (r && r->type == REDIS_REPLY_ARRAY)
        for (size_t i = 0; i < r->elements; i++)
            cJSON_AddItemToArray(arr, cJSON_CreateString(r->element[i]->str));
    if (r) freeReplyObject(r);
    pthread_mutex_unlock(&g_stats_mu);
    return arr;
}

/* ---- subscriber thread -------------------------------------------------- */
static void *sub_thread(void *arg) {
    (void)arg;
    for (;;) {
        redisContext *c = redis_open();
        if (!c) { sleep(3); continue; }

        /* one pattern subscription covers every room */
        redisReply *s = redisCommand(c, "PSUBSCRIBE MESSAGES:*");
        int ok = s && s->type != REDIS_REPLY_ERROR;
        if (ok) LOGI("Subscribed to Redis channels MESSAGES:*");
        if (s) freeReplyObject(s);

        while (ok) {
            redisReply *r = NULL;
            if (redisGetReply(c, (void **)&r) != REDIS_OK) {
                LOGE("Redis subscriber connection lost: %s", c->errstr);
                break;
            }
            /* ["pmessage", pattern, channel, payload] */
            if (r->type == REDIS_REPLY_ARRAY && r->elements == 4 &&
                strcmp(r->element[0]->str, "pmessage") == 0) {
                int idx = room_index(r->element[2]->str + strlen("MESSAGES:"));
                /* most rooms have nobody on this instance: skip the copy */
                if (idx >= 0 && server_room_has_members(idx))
                    server_post_broadcast(idx, strdup(r->element[3]->str));
            }
            freeReplyObject(r);
        }
        redisFree(c);
        sleep(2);
    }
    return NULL;
}

void redis_start_subscriber(void) {
    if (!redis_enabled()) {
        LOGI("REDIS_URL not set: running in single-instance mode (no cross-instance fan-out)");
        return;
    }
    pthread_t t;
    pthread_create(&t, NULL, sub_thread, NULL);
    pthread_detach(t);
}
