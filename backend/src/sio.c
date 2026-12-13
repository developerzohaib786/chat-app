#define _GNU_SOURCE
#include <cjson/cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "config.h"
#include "server.h"
#include "services.h"
#include "spam.h"
#include "stats.h"

/* Engine.IO v4 + Socket.IO v5 over the WebSocket transport, default namespace.
 *
 *   engine packet:  0 open | 1 close | 2 ping | 3 pong | 4 message
 *   socket packet:  0 CONNECT | 1 DISCONNECT | 2 EVENT | 3 ACK | 4 CONNECT_ERROR
 */

static void send_packet(conn_t *c, const char *s) { ws_send_text(c, s, strlen(s)); }

static void emit(conn_t *c, const char *event, cJSON *arg /* owned, may be NULL */) {
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, cJSON_CreateString(event));
    if (arg) cJSON_AddItemToArray(arr, arg);
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) return;
    size_t n = strlen(json);
    char *pkt = malloc(n + 3);
    memcpy(pkt, "42", 2);
    memcpy(pkt + 2, json, n + 1);
    ws_send_text(c, pkt, n + 2);
    free(pkt);
    free(json);
}

void sio_on_open(conn_t *c) {
    random_token(c->sid, 20);
    char pkt[256];
    snprintf(pkt, sizeof pkt,
             "0{\"sid\":\"%s\",\"upgrades\":[],\"pingInterval\":%d,\"pingTimeout\":%d,"
             "\"maxPayload\":%d}",
             c->sid, EIO_PING_INTERVAL, EIO_PING_TIMEOUT, WS_MAX_PAYLOAD);
    send_packet(c, pkt);
    c->next_ping = mono_ms() + EIO_PING_INTERVAL;
}

void sio_on_tick(conn_t *c, long long now) {
    if (c->awaiting_pong) {
        if (now >= c->pong_deadline) {
            LOGI("Socket %s ping timeout", c->sid);
            conn_close(c);
        }
    } else if (now >= c->next_ping) {
        send_packet(c, "2");
        c->awaiting_pong = 1;
        c->pong_deadline = now + EIO_PING_TIMEOUT;
    }
}

static const char *str_field(const cJSON *o, const char *k) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(it) ? it->valuestring : NULL;
}

/* Rabin-Karp check and timeout. Returns 1 if the message must be discarded.
 * Runs on the I/O thread, so the spam state needs no lock. */
static int blocked_as_spam(conn_t *c, const cJSON *arg, const char *room) {
    /* userId comes from the client; "anonymous" is shared by many people */
    const char *user = str_field(arg, "userId");
    if (!user || !*user || strcmp(user, "anonymous") == 0) user = c->sid;

    long long now = mono_ms();
    spam_verdict_t v = {SPAM_OK, 0};
    if (now < c->muted_until) { /* changing userId does not lift a timeout */
        v.kind = SPAM_MUTED;
        v.seconds_left = (int)((c->muted_until - now + 999) / 1000);
    } else {
        v = spam_check(user, str_field(arg, "message"), str_field(arg, "replyToText"), now);
        if (v.kind == SPAM_OK) return 0;
        c->muted_until = now + v.seconds_left * 1000LL;
    }
    stats_add(STAT_BLOCKED, 1);

    static const char *const REASON[] = {"", "blocked phrase", "repeated message", "timed out"};
    if (v.kind != SPAM_MUTED)
        LOGI("Spam from %s (%s): timeout %d s", user, REASON[v.kind], v.seconds_left);
    /* a muted flood must not be answered message for message */
    if (now - c->noticed_at < 500) return 1;
    c->noticed_at = now;

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "room", room);
    cJSON_AddStringToObject(o, "reason", REASON[v.kind]);
    cJSON_AddNumberToObject(o, "seconds", v.seconds_left);
    emit(c, "spam:timeout", o);
    return 1;
}

static void on_join(conn_t *c, const cJSON *arg) {
    const char *room = str_field(arg, "room");
    int idx = room_index(room);
    if (idx >= 0) {
        conn_set_room(c, idx, 1);
        LOGI("Socket %s joined room: %s", c->sid, room);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "room", room);
        emit(c, "room:joined", o);
    } else {
        LOGI("Invalid room: %s", room ? room : "(none)");
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "message", "Invalid room");
        emit(c, "room:error", o);
    }
}

static void on_leave(conn_t *c, const cJSON *arg) {
    const char *room = str_field(arg, "room");
    int idx = room_index(room);
    if (idx >= 0) {
        conn_set_room(c, idx, 0);
        LOGI("Socket %s left room: %s", c->sid, room);
    }
}

static void on_chat_message(conn_t *c, const cJSON *arg) {
    static const char *const FIELDS[] = {"message",  "room",     "userName",   "userImage",
                                         "userId",   "imageUrl", "videoUrl",   "rawFileUrl",
                                         "replyToId", "replyToText", NULL};
    const char *room = str_field(arg, "room");
    int idx = room_index(room);
    if (idx < 0) {
        LOGI("Invalid room: %s", room ? room : "(none)");
        return;
    }
    if (blocked_as_spam(c, arg, room)) return;
    /* Re-serialise only the known fields, in the same order JSON.stringify
     * produces in the Node service (absent fields are omitted). */
    cJSON *out = cJSON_CreateObject();
    for (int i = 0; FIELDS[i]; i++) {
        const cJSON *it = cJSON_GetObjectItemCaseSensitive(arg, FIELDS[i]);
        if (it) cJSON_AddItemToObject(out, FIELDS[i], cJSON_Duplicate(it, 1));
    }
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    if (!json) return;
    stats_add(STAT_RECEIVED, 1);
    stats_room(idx);
    if (cfg.log_messages)
        LOGI("Received message for room %s from %s (%s)", room,
         str_field(arg, "userName") ? str_field(arg, "userName") : "?",
         str_field(arg, "userId") ? str_field(arg, "userId") : "?");
    outbound_publish(idx, json);
    free(json);
}

static void on_event(conn_t *c, const char *json, size_t len) {
    cJSON *arr = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsArray(arr)) { cJSON_Delete(arr); return; }
    const cJSON *name = cJSON_GetArrayItem(arr, 0);
    cJSON *arg = cJSON_GetArrayItem(arr, 1);
    if (cJSON_IsString(name) && cJSON_IsObject(arg)) {
        if (strcmp(name->valuestring, "join:room") == 0) on_join(c, arg);
        else if (strcmp(name->valuestring, "leave:room") == 0) on_leave(c, arg);
        else if (strcmp(name->valuestring, "event:message") == 0) on_chat_message(c, arg);
    }
    cJSON_Delete(arr);
}

static void on_socketio_packet(conn_t *c, const char *d, size_t n) {
    if (n == 0) return;
    char type = d[0];
    const char *p = d + 1;
    size_t rem = n - 1;

    if (type == '0') { /* CONNECT, optionally "/ns," or an auth payload */
        if (rem > 0 && *p == '/' && !(rem >= 2 && p[1] == ',')) {
            const char *comma = memchr(p, ',', rem);
            size_t nl = comma ? (size_t)(comma - p) : rem;
            char out[320];
            snprintf(out, sizeof out, "44%.*s,{\"message\":\"Invalid namespace\"}", (int)nl, p);
            send_packet(c, out);
            return;
        }
        c->sio_connected = 1;
        char out[96];
        snprintf(out, sizeof out, "40{\"sid\":\"%s\"}", c->sid);
        send_packet(c, out);
        LOGI("New socket connected: %s", c->sid);
    } else if (type == '1') { /* DISCONNECT */
        conn_close(c);
    } else if (type == '2' && c->sio_connected) { /* EVENT */
        if (rem > 0 && *p == '/') return; /* non-default namespace: unsupported */
        long ack = -1;
        if (rem > 0 && isdigit((unsigned char)*p)) {
            ack = 0;
            while (rem > 0 && isdigit((unsigned char)*p) && ack < 1000000000L) {
                ack = ack * 10 + (*p - '0');
                p++;
                rem--;
            }
        }
        on_event(c, p, rem);
        if (ack >= 0 && !c->dead) {
            char out[40];
            snprintf(out, sizeof out, "43%ld[]", ack);
            send_packet(c, out);
        }
    }
    /* 3 ACK, 5/6 binary: the chat protocol does not use them */
}

void sio_on_text(conn_t *c, const char *d, size_t n) {
    if (n == 0) return;
    switch (d[0]) {
    case '2': /* client ping (only during transport probes in v4) */
        if (n > 1 && n < 64) {
            char out[80];
            snprintf(out, sizeof out, "3%.*s", (int)(n - 1), d + 1);
            send_packet(c, out);
        } else {
            send_packet(c, "3");
        }
        break;
    case '3':
        c->awaiting_pong = 0;
        c->next_ping = mono_ms() + EIO_PING_INTERVAL;
        break;
    case '1':
        conn_close(c);
        break;
    case '4':
        on_socketio_packet(c, d + 1, n - 1);
        break;
    default:
        break;
    }
}
