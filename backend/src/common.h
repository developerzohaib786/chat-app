#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <stdint.h>

#define LOGI(...) log_msg("INFO", __VA_ARGS__)
#define LOGE(...) log_msg("ERROR", __VA_ARGS__)

void log_msg(const char *lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

long long mono_ms(void);  /* monotonic clock, for timers   */
long long wall_ms(void);  /* unix epoch milliseconds       */

void  uuid_v4(char out[37]);
void  random_token(char *out, size_t n); /* n chars + NUL written, [A-Za-z0-9] */
void *xrealloc(void *p, size_t n);
void  buf_reserve(uint8_t **buf, size_t *cap, size_t need);
void  url_decode(char *s); /* in place, %XX only ('+' untouched, like path params) */
char *str_dup_or_null(const char *s);

#endif
