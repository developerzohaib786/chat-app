#define _GNU_SOURCE
#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "affinity.h"
#include "common.h"
#include "config.h"
#include "server.h"
#include "services.h"
#include "spam.h"

static void on_signal(int sig) {
    (void)sig;
    server_stop();
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    config_load();
    affinity_init();
    curl_global_init(CURL_GLOBAL_DEFAULT);

    if (!cfg.database_url[0]) {
        LOGE("DATABASE_URL is required");
        return 1;
    }
    spam_configure(cfg.spam_timeout, cfg.spam_repeat);
    int phrases = spam_load_patterns(cfg.spam_patterns);
    if (phrases < 0)
        LOGE("Cannot read %s: no blocked phrases", cfg.spam_patterns);
    else
        LOGI("Spam filter: %d blocked phrase(s), timeout %d s", phrases, cfg.spam_timeout);
    if (server_init() != 0) return 1;

    LOGI("Example app listening on port %d", cfg.port);
    LOGI("Cloudinary routes available at http://localhost:%d/api/cloudinary", cfg.port);
    LOGI("Messages routes available at http://localhost:%d/api/messages", cfg.port);
    LOGI("Socket.IO (websocket transport) rooms:");
    for (int i = 0; i < cfg.nrooms; i++) LOGI("  - %s", cfg.rooms[i]);

    LOGI("%d CPU(s) available, %d worker thread(s), pinning %s", affinity_cpu_count(),
         cfg.workers, cfg.pin_threads ? "on" : "off");

    /* Create the producer while this thread is still unpinned: librdkafka's
     * internal threads inherit the creator's affinity mask. */
    if (kafka_enabled()) kafka_init_producer();
    redis_start_subscriber();
    outbound_start();
    kafka_start_consumer();

    server_run();
    LOGI("shutting down");
    outbound_stop();       /* drain the ring, flush Kafka */
    kafka_stop_consumer();
    server_shutdown();     /* join workers */
    return 0;
}
