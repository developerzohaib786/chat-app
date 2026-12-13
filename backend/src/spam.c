#define _GNU_SOURCE
#include "spam.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Rabin-Karp -----------------------------------------------------------
 *
 * The hash of a window s[i..i+m) is a base-B number modulo a prime M:
 *     H = s[i]*B^(m-1) + s[i+1]*B^(m-2) + ... + s[i+m-1]   (mod M)
 * Sliding the window one byte costs O(1):
 *     H' = (H - s[i]*B^(m-1)) * B + s[i+m]                 (mod M)
 *
 * Multi-pattern version: patterns are kept sorted by (length, hash). For every
 * distinct length the text is scanned once and each window hash is looked up by
 * binary search. A hash hit is confirmed with memcmp, so a collision can never
 * cause a false positive. Expected time O(L * n * log k) for text length n,
 * k patterns and L distinct pattern lengths, instead of O(k * n * m). */

#define RK_BASE 257u
#define RK_MOD 1000000007u

typedef struct {
    size_t len;
    uint32_t hash;
    char *text;
} pattern_t;

static pattern_t *g_pat = NULL;
static size_t g_npat = 0, g_patcap = 0;

static uint32_t rk_hash(const char *s, size_t n) {
    uint64_t h = 0;
    for (size_t i = 0; i < n; i++) h = (h * RK_BASE + (unsigned char)s[i]) % RK_MOD;
    return (uint32_t)h;
}

/* Lower-cases, turns every run of punctuation/space into one space and pads both
 * ends with a space, so "FREE---Money!" becomes " free money " and a pattern can
 * only match whole words. Bytes >= 0x80 (UTF-8) are kept. Caller frees. */
static char *normalise(const char *s, size_t *len) {
    char *out = malloc(strlen(s) + 3);
    if (!out) return NULL;
    size_t n = 0;
    out[n++] = ' ';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c >= 0x80) out[n++] = (char)tolower(c);
        else if (out[n - 1] != ' ') out[n++] = ' ';
    }
    if (out[n - 1] != ' ') out[n++] = ' ';
    out[n] = '\0';
    *len = n;
    return out;
}

static int pat_cmp(const void *a, const void *b) {
    const pattern_t *x = a, *y = b;
    if (x->len != y->len) return x->len < y->len ? -1 : 1;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return 0;
}

static int add_unsorted(const char *phrase) {
    size_t n;
    char *t = normalise(phrase, &n);
    if (!t || n < 3) { /* only the padding is left */
        free(t);
        return -1;
    }
    if (g_npat == g_patcap) {
        size_t cap = g_patcap ? g_patcap * 2 : 32;
        pattern_t *p = realloc(g_pat, cap * sizeof *p);
        if (!p) { free(t); return -1; }
        g_pat = p;
        g_patcap = cap;
    }
    g_pat[g_npat++] = (pattern_t){n, rk_hash(t, n), t};
    return 0;
}

int spam_add_pattern(const char *phrase) {
    if (add_unsorted(phrase) != 0) return -1;
    qsort(g_pat, g_npat, sizeof *g_pat, pat_cmp);
    return 0;
}

int spam_load_patterns(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] != '#' && add_unsorted(line) == 0) n++;
    }
    fclose(f);
    if (g_npat) qsort(g_pat, g_npat, sizeof *g_pat, pat_cmp);
    return n;
}

void spam_clear_patterns(void) {
    for (size_t i = 0; i < g_npat; i++) free(g_pat[i].text);
    free(g_pat);
    g_pat = NULL;
    g_npat = g_patcap = 0;
}

/* Scans `text` for the patterns in [first, last), which all have length m. */
static const char *scan_length(const char *text, size_t n, size_t first, size_t last) {
    size_t m = g_pat[first].len;
    if (m > n) return NULL;

    uint64_t top = 1; /* B^(m-1) mod M, the weight of the byte that leaves */
    for (size_t i = 1; i < m; i++) top = top * RK_BASE % RK_MOD;

    uint64_t h = rk_hash(text, m);
    for (size_t i = 0;; i++) {
        size_t lo = first, hi = last; /* first pattern with hash >= h */
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (g_pat[mid].hash < h) lo = mid + 1;
            else hi = mid;
        }
        for (; lo < last && g_pat[lo].hash == h; lo++)
            if (memcmp(text + i, g_pat[lo].text, m) == 0) return g_pat[lo].text;

        if (i + m >= n) return NULL;
        h = (h + RK_MOD - (unsigned char)text[i] * top % RK_MOD) % RK_MOD;
        h = (h * RK_BASE + (unsigned char)text[i + m]) % RK_MOD;
    }
}

static const char *find_normalised(const char *text, size_t n) {
    for (size_t first = 0; first < g_npat;) {
        size_t last = first + 1;
        while (last < g_npat && g_pat[last].len == g_pat[first].len) last++;
        const char *hit = scan_length(text, n, first, last);
        if (hit) return hit;
        first = last;
    }
    return NULL;
}

const char *spam_find(const char *text) {
    if (!text || !g_npat) return NULL;
    size_t n;
    char *t = normalise(text, &n);
    if (!t) return NULL;
    const char *hit = find_normalised(t, n);
    free(t);
    return hit;
}

/* ---- timeouts ------------------------------------------------------------- */

#define USERS 8192          /* fixed size: invented user names cannot exhaust memory */
#define PROBES 8
#define HISTORY 16
#define REPEAT_WINDOW_MS 10000
#define MAX_TIMEOUT_SEC 3600
#define FORGIVE_MS 3600000 /* offences are forgotten after 1 h of quiet */

typedef struct {
    char name[64];
    long long muted_until, last_seen;
    int offences;
    struct {
        uint32_t hash;
        size_t len;
        long long at;
    } sent[HISTORY]; /* fingerprints of recent messages, circular */
    unsigned next;
} user_t;

static user_t g_users[USERS];
static int g_base_timeout = 60;
static int g_repeat_limit = 5;

void spam_configure(int base_timeout_sec, int repeat_limit) {
    g_base_timeout = base_timeout_sec > 0 ? base_timeout_sec : 60;
    g_repeat_limit = repeat_limit > HISTORY ? HISTORY : repeat_limit;
}

static user_t *user_slot(const char *name, long long now) {
    char key[sizeof g_users[0].name];
    snprintf(key, sizeof key, "%s", name);
    size_t start = rk_hash(key, strlen(key)) % USERS;
    user_t *victim = NULL;
    for (int i = 0; i < PROBES; i++) {
        user_t *u = &g_users[(start + (size_t)i) % USERS];
        if (strcmp(u->name, key) == 0) {
            if (now - u->last_seen > FORGIVE_MS && now >= u->muted_until) u->offences = 0;
            return u;
        }
        /* reuse the least recently seen slot, sparing users still timed out */
        int muted = now < u->muted_until;
        int vmuted = victim && now < victim->muted_until;
        if (!victim || (vmuted && !muted) || (vmuted == muted && u->last_seen < victim->last_seen))
            victim = u;
    }
    memset(victim, 0, sizeof *victim);
    memcpy(victim->name, key, sizeof key);
    return victim;
}

static int seconds_until(long long t, long long now) { return (int)((t - now + 999) / 1000); }

static spam_verdict_t punish(user_t *u, spam_kind_t kind, long long now) {
    int shift = u->offences < 6 ? u->offences : 6;
    long long sec = (long long)g_base_timeout << shift;
    if (sec > MAX_TIMEOUT_SEC) sec = MAX_TIMEOUT_SEC;
    u->offences++;
    u->muted_until = now + sec * 1000;
    memset(u->sent, 0, sizeof u->sent); /* start clean after the timeout */
    return (spam_verdict_t){kind, (int)sec};
}

spam_verdict_t spam_check(const char *user, const char *text, const char *extra, long long now) {
    user_t *u = user_slot(user, now);
    u->last_seen = now;
    if (now < u->muted_until)
        return (spam_verdict_t){SPAM_MUTED, seconds_until(u->muted_until, now)};

    if (spam_find(extra)) return punish(u, SPAM_PHRASE, now);
    if (!text) return (spam_verdict_t){SPAM_OK, 0};

    size_t n;
    char *t = normalise(text, &n);
    if (!t) return (spam_verdict_t){SPAM_OK, 0};
    int blocked = g_npat && find_normalised(t, n);
    uint32_t h = rk_hash(t, n); /* fingerprint of the whole message */
    free(t);
    if (blocked) return punish(u, SPAM_PHRASE, now);

    if (g_repeat_limit > 0 && n >= 3) {
        int same = 1;
        for (int i = 0; i < HISTORY; i++)
            if (u->sent[i].len == n && u->sent[i].hash == h &&
                now - u->sent[i].at <= REPEAT_WINDOW_MS)
                same++;
        if (same >= g_repeat_limit) return punish(u, SPAM_REPEAT, now);
        unsigned k = u->next++ % HISTORY;
        u->sent[k].hash = h;
        u->sent[k].len = n;
        u->sent[k].at = now;
    }
    return (spam_verdict_t){SPAM_OK, 0};
}
