#ifndef CONFIG_H
#define CONFIG_H

#define MAX_ROOMS 128
#define DEFAULT_ROOMS 100

typedef struct {
    int port;
    int workers;
    int pin_threads;      /* PIN_THREADS, default 1 */

    int spam_timeout;     /* seconds, first offence */
    int spam_repeat;      /* identical messages in 10 s, 0 = off */
    char *spam_patterns;  /* file of blocked phrases */
    int log_messages;     /* LOG_MESSAGES=1 logs every message (slow) */

    char *database_url;

    char *redis_url;      /* redis:// or rediss://  (empty => single-instance mode) */
    char *redis_ca_path;  /* CA dir for rediss://                                    */

    char *kafka_brokers;  /* empty => Kafka disabled */
    char *kafka_user;
    char *kafka_pass;
    char *kafka_ca;
    char *kafka_topic;
    char *kafka_group;
    int   kafka_partitions;
    int   kafka_replication;

    char *cld_name;
    char *cld_key;
    char *cld_secret;
    char *cld_folder;

    char *rooms[MAX_ROOMS];
    int   nrooms;
} config_t;

extern config_t cfg;

void config_load(void);
int  room_index(const char *name); /* -1 if not a configured room */

#endif
