#define _GNU_SOURCE
#include <cjson/cJSON.h>
#include <librdkafka/rdkafka.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "config.h"
#include "db.h"
#include "stats.h"
#include "services.h"

static rd_kafka_t *g_producer = NULL;
static pthread_mutex_t g_prod_mu = PTHREAD_MUTEX_INITIALIZER;

int kafka_enabled(void) { return cfg.kafka_brokers && *cfg.kafka_brokers; }

static int kset(rd_kafka_conf_t *conf, const char *k, const char *v) {
    char err[256];
    if (rd_kafka_conf_set(conf, k, v, err, sizeof err) != RD_KAFKA_CONF_OK) {
        LOGE("Kafka config %s: %s", k, err);
        return -1;
    }
    return 0;
}

static rd_kafka_conf_t *base_conf(void) {
    rd_kafka_conf_t *conf = rd_kafka_conf_new();
    int bad = kset(conf, "bootstrap.servers", cfg.kafka_brokers);
    bad |= kset(conf, "client.id", "leaderboard-sphere");

    int have_ca = cfg.kafka_ca && *cfg.kafka_ca && access(cfg.kafka_ca, R_OK) == 0;
    if (cfg.kafka_user && *cfg.kafka_user) {
        bad |= kset(conf, "security.protocol", "sasl_ssl");
        bad |= kset(conf, "sasl.mechanisms", "PLAIN");
        bad |= kset(conf, "sasl.username", cfg.kafka_user);
        bad |= kset(conf, "sasl.password", cfg.kafka_pass);
        if (have_ca) bad |= kset(conf, "ssl.ca.location", cfg.kafka_ca);
    } else if (have_ca) {
        bad |= kset(conf, "security.protocol", "ssl");
        bad |= kset(conf, "ssl.ca.location", cfg.kafka_ca);
    }
    if (bad) {
        rd_kafka_conf_destroy(conf);
        return NULL;
    }
    return conf;
}

static void dr_cb(rd_kafka_t *rk, const rd_kafka_message_t *m, void *opaque) {
    (void)rk; (void)opaque;
    if (!m->err) return;
    stats_add(STAT_FAILED, 1);
    static time_t last; /* at most one line a second */
    if (time(NULL) != last) LOGE("Kafka delivery failed: %s", rd_kafka_err2str(m->err));
    last = time(NULL);
}

int kafka_init_producer(void) {
    if (!kafka_enabled()) return -1;
    pthread_mutex_lock(&g_prod_mu);
    if (g_producer) { pthread_mutex_unlock(&g_prod_mu); return 0; }

    rd_kafka_conf_t *conf = base_conf();
    if (!conf) { pthread_mutex_unlock(&g_prod_mu); return -1; }
    rd_kafka_conf_set_dr_msg_cb(conf, dr_cb);
    kset(conf, "linger.ms", "5"); /* wait a moment to send bigger batches */
    kset(conf, "batch.num.messages", "10000");
    kset(conf, "queue.buffering.max.messages", "500000");

    char err[256];
    g_producer = rd_kafka_new(RD_KAFKA_PRODUCER, conf, err, sizeof err);
    if (!g_producer) {
        LOGE("Kafka producer init failed: %s", err);
        rd_kafka_conf_destroy(conf);
        pthread_mutex_unlock(&g_prod_mu);
        return -1;
    }
    LOGI("Kafka Producer connected");
    pthread_mutex_unlock(&g_prod_mu);
    return 0;
}

/* Keyed by room, so one room's messages stay in order in one partition. When
 * librdkafka's queue is full we wait, which in turn fills the ring and slows the
 * senders. If Kafka stays unreachable we stop waiting and count the loss. */
int kafka_produce(const char *room, const char *json) {
    if (!kafka_enabled()) return -1;
    if (kafka_init_producer() != 0) return -1;

    static int stalled = 0; /* outbound thread only */
    rd_kafka_resp_err_t e;
    for (int waited = 0;; waited += 10) {
        e = rd_kafka_producev(g_producer, RD_KAFKA_V_TOPIC(cfg.kafka_topic),
                              RD_KAFKA_V_KEY(room, strlen(room)),
                              RD_KAFKA_V_VALUE((void *)json, strlen(json)),
                              RD_KAFKA_V_MSGFLAGS(RD_KAFKA_MSG_F_COPY), RD_KAFKA_V_END);
        if (e != RD_KAFKA_RESP_ERR__QUEUE_FULL || stalled || waited >= 5000) break;
        rd_kafka_poll(g_producer, 10);
    }
    if (e != RD_KAFKA_RESP_ERR_NO_ERROR) {
        if (!stalled) LOGE("Kafka produce failed: %s", rd_kafka_err2str(e));
        stalled = 1;
        return -1;
    }
    stalled = 0;
    return 0;
}

void kafka_poll_producer(void) {
    pthread_mutex_lock(&g_prod_mu);
    if (g_producer) rd_kafka_poll(g_producer, 0);
    pthread_mutex_unlock(&g_prod_mu);
}

void kafka_flush_producer(int timeout_ms) {
    pthread_mutex_lock(&g_prod_mu);
    if (g_producer && rd_kafka_flush(g_producer, timeout_ms) != RD_KAFKA_RESP_ERR_NO_ERROR)
        LOGE("Kafka flush timed out, %d message(s) not delivered", rd_kafka_outq_len(g_producer));
    pthread_mutex_unlock(&g_prod_mu);
}

/* ---- consumer ---------------------------------------------------------- */

#define SAVE_BATCH 2000

static atomic_int g_consumer_stop;
static pthread_t g_consumer;
static int g_consumer_running = 0;

static void ensure_topic(void) {
    rd_kafka_conf_t *conf = base_conf();
    if (!conf) return;
    char err[256];
    rd_kafka_t *admin = rd_kafka_new(RD_KAFKA_PRODUCER, conf, err, sizeof err);
    if (!admin) {
        LOGE("Kafka admin init failed: %s", err);
        rd_kafka_conf_destroy(conf);
        return;
    }
    rd_kafka_NewTopic_t *nt = rd_kafka_NewTopic_new(
        cfg.kafka_topic, cfg.kafka_partitions, cfg.kafka_replication, err, sizeof err);
    if (!nt) {
        LOGE("Kafka NewTopic: %s", err);
        rd_kafka_destroy(admin);
        return;
    }
    rd_kafka_queue_t *q = rd_kafka_queue_new(admin);
    rd_kafka_CreateTopics(admin, &nt, 1, NULL, q);
    rd_kafka_NewTopic_destroy(nt);

    rd_kafka_event_t *ev = rd_kafka_queue_poll(q, 30000);
    if (!ev) {
        LOGE("Error creating topic: timed out");
    } else {
        const rd_kafka_CreateTopics_result_t *res = rd_kafka_event_CreateTopics_result(ev);
        size_t cnt = 0;
        const rd_kafka_topic_result_t **tr =
            res ? rd_kafka_CreateTopics_result_topics(res, &cnt) : NULL;
        if (rd_kafka_event_error(ev)) {
            LOGE("Error creating topic: %s", rd_kafka_event_error_string(ev));
        } else if (tr && cnt > 0) {
            rd_kafka_resp_err_t te = rd_kafka_topic_result_error(tr[0]);
            if (te == RD_KAFKA_RESP_ERR_NO_ERROR)
                LOGI("%s topic created", cfg.kafka_topic);
            else if (te != RD_KAFKA_RESP_ERR_TOPIC_ALREADY_EXISTS)
                LOGE("Error creating topic: %s", rd_kafka_topic_result_error_string(tr[0]));
        }
        rd_kafka_event_destroy(ev);
    }
    rd_kafka_queue_destroy(q);
    rd_kafka_destroy(admin);
}

/* JS-style "||": empty string counts as missing. */
static const char *opt_str(const cJSON *o, const char *k) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, k);
    return (cJSON_IsString(it) && it->valuestring && *it->valuestring) ? it->valuestring : NULL;
}

/* A parsed Kafka message. The strings point into `json`. */
typedef struct {
    cJSON *json;
    const char *room;
    db_msg_t m;
    long long at_ms;
} row_t;

/* 0 = usable, -1 = poison message (dropped, retrying would not help) */
static int parse_row(const rd_kafka_message_t *k, row_t *row) {
    cJSON *j = cJSON_ParseWithLength(k->payload, k->len);
    const char *text = opt_str(j, "message");
    const char *room = opt_str(j, "room");
    if (!text || !room) {
        LOGE("Invalid message from Kafka: %.*s", (int)(k->len < 200 ? k->len : 200),
             (const char *)k->payload);
        cJSON_Delete(j);
        return -1;
    }
    int64_t ts = rd_kafka_message_timestamp(k, NULL); /* when it was sent */
    *row = (row_t){j, room, {
        .text = text,
        .userName = opt_str(j, "userName"),
        .userImage = opt_str(j, "userImage"),
        .userId = opt_str(j, "userId"),
        .imageUrl = opt_str(j, "imageUrl"),
        .videoUrl = opt_str(j, "videoUrl"),
        .rawFileUrl = opt_str(j, "rawFileUrl"),
        .replyToId = opt_str(j, "replyToId"),
        .replyToText = opt_str(j, "replyToText"),
    }, ts > 0 ? ts : wall_ms()};
    return 0;
}

/* Room name -> id, looked up once per room. */
static int room_id_for(PGconn **db, const char *name, char id[64], char *err, size_t en) {
    static char cache[MAX_ROOMS][64]; /* consumer thread only */
    int i = room_index(name);
    if (i >= 0 && cache[i][0]) {
        memcpy(id, cache[i], 64);
        return 0;
    }
    if (db_ensure_room(db, name, id, err, en) != 1) return -1;
    if (i >= 0) memcpy(cache[i], id, 64);
    return 0;
}

typedef struct {
    uint8_t *p;
    size_t len, cap;
} text_t;

static void put(text_t *t, const char *s, size_t n) {
    buf_reserve(&t->p, &t->cap, t->len + n);
    memcpy(t->p + t->len, s, n);
    t->len += n;
}

/* One column in COPY's text format; NULL is written as \N. */
static void field(text_t *t, const char *s, char end) {
    if (!s) put(t, "\\N", 2);
    else
        for (; *s; s++) {
            if (*s == '\\') put(t, "\\\\", 2);
            else if (*s == '\t') put(t, "\\t", 2);
            else if (*s == '\n') put(t, "\\n", 2);
            else if (*s == '\r') put(t, "\\r", 2);
            else put(t, s, 1);
        }
    put(t, &end, 1);
}

/* Writes all rows with a single COPY, far faster than one INSERT each.
 * Returns 0 when done, -1 if the database is unavailable (try again). */
static int save_rows(PGconn **db, const row_t *rows, int n) {
    static text_t t;
    char err[512] = "", room_id[64], id[37], at[40];
    t.len = 0;
    for (int i = 0; i < n; i++) {
        const db_msg_t *m = &rows[i].m;
        if (room_id_for(db, rows[i].room, room_id, err, sizeof err) != 0) goto unavailable;
        uuid_v4(id);
        time_t sec = (time_t)(rows[i].at_ms / 1000);
        struct tm tm;
        gmtime_r(&sec, &tm);
        size_t l = strftime(at, sizeof at, "%Y-%m-%d %H:%M:%S", &tm);
        snprintf(at + l, sizeof at - l, ".%03d", (int)(rows[i].at_ms % 1000));

        field(&t, id, '\t');
        field(&t, m->text, '\t');
        field(&t, m->userName ? m->userName : "Anonymous", '\t');
        field(&t, m->userImage ? m->userImage : "https://avatar.iran.liara.run/public/1", '\t');
        field(&t, m->userId ? m->userId : "anonymous", '\t');
        field(&t, room_id, '\t');
        field(&t, m->imageUrl, '\t');
        field(&t, m->videoUrl, '\t');
        field(&t, m->rawFileUrl, '\t');
        field(&t, m->replyToId, '\t');
        field(&t, m->replyToText, '\t');
        field(&t, at, '\n');
    }

    int rc = db_copy_messages(db, (const char *)t.p, t.len, err, sizeof err);
    if (rc == 0) {
        stats_add(STAT_SAVED, (unsigned long long)n);
        return 0;
    }
    if (rc == -1) goto unavailable;

    /* one bad row rejects the whole COPY: insert singly and skip the bad one */
    LOGE("Batch insert rejected: %s", err);
    for (int i = 0; i < n; i++) {
        if (room_id_for(db, rows[i].room, room_id, err, sizeof err) == 0 &&
            db_insert_message(db, room_id, &rows[i].m, err, sizeof err) == 0)
            stats_add(STAT_SAVED, 1);
        else
            LOGE("Message not saved: %s", err);
    }
    return 0;

unavailable:
    LOGE("Database unavailable: %s", err);
    return -1;
}

static void *consumer_thread(void *arg) {
    (void)arg;
    LOGI("Starting Kafka consumer...");
    ensure_topic();

    rd_kafka_conf_t *conf = base_conf();
    if (!conf) return NULL;
    kset(conf, "group.id", cfg.kafka_group);
    kset(conf, "session.timeout.ms", "30000");
    kset(conf, "heartbeat.interval.ms", "3000");
    kset(conf, "auto.offset.reset", "latest"); /* fromBeginning: false */
    kset(conf, "enable.auto.commit", "true");
    /* commit only offsets we store after the message has been handled */
    kset(conf, "enable.auto.offset.store", "false");

    char err[256];
    rd_kafka_t *rk = rd_kafka_new(RD_KAFKA_CONSUMER, conf, err, sizeof err);
    if (!rk) {
        LOGE("Failed to start Kafka consumer: %s", err);
        rd_kafka_conf_destroy(conf);
        return NULL;
    }
    rd_kafka_poll_set_consumer(rk);

    rd_kafka_topic_partition_list_t *tl = rd_kafka_topic_partition_list_new(1);
    rd_kafka_topic_partition_list_add(tl, cfg.kafka_topic, RD_KAFKA_PARTITION_UA);
    rd_kafka_resp_err_t se = rd_kafka_subscribe(rk, tl);
    rd_kafka_topic_partition_list_destroy(tl);
    if (se) {
        LOGE("Kafka subscribe failed: %s", rd_kafka_err2str(se));
        rd_kafka_destroy(rk);
        return NULL;
    }
    LOGI("Kafka consumer is now listening for messages...");

    PGconn *db = NULL;
    static rd_kafka_message_t *batch[SAVE_BATCH];
    static row_t rows[SAVE_BATCH];
    while (!atomic_load(&g_consumer_stop)) {
        /* wait for one message, then take whatever else is already there */
        int n = 0, nrows = 0;
        rd_kafka_message_t *m = rd_kafka_consumer_poll(rk, 1000);
        while (m) {
            if (m->err) {
                if (m->err != RD_KAFKA_RESP_ERR__PARTITION_EOF)
                    LOGE("Kafka consumer error: %s", rd_kafka_message_errstr(m));
                rd_kafka_message_destroy(m);
            } else {
                batch[n++] = m;
                if (m->payload && parse_row(m, &rows[nrows]) == 0) nrows++;
            }
            m = n < SAVE_BATCH ? rd_kafka_consumer_poll(rk, n ? 5 : 0) : NULL;
        }
        if (!n) continue;

        /* Kafka keeps the backlog, so wait for the database as long as needed */
        int saved = 0;
        while (!(saved = !nrows || save_rows(&db, rows, nrows) == 0) &&
               !atomic_load(&g_consumer_stop))
            sleep(2);
        if (saved && cfg.log_messages) LOGI("[Kafka Consumer] saved %d message(s)", nrows);

        for (int i = 0; i < n; i++) {
            if (saved) rd_kafka_offset_store_message(batch[i]); /* else redelivered */
            rd_kafka_message_destroy(batch[i]);
        }
        for (int i = 0; i < nrows; i++) cJSON_Delete(rows[i].json);
    }
    rd_kafka_consumer_close(rk); /* commits offsets, leaves the group */
    rd_kafka_destroy(rk);
    if (db) PQfinish(db);
    return NULL;
}

void kafka_start_consumer(void) {
    if (!kafka_enabled()) {
        LOGI("KAFKA_BROKERS not set: Kafka disabled, messages will NOT be persisted");
        return;
    }
    if (pthread_create(&g_consumer, NULL, consumer_thread, NULL) == 0) g_consumer_running = 1;
}

void kafka_stop_consumer(void) {
    if (!g_consumer_running) return;
    atomic_store(&g_consumer_stop, 1);
    pthread_join(g_consumer, NULL);
    g_consumer_running = 0;
}
