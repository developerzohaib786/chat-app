#define _GNU_SOURCE
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "config.h"


#define MSG_COLS                                                              \
    "id, text, \"userName\", \"userImage\", \"userId\", \"roomId\", "          \
    "\"imageUrl\", \"videoUrl\", \"rawFileUrl\", \"replyToId\", "              \
    "\"replyToText\", to_char(\"createdAt\",'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"')"

static void set_err(char *errbuf, size_t en, const char *msg) {
    if (!errbuf || !en) return;
    snprintf(errbuf, en, "%s", msg ? msg : "unknown database error");
    /* libpq messages end with a newline */
    size_t l = strlen(errbuf);
    while (l > 0 && (errbuf[l - 1] == '\n' || errbuf[l - 1] == '\r')) errbuf[--l] = '\0';
}

static int ensure_conn(PGconn **c, char *errbuf, size_t en) {
    if (*c && PQstatus(*c) == CONNECTION_OK) return 0;
    if (*c) {
        PQreset(*c);
        if (PQstatus(*c) == CONNECTION_OK) return 0;
        PQfinish(*c);
        *c = NULL;
    }
    if (!cfg.database_url || !*cfg.database_url) {
        set_err(errbuf, en, "DATABASE_URL is not set");
        return -1;
    }
    *c = PQconnectdb(cfg.database_url);
    if (PQstatus(*c) != CONNECTION_OK) {
        set_err(errbuf, en, PQerrorMessage(*c));
        PQfinish(*c);
        *c = NULL;
        return -1;
    }
    return 0;
}

/* Runs a parameterised query. Retries once if the connection went away. */
static PGresult *run(PGconn **c, const char *sql, int n, const char *const *vals,
                     char *errbuf, size_t en) {
    for (int attempt = 0; attempt < 2; attempt++) {
        if (ensure_conn(c, errbuf, en) != 0) return NULL;
        PGresult *r = PQexecParams(*c, sql, n, NULL, vals, NULL, NULL, 0);
        ExecStatusType st = PQresultStatus(r);
        if (st == PGRES_TUPLES_OK || st == PGRES_COMMAND_OK) return r;
        if (PQstatus(*c) == CONNECTION_BAD && attempt == 0) {
            PQclear(r);
            continue; /* ensure_conn() will reset on the next loop */
        }
        set_err(errbuf, en, PQerrorMessage(*c));
        PQclear(r);
        return NULL;
    }
    return NULL;
}

static void add_str_or_null(cJSON *o, const char *k, PGresult *r, int row, int col) {
    if (PQgetisnull(r, row, col))
        cJSON_AddNullToObject(o, k);
    else
        cJSON_AddStringToObject(o, k, PQgetvalue(r, row, col));
}

static cJSON *row_to_message(PGresult *r, int row) {
    cJSON *o = cJSON_CreateObject();
    add_str_or_null(o, "id", r, row, 0);
    add_str_or_null(o, "text", r, row, 1);
    add_str_or_null(o, "userName", r, row, 2);
    add_str_or_null(o, "userImage", r, row, 3);
    add_str_or_null(o, "userId", r, row, 4);
    add_str_or_null(o, "roomId", r, row, 5);
    add_str_or_null(o, "imageUrl", r, row, 6);
    add_str_or_null(o, "videoUrl", r, row, 7);
    add_str_or_null(o, "rawFileUrl", r, row, 8);
    add_str_or_null(o, "replyToId", r, row, 9);
    add_str_or_null(o, "replyToText", r, row, 10);
    add_str_or_null(o, "createdAt", r, row, 11);
    return o;
}

int db_find_room_by_name(PGconn **c, const char *name, char id_out[64], char *errbuf, size_t en) {
    const char *v[1] = {name};
    PGresult *r = run(c, "SELECT id FROM \"Room\" WHERE name = $1 LIMIT 1", 1, v, errbuf, en);
    if (!r) return -1;
    int found = PQntuples(r) > 0;
    if (found) snprintf(id_out, 64, "%s", PQgetvalue(r, 0, 0));
    PQclear(r);
    return found;
}

int db_ensure_room(PGconn **c, const char *name, char id_out[64], char *errbuf, size_t en) {
    int f = db_find_room_by_name(c, name, id_out, errbuf, en);
    if (f != 0) return f < 0 ? -1 : 1;

    /* The id comes from the name, so two instances creating the same room at
     * the same time end up with one row. */
    char id[64];
    snprintf(id, sizeof id, "room:%.58s", name);
    const char *v[2] = {id, name};
    PGresult *r = run(c,
                      "INSERT INTO \"Room\" (id, name) VALUES ($1, $2) ON CONFLICT (id) DO NOTHING",
                      2, v, errbuf, en);
    if (!r) return -1;
    PQclear(r);
    snprintf(id_out, 64, "%s", id);
    return 1;
}

int db_insert_message(PGconn **c, const char *room_id, const db_msg_t *m, char *errbuf, size_t en) {
    char id[37];
    uuid_v4(id);
    const char *v[11] = {id,
                         m->text,
                         m->userName ? m->userName : "Anonymous",
                         m->userImage ? m->userImage : "https://avatar.iran.liara.run/public/1",
                         m->userId ? m->userId : "anonymous",
                         room_id,
                         m->imageUrl,
                         m->videoUrl,
                         m->rawFileUrl,
                         m->replyToId,
                         m->replyToText};
    PGresult *r = run(c,
                      "INSERT INTO \"Message\" (id, text, \"userName\", \"userImage\", \"userId\", "
                      "\"roomId\", \"imageUrl\", \"videoUrl\", \"rawFileUrl\", \"replyToId\", "
                      "\"replyToText\") VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11)",
                      11, v, errbuf, en);
    if (!r) return -1;
    PQclear(r);
    return 0;
}

int db_copy_messages(PGconn **c, const char *rows, size_t len, char *errbuf, size_t en) {
    if (ensure_conn(c, errbuf, en) != 0) return -1;
    PGresult *r = PQexec(*c,
                         "COPY \"Message\" (id, text, \"userName\", \"userImage\", \"userId\", "
                         "\"roomId\", \"imageUrl\", \"videoUrl\", \"rawFileUrl\", \"replyToId\", "
                         "\"replyToText\", \"createdAt\") FROM STDIN");
    int ok = PQresultStatus(r) == PGRES_COPY_IN;
    PQclear(r);
    ok = ok && PQputCopyData(*c, rows, (int)len) == 1 && PQputCopyEnd(*c, NULL) == 1;
    while (ok && (r = PQgetResult(*c))) {
        if (PQresultStatus(r) != PGRES_COMMAND_OK) ok = 0;
        PQclear(r);
    }
    if (ok) return 0;
    set_err(errbuf, en, PQerrorMessage(*c));
    if (PQstatus(*c) == CONNECTION_OK) return -2; /* the data was refused */
    PQfinish(*c);
    *c = NULL;
    return -1;
}

/* One page of 200: a room can hold millions after a load test. `before` is the
 * id of the oldest message the caller has, or empty for the newest page. Many
 * messages share a timestamp, so the id breaks the tie. The separate "<=" lets
 * the (roomId, createdAt) index skip everything newer. */
cJSON *db_messages_for_room(PGconn **c, const char *room_id, const char *before,
                            char *errbuf, size_t en) {
    const char *v[2] = {room_id, before};
    int paged = before && *before;
    PGresult *r = run(c,
                      paged ? "SELECT " MSG_COLS " FROM (SELECT * FROM \"Message\" WHERE \"roomId\" = $1 "
                              "AND \"createdAt\" <= (SELECT \"createdAt\" FROM \"Message\" WHERE id = $2) "
                              "AND (\"createdAt\", id) < (SELECT \"createdAt\", id FROM \"Message\" WHERE id = $2) "
                              "ORDER BY \"createdAt\" DESC, id DESC LIMIT 200) m "
                              "ORDER BY \"createdAt\" ASC, id ASC"
                            : "SELECT " MSG_COLS " FROM (SELECT * FROM \"Message\" WHERE \"roomId\" = $1 "
                              "ORDER BY \"createdAt\" DESC, id DESC LIMIT 200) m "
                              "ORDER BY \"createdAt\" ASC, id ASC",
                      paged ? 2 : 1, v, errbuf, en);
    if (!r) return NULL;
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < PQntuples(r); i++) cJSON_AddItemToArray(arr, row_to_message(r, i));
    PQclear(r);
    return arr;
}

/* The overlap covers rows that were committed late; the index skips the ones it
 * already has. */
cJSON *db_messages_since(PGconn **c, const char *since, char *errbuf, size_t en) {
    const char *v[1] = {since};
    PGresult *r = run(c,
                      "SELECT " MSG_COLS " FROM \"Message\" WHERE \"createdAt\" >= "
                      "coalesce(nullif($1, '')::timestamptz AT TIME ZONE 'UTC' - interval '5 minutes', "
                      "'-infinity') AND \"userId\" <> 'loadtest' ORDER BY \"createdAt\" ASC, id ASC",
                      1, v, errbuf, en);
    if (!r) return NULL;
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < PQntuples(r); i++) cJSON_AddItemToArray(arr, row_to_message(r, i));
    PQclear(r);
    return arr;
}

int db_last_message(PGconn **c, const char *room_id, cJSON **out, char *errbuf, size_t en) {
    const char *v[1] = {room_id};
    PGresult *r = run(c,
                      "SELECT " MSG_COLS " FROM \"Message\" WHERE \"roomId\" = $1 "
                      "ORDER BY \"createdAt\" DESC, id DESC LIMIT 1",
                      1, v, errbuf, en);
    if (!r) return -1;
    int found = PQntuples(r) > 0;
    if (found) *out = row_to_message(r, 0);
    PQclear(r);
    return found;
}

int db_room_info(PGconn **c, const char *room_id, cJSON **out, char *errbuf, size_t en) {
    const char *v[1] = {room_id};
    PGresult *r = run(c,
                      "SELECT r.id, r.name, to_char(r.\"createdAt\",'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"'), "
                      "(SELECT count(*) FROM \"Message\" m WHERE m.\"roomId\" = r.id) "
                      "FROM \"Room\" r WHERE r.id = $1",
                      1, v, errbuf, en);
    if (!r) return -1;
    int found = PQntuples(r) > 0;
    if (found) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", PQgetvalue(r, 0, 0));
        cJSON_AddStringToObject(o, "name", PQgetvalue(r, 0, 1));
        cJSON_AddStringToObject(o, "createdAt", PQgetvalue(r, 0, 2));
        cJSON_AddNumberToObject(o, "messageCount", atof(PQgetvalue(r, 0, 3)));
        *out = o;
    }
    PQclear(r);
    return found;
}
