#ifndef INVINDEX_H
#define INVINDEX_H

#include <stddef.h>

/* In-memory inverted index: word -> sorted list of the documents containing it.
 * Not thread-safe; search.c guards it with a read-write lock. Several threads
 * may call index_search() at once as long as none calls index_add(). */

typedef struct invindex invindex_t;

typedef struct {
    const char *id, *room, *created; /* created: ISO-8601, sorts as text */
    const char *payload;             /* returned as is by searches */
} doc_t;

invindex_t *index_new(void);
void index_free(invindex_t *ix);

/* Indexes `text` under a new document. The strings are copied.
 * Returns 1 if added, 0 if a document with this id is already indexed. */
int index_add(invindex_t *ix, const doc_t *doc, const char *text);

/* Documents of `room` containing every word of `query`, newest first.
 * Writes at most `max` of them to out; returns the total number of matches. */
size_t index_search(const invindex_t *ix, const char *room, const char *query,
                    const doc_t **out, size_t max);

size_t index_docs(const invindex_t *ix);
size_t index_terms(const invindex_t *ix);

#endif
