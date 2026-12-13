#ifndef SPAM_H
#define SPAM_H

/* Spam detection with the Rabin-Karp algorithm, and user timeouts.
 * No locking: every function must be called from one thread (the I/O thread). */

/* Adds one blocked phrase. Matching ignores case and punctuation and works on
 * whole words. Returns 0, or -1 if nothing is left after normalising. */
int  spam_add_pattern(const char *phrase);
/* One phrase per line, '#' comments. Returns phrases loaded, -1 if unreadable. */
int  spam_load_patterns(const char *path);
/* Returns the blocked phrase (normalised) found in text, or NULL. */
const char *spam_find(const char *text);
void spam_clear_patterns(void);

typedef enum { SPAM_OK, SPAM_PHRASE, SPAM_REPEAT, SPAM_MUTED } spam_kind_t;

typedef struct {
    spam_kind_t kind;
    int seconds_left;   /* timeout remaining, 0 when SPAM_OK */
} spam_verdict_t;

/* base_timeout_sec doubles with each further offence (max 1 h).
 * repeat_limit: this many identical messages within 10 s is spam, 0 = off. */
void spam_configure(int base_timeout_sec, int repeat_limit);
/* Judges one message from `user`. text and extra may be NULL. */
spam_verdict_t spam_check(const char *user, const char *text, const char *extra, long long now_ms);

#endif
