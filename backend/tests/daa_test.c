/* Unit tests for Rabin-Karp spam detection and the inverted index, checked
 * against brute force. Run with `make test`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/invindex.h"
#include "../src/spam.h"

static int failures = 0;
#define CHECK(x)                                                     \
    do {                                                             \
        if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } \
    } while (0)

static void test_rabin_karp(void) {
    spam_add_pattern("free money");
    spam_add_pattern("bit.ly");
    spam_add_pattern("winner");
    CHECK(spam_add_pattern("!!!") == -1);

    CHECK(spam_find("Get FREE---Money now"));
    CHECK(spam_find("free money"));
    CHECK(spam_find("see http://bit.ly/x1"));
    CHECK(spam_find("you are a WINNER!"));
    CHECK(!spam_find("carefree moneybags"));
    CHECK(!spam_find("winners circle"));
    CHECK(!spam_find(""));
    CHECK(!spam_find("free the money"));
    spam_clear_patterns();

    /* random texts and patterns over a tiny alphabet, against strstr */
    srand(1);
    for (int round = 0; round < 20000; round++) {
        char text[64], pat[8], padded_t[70], padded_p[12];
        int n = rand() % 60, m = 1 + rand() % 5;
        for (int i = 0; i < n; i++) text[i] = "ab "[rand() % 3];
        for (int i = 0; i < m; i++) pat[i] = "ab"[rand() % 2];
        text[n] = pat[m] = '\0';
        /* normalise by hand: single spaces, padded */
        int k = 0;
        padded_t[k++] = ' ';
        for (int i = 0; i < n; i++)
            if (text[i] != ' ' || padded_t[k - 1] != ' ') padded_t[k++] = text[i];
        if (padded_t[k - 1] != ' ') padded_t[k++] = ' ';
        padded_t[k] = '\0';
        snprintf(padded_p, sizeof padded_p, " %s ", pat);

        spam_add_pattern(pat);
        CHECK(!spam_find(text) == !strstr(padded_t, padded_p));
        spam_clear_patterns();
        if (failures) return;
    }
}

static void test_timeouts(void) {
    spam_add_pattern("free money");
    spam_configure(60, 3);

    spam_verdict_t v = spam_check("u1", "free money", NULL, 1000);
    CHECK(v.kind == SPAM_PHRASE && v.seconds_left == 60);
    v = spam_check("u1", "hello", NULL, 31000);
    CHECK(v.kind == SPAM_MUTED && v.seconds_left == 30);
    CHECK(spam_check("u2", "hello", NULL, 31000).kind == SPAM_OK);
    CHECK(spam_check("u1", "hello", NULL, 61000).kind == SPAM_OK);
    v = spam_check("u1", "free money", NULL, 62000);
    CHECK(v.seconds_left == 120); /* second offence doubles */
    CHECK(spam_check("u3", "ok", "free money", 0).kind == SPAM_PHRASE); /* quoted reply */

    CHECK(spam_check("r", "same", NULL, 0).kind == SPAM_OK);
    CHECK(spam_check("r", "SAME!", NULL, 100).kind == SPAM_OK);
    CHECK(spam_check("r", "same", NULL, 200).kind == SPAM_REPEAT);
    CHECK(spam_check("s", "same", NULL, 0).kind == SPAM_OK);
    CHECK(spam_check("s", "same", NULL, 11000).kind == SPAM_OK);
    CHECK(spam_check("s", "same", NULL, 22000).kind == SPAM_OK); /* spread out */
    spam_clear_patterns();
}

static void test_index(void) {
    static const char *const words[] = {"alpha", "beta", "gamma", "delta", "Epsilon", "zeta"};
    enum { N = 3000 };
    static unsigned mask[N];
    invindex_t *ix = index_new();

    srand(2);
    for (int d = 0; d < N; d++) {
        char id[16], at[16], text[200] = "";
        for (int w = 0; w < 6; w++)
            if (rand() % (w + 2) == 0) {
                mask[d] |= 1u << w;
                strcat(text, words[w]);
                strcat(text, ", ");
            }
        snprintf(id, sizeof id, "%d", d);
        snprintf(at, sizeof at, "%06d", d);
        doc_t doc = {id, d % 2 ? "odd" : "even", at, id};
        CHECK(index_add(ix, &doc, text) == 1);
        if (d == 10) CHECK(index_add(ix, &doc, text) == 0); /* duplicate id */
    }
    CHECK(index_docs(ix) == N && index_terms(ix) == 6);

    static const doc_t *out[N];
    for (unsigned q = 1; q < 64; q++) { /* every combination of words */
        char query[200] = "";
        for (int w = 0; w < 6; w++)
            if (q & (1u << w)) { strcat(query, words[w]); strcat(query, " "); }
        size_t want = 0;
        for (int d = 1; d < N; d += 2) want += (mask[d] & q) == q;
        size_t got = index_search(ix, "odd", query, out, N);
        CHECK(got == want);
        for (size_t i = 0; i < got; i++) {
            CHECK((mask[atoi(out[i]->id)] & q) == q);
            if (i) CHECK(strcmp(out[i - 1]->created, out[i]->created) > 0);
        }
    }
    CHECK(index_search(ix, "odd", "alpha nosuchword", out, N) == 0);
    CHECK(index_search(ix, "odd", "  ...  ", out, N) == 0);
    CHECK(index_search(ix, "nosuchroom", "alpha", out, N) == 0);
    CHECK(index_search(ix, "odd", "ALPHA", out, 2) > 2); /* total beyond limit */
    index_free(ix);
}

int main(void) {
    test_rabin_karp();
    test_timeouts();
    test_index();
    if (failures) return 1;
    printf("OK: Rabin-Karp, timeouts and inverted index\n");
    return 0;
}
