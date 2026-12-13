#define _GNU_SOURCE
#include "invindex.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TERM 64
#define MAX_QUERY_TERMS 16

/* ---- hash map: string -> entry, separate chaining, doubles at load 1 ------ */

typedef struct entry {
    struct entry *next;
    uint32_t hash;
    uint32_t *docs; /* posting list, ascending (used by the term map only) */
    size_t n, cap;
    char key[];
} entry_t;

typedef struct {
    entry_t **bucket;
    size_t nbuckets, count;
} map_t;

struct invindex {
    map_t terms; /* word -> posting list */
    map_t ids;   /* document id -> nothing: used to skip duplicates */
    doc_t *docs;
    size_t ndocs, dcap;
};

static void *xalloc(void *p, size_t n) {
    void *r = realloc(p, n);
    if (!r) abort();
    return r;
}

static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static entry_t *map_get(const map_t *m, const char *key) {
    if (!m->nbuckets) return NULL;
    uint32_t h = fnv1a(key);
    for (entry_t *e = m->bucket[h & (m->nbuckets - 1)]; e; e = e->next)
        if (e->hash == h && strcmp(e->key, key) == 0) return e;
    return NULL;
}

static void map_grow(map_t *m) {
    size_t nb = m->nbuckets ? m->nbuckets * 2 : 1024;
    entry_t **b = calloc(nb, sizeof *b);
    if (!b) abort();
    for (size_t i = 0; i < m->nbuckets; i++)
        for (entry_t *e = m->bucket[i], *next; e; e = next) {
            next = e->next;
            e->next = b[e->hash & (nb - 1)];
            b[e->hash & (nb - 1)] = e;
        }
    free(m->bucket);
    m->bucket = b;
    m->nbuckets = nb;
}

/* Finds or creates the entry for key. */
static entry_t *map_put(map_t *m, const char *key, int *created) {
    entry_t *e = map_get(m, key);
    *created = !e;
    if (e) return e;
    if (m->count >= m->nbuckets) map_grow(m);
    size_t len = strlen(key) + 1;
    e = calloc(1, sizeof *e + len);
    if (!e) abort();
    memcpy(e->key, key, len);
    e->hash = fnv1a(key);
    e->next = m->bucket[e->hash & (m->nbuckets - 1)];
    m->bucket[e->hash & (m->nbuckets - 1)] = e;
    m->count++;
    return e;
}

static void map_free(map_t *m) {
    for (size_t i = 0; i < m->nbuckets; i++)
        for (entry_t *e = m->bucket[i], *next; e; e = next) {
            next = e->next;
            free(e->docs);
            free(e);
        }
    free(m->bucket);
}

/* ---- tokenizer ------------------------------------------------------------ */

/* Copies the next word at *s, lower-cased, into out. A word is a run of ASCII
 * letters/digits or UTF-8 bytes. Returns 0 at the end of the string. */
static int next_term(const char **s, char out[MAX_TERM]) {
    const unsigned char *p = (const unsigned char *)*s;
    while (*p && !(isalnum(*p) || *p >= 0x80)) p++;
    if (!*p) return 0;
    size_t n = 0;
    for (; *p && (isalnum(*p) || *p >= 0x80); p++)
        if (n < MAX_TERM - 1) out[n++] = (char)tolower(*p);
    out[n] = '\0';
    *s = (const char *)p;
    return 1;
}

/* ---- index ---------------------------------------------------------------- */

invindex_t *index_new(void) { return calloc(1, sizeof(invindex_t)); }

void index_free(invindex_t *ix) {
    if (!ix) return;
    for (size_t i = 0; i < ix->ndocs; i++) {
        free((char *)ix->docs[i].id);
        free((char *)ix->docs[i].room);
        free((char *)ix->docs[i].created);
        free((char *)ix->docs[i].payload);
    }
    free(ix->docs);
    map_free(&ix->terms);
    map_free(&ix->ids);
    free(ix);
}

size_t index_docs(const invindex_t *ix) { return ix->ndocs; }
size_t index_terms(const invindex_t *ix) { return ix->terms.count; }

/* O(T) expected for a text of T bytes. Document numbers only grow, so every
 * posting list stays sorted by simply appending. */
int index_add(invindex_t *ix, const doc_t *doc, const char *text) {
    int created;
    map_put(&ix->ids, doc->id, &created);
    if (!created) return 0;

    if (ix->ndocs == ix->dcap) {
        ix->dcap = ix->dcap ? ix->dcap * 2 : 256;
        ix->docs = xalloc(ix->docs, ix->dcap * sizeof *ix->docs);
    }
    uint32_t num = (uint32_t)ix->ndocs;
    ix->docs[ix->ndocs++] = (doc_t){strdup(doc->id), strdup(doc->room), strdup(doc->created),
                                    strdup(doc->payload)};

    char term[MAX_TERM];
    while (next_term(&text, term)) {
        entry_t *e = map_put(&ix->terms, term, &created);
        if (e->n && e->docs[e->n - 1] == num) continue; /* word repeated in this doc */
        if (e->n == e->cap) {
            e->cap = e->cap ? e->cap * 2 : 4;
            e->docs = xalloc(e->docs, e->cap * sizeof *e->docs);
        }
        e->docs[e->n++] = num;
    }
    return 1;
}

/* First position >= from with a[pos] >= x: gallop, then binary search. Costs
 * O(log gap), so intersecting a short list with a long one is cheap. */
static size_t gallop(const uint32_t *a, size_t n, size_t from, uint32_t x) {
    size_t step = 1, hi = from;
    while (hi < n && a[hi] < x) {
        from = hi + 1;
        hi += step;
        step *= 2;
    }
    if (hi > n) hi = n;
    while (from < hi) {
        size_t mid = from + (hi - from) / 2;
        if (a[mid] < x) from = mid + 1;
        else hi = mid;
    }
    return from;
}

static int by_size(const void *a, const void *b) {
    size_t x = (*(entry_t *const *)a)->n, y = (*(entry_t *const *)b)->n;
    return x < y ? -1 : x > y;
}

static int newest_first(const void *a, const void *b) {
    const doc_t *x = *(const doc_t *const *)a, *y = *(const doc_t *const *)b;
    int c = strcmp(y->created, x->created);
    return c ? c : (x < y) - (x > y);
}

size_t index_search(const invindex_t *ix, const char *room, const char *query,
                    const doc_t **out, size_t max) {
    entry_t *list[MAX_QUERY_TERMS];
    size_t pos[MAX_QUERY_TERMS] = {0};
    size_t k = 0;
    char term[MAX_TERM];
    while (k < MAX_QUERY_TERMS && next_term(&query, term)) {
        list[k] = map_get(&ix->terms, term);
        if (!list[k]) return 0; /* a word nobody wrote: no document can match */
        k++;
    }
    if (!k) return 0;

    /* Intersect starting from the rarest word: the work is bounded by the
     * shortest list, not the longest. */
    qsort(list, k, sizeof *list, by_size);

    const doc_t **hit = xalloc(NULL, list[0]->n * sizeof *hit);
    size_t nhit = 0;
    for (size_t i = 0; i < list[0]->n; i++) {
        uint32_t d = list[0]->docs[i];
        size_t t = 1;
        for (; t < k; t++) {
            pos[t] = gallop(list[t]->docs, list[t]->n, pos[t], d);
            if (pos[t] == list[t]->n || list[t]->docs[pos[t]] != d) break;
        }
        if (t == k && strcmp(ix->docs[d].room, room) == 0) hit[nhit++] = &ix->docs[d];
    }
    qsort(hit, nhit, sizeof *hit, newest_first);
    for (size_t i = 0; i < nhit && i < max; i++) out[i] = hit[i];
    free(hit);
    return nhit;
}
