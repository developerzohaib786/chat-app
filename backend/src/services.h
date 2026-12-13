#ifndef SERVICES_H
#define SERVICES_H

#include <cjson/cJSON.h>
#include <stddef.h>

/* ---- Redis pub/sub (cross-instance fan-out) ---------------------------- */
int  redis_enabled(void);
void redis_start_subscriber(void);                       /* spawns thread       */
/* Pipelined PUBLISH of n messages; returns how many Redis acknowledged. */
int  redis_publish_batch(const char *const *channels, const char *const *msgs, int n);
void redis_stats_put(const char *field, const char *json);
cJSON *redis_stats_all(void);                             /* array of strings    */

/* ---- Kafka (durable persistence pipeline) ------------------------------ */
int  kafka_enabled(void);
int  kafka_init_producer(void);
int  kafka_produce(const char *room, const char *json);   /* 0 ok, -1 failure    */
void kafka_poll_producer(void);                           /* delivery reports    */
void kafka_flush_producer(int timeout_ms);
void kafka_start_consumer(void);                          /* spawns thread       */
void kafka_stop_consumer(void);                           /* joins it            */

/* ---- Outbound ring: Redis PUBLISH then Kafka produce, off the I/O loop -- */
void outbound_start(void);
void outbound_publish(int room_idx, const char *json);    /* I/O thread only     */
void outbound_stop(void);                                 /* drain, flush, join  */
int  outbound_congested(void);                            /* ring nearly full    */
size_t outbound_backlog(void);

/* ---- Cloudinary --------------------------------------------------------- */
/* On success returns 0 and fills *resp_json (malloc'd Cloudinary JSON reply).
 * On failure returns -1 and writes a message into err. */
int cloudinary_upload(const char *resource_type, const char *public_id,
                      const char *filename, const char *mimetype,
                      const void *data, size_t len, char **resp_json,
                      char *err, size_t errn);

#endif
