/* Measures the two algorithms against the naive alternatives. `make bench`. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/invindex.h"
#include "../src/spam.h"

static double now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static void word(char *out, unsigned v) { /* 6 letters, distinct per v */
    for (int i = 0; i < 6; i++, v /= 26) out[i] = (char)('a' + v % 26);
    out[6] = '\0';
}

/* textbook O(n*m) matcher, one phrase */
static int naive(const char *t, size_t n, const char *p, size_t m) {
    for (size_t i = 0; i + m <= n; i++) {
        size_t j = 0;
        while (j < m && t[i + j] == p[j]) j++;
        if (j == m) return 1;
    }
    return 0;
}

static void bench_spam(void) {
    enum { LEN = 2000, ROUNDS = 200 };
    static char text[LEN + 1], pats[4096][16];
    srand(3);
    for (int i = 0; i < LEN; i++) text[i] = i % 7 == 6 ? ' ' : (char)('a' + rand() % 26);

    printf("\nSpam filter, %d-byte message, time per message (us)\n", LEN);
    printf("%10s %12s %14s %16s\n", "phrases", "Rabin-Karp", "naive O(nmk)", "libc strstr x k");
    for (int k = 16; k <= 4096; k *= 4) {
        spam_clear_patterns();
        for (int i = 0; i < k; i++) {
            word(pats[i], 100000000u + (unsigned)i * 977u);
            spam_add_pattern(pats[i]);
        }
        volatile size_t hits = 0;
        double t0 = now_us();
        for (int r = 0; r < ROUNDS; r++) hits += spam_find(text) != NULL;
        double t1 = now_us();
        for (int r = 0; r < ROUNDS; r++)
            for (int i = 0; i < k; i++) {
                text[0] = (char)('a' + r % 26); /* stop the compiler hoisting strstr */
                hits += strstr(text, pats[i]) != NULL;
            }
        double t2 = now_us();
        for (int r = 0; r < ROUNDS; r++)
            for (int i = 0; i < k; i++) {
                text[0] = (char)('a' + r % 26);
                hits += naive(text, LEN, pats[i], 6);
            }
        double t3 = now_us();
        printf("%10d %12.1f %14.1f %16.1f\n", k, (t1 - t0) / ROUNDS, (t3 - t2) / ROUNDS,
               (t2 - t1) / ROUNDS);
    }
}

static void bench_search(void) {
    printf("\nSearch for two words, time per query (us)\n");
    printf("%10s %16s %14s\n", "messages", "inverted index", "linear scan");
    for (int n = 1000; n <= 100000; n *= 10) {
        invindex_t *ix = index_new();
        char (*texts)[96] = malloc((size_t)n * sizeof *texts);
        srand(4);
        for (int d = 0; d < n; d++) {
            char w[10][8], id[16];
            for (int i = 0; i < 10; i++) word(w[i], (unsigned)(rand() % 2000));
            snprintf(texts[d], sizeof texts[d], "%s %s %s %s %s %s %s %s %s %s", w[0], w[1], w[2],
                     w[3], w[4], w[5], w[6], w[7], w[8], w[9]);
            snprintf(id, sizeof id, "%d", d);
            index_add(ix, &(doc_t){id, "room1", id, ""}, texts[d]);
        }
        char a[8], b[8], q[20];
        word(a, 7);
        word(b, 11);
        snprintf(q, sizeof q, "%s %s", a, b);
        const doc_t *out[50];
        volatile size_t hits = 0;
        double t0 = now_us();
        for (int r = 0; r < 100; r++) hits += index_search(ix, "room1", q, out, 50);
        double t1 = now_us();
        for (int r = 0; r < 100; r++)
            for (int d = 0; d < n; d++) hits += strstr(texts[d], a) && strstr(texts[d], b);
        double t2 = now_us();
        printf("%10d %16.1f %14.1f\n", n, (t1 - t0) / 100, (t2 - t1) / 100);
        index_free(ix);
        free(texts);
    }
}

int main(void) {
    bench_spam();
    bench_search();
    return 0;
}
