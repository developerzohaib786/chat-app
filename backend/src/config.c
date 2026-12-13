#define _GNU_SOURCE
#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

config_t cfg;

/* Minimal dotenv: KEY=VALUE per line, '#' comments, optional quotes.
 * Never overrides variables that are already set in the environment. */
static void load_dotenv(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (*p == '#' || *p == '\0') continue;
        if (strncmp(p, "export ", 7) == 0) p += 7;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;
        char *ke = key + strlen(key);
        while (ke > key && isspace((unsigned char)ke[-1])) *--ke = '\0';
        while (isspace((unsigned char)*val)) val++;
        size_t vl = strlen(val);
        while (vl > 0 && isspace((unsigned char)val[vl - 1])) val[--vl] = '\0';
        if (vl >= 2 && (val[0] == '"' || val[0] == '\'') && val[vl - 1] == val[0]) {
            val[vl - 1] = '\0';
            val++;
        }
        setenv(key, val, 0);
    }
    fclose(f);
}

static char *env_str(const char *name, const char *def) {
    const char *v = getenv(name);
    return strdup((v && *v) ? v : def);
}

static int env_int(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !*v) return def;
    int n = atoi(v);
    return n > 0 ? n : def;
}

void config_load(void) {
    load_dotenv(".env");

    cfg.port = env_int("PORT", 3001);
    cfg.workers = env_int("WORKERS", 4);
    char *pin = env_str("PIN_THREADS", "1");
    cfg.pin_threads = strcmp(pin, "0") != 0;
    free(pin);
    cfg.spam_timeout = env_int("SPAM_TIMEOUT_SEC", 60);
    const char *rep = getenv("SPAM_REPEAT_LIMIT");
    cfg.spam_repeat = (rep && *rep) ? atoi(rep) : 5;
    cfg.spam_patterns = env_str("SPAM_PATTERNS_FILE", "./spam_patterns.txt");

    cfg.database_url = env_str("DATABASE_URL", "");

    cfg.redis_url = env_str("REDIS_URL", "");
    cfg.redis_ca_path = env_str("REDIS_CA_PATH", "/etc/ssl/certs");

    /* Same variable names as the Node service (note the mixed case). */
    cfg.kafka_brokers = env_str("KAFKA_BROKERS", "");
    cfg.kafka_user = env_str("Kafka_Username", "");
    cfg.kafka_pass = env_str("Kafka_Password", "");
    cfg.kafka_ca = env_str("KAFKA_CA_PATH", "./ca.pem");
    cfg.kafka_topic = env_str("KAFKA_TOPIC", "MESSAGES");
    cfg.kafka_group = env_str("KAFKA_GROUP_ID", "chat-messages-consumer-group");
    cfg.kafka_partitions = env_int("KAFKA_PARTITIONS", 4);
    cfg.kafka_replication = env_int("KAFKA_REPLICATION", 1);

    cfg.cld_name = env_str("CLOUDINARY_CLOUD_NAME", "diuqv7fpr");
    cfg.cld_key = env_str("CLOUDINARY_API_KEY", "");
    cfg.cld_secret = env_str("CLOUDINARY_API_SECRET", "");
    cfg.cld_folder = env_str("CLOUDINARY_FOLDER", "leaderboard-sphere");

    cfg.log_messages = env_int("LOG_MESSAGES", 0);

    /* CHAT_ROOMS=a,b,c overrides the default room1..room100 */
    char *rooms = env_str("CHAT_ROOMS", "");
    cfg.nrooms = 0;
    for (char *tok = strtok(rooms, ","); tok && cfg.nrooms < MAX_ROOMS;
         tok = strtok(NULL, ",")) {
        while (isspace((unsigned char)*tok)) tok++;
        if (*tok) cfg.rooms[cfg.nrooms++] = strdup(tok);
    }
    free(rooms);
    int use_default = cfg.nrooms == 0;
    while (use_default && cfg.nrooms < DEFAULT_ROOMS) {
        char name[16];
        snprintf(name, sizeof name, "room%d", cfg.nrooms + 1);
        cfg.rooms[cfg.nrooms++] = strdup(name);
    }
}

int room_index(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < cfg.nrooms; i++)
        if (strcmp(cfg.rooms[i], name) == 0) return i;
    return -1;
}
