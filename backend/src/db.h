#ifndef DB_H
#define DB_H

#include <cjson/cJSON.h>
#include <libpq-fe.h>

/* Every call takes a PGconn** owned by the calling thread. The connection is
 * opened lazily and transparently re-established if it drops. */

typedef struct {
    const char *text, *userName, *userImage, *userId;
    const char *imageUrl, *videoUrl, *rawFileUrl, *replyToId, *replyToText;
} db_msg_t;

/* 1 = found, 0 = not found, -1 = error (message in errbuf) */
int db_find_room_by_name(PGconn **c, const char *name, char id_out[64], char *errbuf, size_t en);
int db_ensure_room(PGconn **c, const char *name, char id_out[64], char *errbuf, size_t en);
int db_insert_message(PGconn **c, const char *room_id, const db_msg_t *m, char *errbuf, size_t en);

/* Bulk insert, rows in COPY text format. 0 = stored, -1 = database unavailable,
 * -2 = the data was rejected. */
int db_copy_messages(PGconn **c, const char *rows, size_t len, char *errbuf, size_t en);

/* Messages created at or after `since` minus a 5 min overlap (all if since is
 * empty), oldest first, without load-test traffic. NULL on error. */
cJSON *db_messages_since(PGconn **c, const char *since, char *errbuf, size_t en);
/* Returns a JSON array of message objects, or NULL on error. */
cJSON *db_messages_for_room(PGconn **c, const char *room_id, const char *before, char *errbuf, size_t en);
/* 1 = found (*out set), 0 = none, -1 = error */
int db_last_message(PGconn **c, const char *room_id, cJSON **out, char *errbuf, size_t en);
int db_room_info(PGconn **c, const char *room_id, cJSON **out, char *errbuf, size_t en);

#endif
