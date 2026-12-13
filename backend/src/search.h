#ifndef SEARCH_H
#define SEARCH_H

#include <cjson/cJSON.h>
#include <libpq-fe.h>
#include <stddef.h>

/* Message search over the inverted index. Safe to call from any worker thread.
 * Returns a JSON array (newest first, at most `limit`) and sets *total to the
 * number of matches, or NULL with a message in errbuf. */
cJSON *search_messages(PGconn **db, const char *room_id, const char *query, size_t limit,
                       size_t *total, char *errbuf, size_t en);

#endif
