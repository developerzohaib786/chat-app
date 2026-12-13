#define _GNU_SOURCE
#include "server.h"

#include <arpa/inet.h>
#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include "affinity.h"
#include "common.h"
#include "config.h"
#include "services.h"

#define MAX_HEADER_BYTES 16384
#define MAX_BODY_BYTES (101u * 1024u * 1024u) /* 100 MB file + multipart overhead */
#define MAX_WBUF_BYTES (8u * 1024u * 1024u)   /* slow consumer cut-off */
#define HTTP_IDLE_MS 60000
#define READ_CHUNK 65536
#define READ_BUDGET 16          /* reads per connection per loop turn */
#define MAX_QUEUED_JOBS 1024    /* bounded job queue, then 503 */
#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

static int g_listen = -1, g_epoll = -1, g_wake = -1;
static volatile sig_atomic_t g_stop = 0;
static conn_t **g_conns = NULL;
static int g_cap = 0, g_hi = 0;
static uint64_t g_next_id = 1;

static atomic_int g_members[MAX_ROOMS]; /* sockets joined to each room */

static conn_t **g_dead = NULL;
static size_t g_ndead = 0, g_deadcap = 0;

/* Connections that used up their read budget. Edge-triggered epoll will not
 * report them again, so the loop has to remember to come back to them. */
typedef struct {
    int fd;
    uint64_t cid;
} pend_t;
static pend_t *g_pend = NULL;
static size_t g_npend = 0, g_pendcap = 0;

/* ---- cross-thread mailbox (workers / redis -> I/O thread) --------------- */

enum { MB_RESPONSE, MB_BROADCAST };
typedef struct mbmsg {
    struct mbmsg *next;
    int type;
    int fd;
    uint64_t cid;
    http_resp_t resp;
    int room;
    char *payload;
} mbmsg_t;

static pthread_mutex_t mb_mu = PTHREAD_MUTEX_INITIALIZER;
static mbmsg_t *mb_head, *mb_tail;

static void mb_push(mbmsg_t *m) {
    pthread_mutex_lock(&mb_mu);
    if (mb_tail) mb_tail->next = m; else mb_head = m;
    mb_tail = m;
    pthread_mutex_unlock(&mb_mu);
    uint64_t one = 1;
    ssize_t r = write(g_wake, &one, sizeof one);
    (void)r;
}

void server_post_broadcast(int room_idx, char *payload) {
    mbmsg_t *m = calloc(1, sizeof *m);
    m->type = MB_BROADCAST;
    m->room = room_idx;
    m->payload = payload;
    mb_push(m);
}

/* ---- worker pool -------------------------------------------------------- */

typedef struct job {
    struct job *next;
    int fd;
    uint64_t cid;
    http_req_t req;
} job_t;

static pthread_mutex_t jq_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jq_cv = PTHREAD_COND_INITIALIZER;
static job_t *jq_head, *jq_tail;
static int jq_len = 0, jq_stop = 0; /* guarded by jq_mu */
static pthread_t *g_workers = NULL;
static int g_nworkers = 0;

static void job_free(job_t *j) {
    free(j->req.path);
    free(j->req.query);
    free(j->req.ctype);
    free(j->req.body);
    free(j);
}

static void *worker_main(void *arg) {
    int index = (int)(intptr_t)arg;
    char name[16];
    snprintf(name, sizeof name, "worker-%d", index);
    thread_setup(name, CPU_SLOT_WORKER + index);

    PGconn *db = NULL;
    for (;;) {
        pthread_mutex_lock(&jq_mu);
        while (!jq_head && !jq_stop) pthread_cond_wait(&jq_cv, &jq_mu);
        if (jq_stop) {
            pthread_mutex_unlock(&jq_mu);
            break;
        }
        job_t *j = jq_head;
        jq_len--;
        jq_head = j->next;
        if (!jq_head) jq_tail = NULL;
        pthread_mutex_unlock(&jq_mu);

        mbmsg_t *m = calloc(1, sizeof *m);
        m->type = MB_RESPONSE;
        m->fd = j->fd;
        m->cid = j->cid;
        route_request(&j->req, &m->resp, &db);
        if (!m->resp.body) {
            m->resp.status = 500;
            m->resp.ctype = "text/plain; charset=utf-8";
            m->resp.body = strdup("Internal Server Error");
            m->resp.len = strlen(m->resp.body);
        }
        mb_push(m);
        job_free(j);
    }
    if (db) PQfinish(db);
    return NULL;
}

/* 0 = queued, -1 = queue full */
static int job_submit(job_t *j) {
    pthread_mutex_lock(&jq_mu);
    if (jq_len >= MAX_QUEUED_JOBS) {
        pthread_mutex_unlock(&jq_mu);
        return -1;
    }
    if (jq_tail) jq_tail->next = j; else jq_head = j;
    jq_tail = j;
    jq_len++;
    pthread_cond_signal(&jq_cv);
    pthread_mutex_unlock(&jq_mu);
    return 0;
}

/* ---- connection plumbing ------------------------------------------------ */

static int conn_in_room(const conn_t *c, int i) { return (c->rooms[i / 64] >> (i % 64)) & 1; }

void conn_set_room(conn_t *c, int i, int joined) {
    if (conn_in_room(c, i) == joined) return;
    c->rooms[i / 64] ^= 1ull << (i % 64);
    atomic_fetch_add(&g_members[i], joined ? 1 : -1);
}

int server_room_has_members(int i) { return atomic_load(&g_members[i]) > 0; }

void conn_close(conn_t *c) {
    if (c->dead) return;
    for (int i = 0; i < MAX_ROOMS; i++) conn_set_room(c, i, 0);
    c->dead = 1;
    epoll_ctl(g_epoll, EPOLL_CTL_DEL, c->fd, NULL);
    if (g_ndead == g_deadcap) {
        g_deadcap = g_deadcap ? g_deadcap * 2 : 64;
        g_dead = xrealloc(g_dead, g_deadcap * sizeof *g_dead);
    }
    g_dead[g_ndead++] = c; /* freed at the end of the loop iteration */
}

static void reap(void) {
    for (size_t i = 0; i < g_ndead; i++) {
        conn_t *c = g_dead[i];
        close(c->fd);
        if (g_conns[c->fd] == c) g_conns[c->fd] = NULL;
        free(c->rbuf);
        free(c->wbuf);
        free(c->frag);
        free(c);
    }
    g_ndead = 0;
}

static void conn_flush(conn_t *c) {
    while (!c->dead && c->woff < c->wlen) {
        ssize_t n = send(c->fd, c->wbuf + c->woff, c->wlen - c->woff, MSG_NOSIGNAL);
        if (n > 0) {
            c->woff += (size_t)n;
            c->last_active = mono_ms(); /* a long download is not idle */
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        /* Socket buffer full: EPOLLOUT fires when it becomes writable again. */
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        conn_close(c);
        return;
    }
    if (c->dead) return;
    c->wlen = c->woff = 0;
    if (c->wcap > (1u << 20)) {
        free(c->wbuf);
        c->wbuf = NULL;
        c->wcap = 0;
    }
    if (c->close_after_write) conn_close(c);
}

static void conn_append(conn_t *c, const void *data, size_t len) {
    if (c->dead || len == 0) return;
    buf_reserve(&c->wbuf, &c->wcap, c->wlen + len);
    memcpy(c->wbuf + c->wlen, data, len);
    c->wlen += len;
}

/* For pushed data (WebSocket): a client that does not keep up is disconnected.
 * HTTP responses use conn_append(), since one history reply can be larger. */
static void conn_queue(conn_t *c, const void *data, size_t len) {
    if (c->dead || len == 0) return;
    if (c->wlen - c->woff + len > MAX_WBUF_BYTES) {
        LOGE("closing fd %d: write buffer overflow", c->fd);
        conn_close(c);
        return;
    }
    conn_append(c, data, len);
}

static const char *status_text(int s) {
    switch (s) {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "OK";
    }
}

static void send_response(conn_t *c, int status, const char *ctype, const char *body, size_t len,
                          int keepalive) {
    char head[640];
    int hl = snprintf(head, sizeof head,
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Type: %s\r\n"
                      "Content-Length: %zu\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                      "Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
                      "Connection: %s\r\n\r\n",
                      status, status_text(status), ctype, len, keepalive ? "keep-alive" : "close");
    conn_append(c, head, (size_t)hl);
    conn_append(c, body, len);
    if (!keepalive) c->close_after_write = 1;
    conn_flush(c);
}

/* ---- WebSocket ---------------------------------------------------------- */

static void ws_frame(conn_t *c, int op, const void *data, size_t len) {
    uint8_t hdr[10];
    size_t hl;
    hdr[0] = (uint8_t)(0x80 | op);
    if (len < 126) {
        hdr[1] = (uint8_t)len;
        hl = 2;
    } else if (len < 65536) {
        hdr[1] = 126;
        hdr[2] = (uint8_t)(len >> 8);
        hdr[3] = (uint8_t)len;
        hl = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; i++) hdr[2 + i] = (uint8_t)((uint64_t)len >> (56 - 8 * i));
        hl = 10;
    }
    conn_queue(c, hdr, hl);
    conn_queue(c, data, len);
}

void ws_send_text(conn_t *c, const char *data, size_t len) {
    if (c->dead || c->close_after_write) return;
    ws_frame(c, 0x1, data, len);
    conn_flush(c);
}

static void ws_close_with(conn_t *c, int code) {
    uint8_t p[2] = {(uint8_t)(code >> 8), (uint8_t)code};
    ws_frame(c, 0x8, p, 2);
    c->close_after_write = 1;
    conn_flush(c);
}

static void ws_process(conn_t *c) {
    while (!c->dead && !c->close_after_write && c->rlen >= 2) {
        uint8_t *p = c->rbuf;
        int fin = p[0] & 0x80, op = p[0] & 0x0f, masked = p[1] & 0x80;
        uint64_t len = p[1] & 0x7f;
        size_t off = 2;
        if (len == 126) {
            if (c->rlen < 4) return;
            len = ((uint64_t)p[2] << 8) | p[3];
            off = 4;
        } else if (len == 127) {
            if (c->rlen < 10) return;
            len = 0;
            for (int i = 0; i < 8; i++) len = (len << 8) | p[2 + i];
            off = 10;
        }
        if (!masked) return ws_close_with(c, 1002);
        if (len > WS_MAX_PAYLOAD) return ws_close_with(c, 1009);
        if (c->rlen < off + 4 + len) return;

        uint8_t mask[4];
        memcpy(mask, p + off, 4);
        off += 4;
        uint8_t *pl = p + off;
        for (uint64_t i = 0; i < len; i++) pl[i] ^= mask[i & 3];

        if (op == 0x8) {
            ws_close_with(c, 1000);
            return;
        } else if (op == 0x9) {
            ws_frame(c, 0xA, pl, (size_t)len);
            conn_flush(c);
        } else if (op == 0xA) {
            /* pong: ignored, liveness is tracked at the Engine.IO layer */
        } else if (op == 0x1 || op == 0x2 || op == 0x0) {
            if (fin && op != 0x0 && !c->frag) {
                if (op == 0x1) sio_on_text(c, (const char *)pl, (size_t)len);
            } else {
                if (op != 0x0) {
                    c->fraglen = 0;
                    c->fragop = op;
                }
                if (c->fraglen + len > WS_MAX_PAYLOAD) return ws_close_with(c, 1009);
                size_t cap = c->fraglen + (size_t)len + 1;
                c->frag = xrealloc(c->frag, cap);
                memcpy(c->frag + c->fraglen, pl, (size_t)len);
                c->fraglen += (size_t)len;
                if (fin) {
                    if (c->fragop == 0x1) sio_on_text(c, (const char *)c->frag, c->fraglen);
                    free(c->frag);
                    c->frag = NULL;
                    c->fraglen = 0;
                }
            }
        } else {
            return ws_close_with(c, 1002);
        }
        if (c->dead) return;
        size_t used = off + (size_t)len;
        memmove(c->rbuf, c->rbuf + used, c->rlen - used);
        c->rlen -= used;
    }
}

static void ws_upgrade(conn_t *c, const char *key) {
    char cat[256];
    snprintf(cat, sizeof cat, "%s%s", key, WS_GUID);
    unsigned char dig[SHA_DIGEST_LENGTH];
    SHA1((unsigned char *)cat, strlen(cat), dig);
    char b64[64] = {0};
    EVP_EncodeBlock((unsigned char *)b64, dig, SHA_DIGEST_LENGTH);

    char resp[256];
    int n = snprintf(resp, sizeof resp,
                     "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n",
                     b64);
    conn_queue(c, resp, (size_t)n);
    c->state = ST_WS;
    c->keepalive = 0;
    sio_on_open(c); /* queues + flushes the Engine.IO open packet */
    conn_flush(c);
}

/* ---- HTTP --------------------------------------------------------------- */

static int query_has(const char *q, const char *kv) {
    if (!q) return 0;
    size_t l = strlen(kv);
    const char *p = q;
    while ((p = strstr(p, kv))) {
        if ((p == q || p[-1] == '&') && (p[l] == '\0' || p[l] == '&')) return 1;
        p += l;
    }
    return 0;
}

static void http_process(conn_t *c) {
    while (!c->dead && c->state == ST_HTTP && c->rlen > 0 && !c->close_after_write) {
        uint8_t *he = memmem(c->rbuf, c->rlen, "\r\n\r\n", 4);
        if (!he) {
            if (c->rlen > MAX_HEADER_BYTES) {
                send_response(c, 431, "text/plain", "Header too large", 16, 0);
            }
            return;
        }
        size_t hlen = (size_t)(he - c->rbuf) + 4;
        char *hdr = malloc(hlen + 1);
        memcpy(hdr, c->rbuf, hlen);
        hdr[hlen] = '\0';

        char method[16], target[4096], ver[16];
        char *eol = strstr(hdr, "\r\n");
        *eol = '\0';
        if (sscanf(hdr, "%15s %4095s %15s", method, target, ver) != 3) {
            free(hdr);
            send_response(c, 400, "text/plain", "Bad Request", 11, 0);
            return;
        }

        long long content_length = -1;
        char ctype[256] = "", wskey[128] = "", conn_h[64] = "", upgrade[32] = "", expect[32] = "";
        int chunked = 0;
        for (char *line = eol + 2; line[0] && line[0] != '\r';) {
            char *e = strstr(line, "\r\n");
            if (!e) break;
            *e = '\0';
            char *colon = strchr(line, ':');
            if (colon) {
                *colon = '\0';
                char *val = colon + 1;
                while (*val == ' ' || *val == '\t') val++;
                if (!strcasecmp(line, "content-length")) content_length = atoll(val);
                else if (!strcasecmp(line, "content-type")) snprintf(ctype, sizeof ctype, "%s", val);
                else if (!strcasecmp(line, "sec-websocket-key")) snprintf(wskey, sizeof wskey, "%s", val);
                else if (!strcasecmp(line, "connection")) snprintf(conn_h, sizeof conn_h, "%s", val);
                else if (!strcasecmp(line, "upgrade")) snprintf(upgrade, sizeof upgrade, "%s", val);
                else if (!strcasecmp(line, "expect")) snprintf(expect, sizeof expect, "%s", val);
                else if (!strcasecmp(line, "transfer-encoding") && strcasestr(val, "chunked")) chunked = 1;
            }
            line = e + 2;
        }
        free(hdr);

        int keepalive = strcasecmp(ver, "HTTP/1.0") == 0 ? strcasestr(conn_h, "keep-alive") != NULL
                                                          : strcasestr(conn_h, "close") == NULL;

        if (chunked) {
            send_response(c, 411, "text/plain", "Length Required", 15, 0);
            return;
        }
        if (content_length < 0) content_length = 0;
        if ((unsigned long long)content_length > MAX_BODY_BYTES) {
            send_response(c, 413, "text/plain", "Payload Too Large", 17, 0);
            return;
        }
        size_t total = hlen + (size_t)content_length;
        if (c->rlen < total) {
            buf_reserve(&c->rbuf, &c->rcap, total);
            if (!c->sent_continue && strcasestr(expect, "100-continue")) {
                c->sent_continue = 1;
                conn_queue(c, "HTTP/1.1 100 Continue\r\n\r\n", 25);
                conn_flush(c);
            }
            return; /* wait for the rest of the body */
        }
        c->sent_continue = 0;

        char *q = strchr(target, '?');
        char *query = NULL;
        if (q) {
            *q = '\0';
            query = strdup(q + 1);
        }

        /* Socket.IO endpoint: WebSocket transport only */
        if (strncmp(target, "/socket.io", 10) == 0) {
            int ok = strcasecmp(upgrade, "websocket") == 0 && wskey[0] &&
                     query_has(query, "EIO=4") && query_has(query, "transport=websocket");
            if (!ok) {
                static const char msg[] =
                    "{\"code\":0,\"message\":\"Transport unknown (this server supports only "
                    "transport=websocket with EIO=4; set transports:['websocket'] on the client)\"}";
                free(query);
                send_response(c, 400, "application/json; charset=utf-8", msg, sizeof msg - 1, 0);
                return;
            }
            free(query);
            size_t used = total;
            memmove(c->rbuf, c->rbuf + used, c->rlen - used);
            c->rlen -= used;
            ws_upgrade(c, wskey);
            ws_process(c); /* frames that arrived together with the handshake */
            return;
        }

        job_t *j = calloc(1, sizeof *j);
        j->fd = c->fd;
        j->cid = c->id;
        snprintf(j->req.method, sizeof j->req.method, "%s", method);
        j->req.path = strdup(target);
        j->req.query = query;
        j->req.ctype = ctype[0] ? strdup(ctype) : NULL;
        j->req.body_len = (size_t)content_length;
        j->req.body = malloc(j->req.body_len + 1);
        memcpy(j->req.body, c->rbuf + hlen, j->req.body_len);
        j->req.body[j->req.body_len] = '\0';

        memmove(c->rbuf, c->rbuf + total, c->rlen - total);
        c->rlen -= total;
        if (c->rcap > (4u << 20) && c->rlen == 0) { /* release big upload buffers */
            free(c->rbuf);
            c->rbuf = NULL;
            c->rcap = 0;
        }
        c->keepalive = keepalive;
        c->state = ST_BUSY; /* on_readable() stops reading until the reply */
        if (job_submit(j) != 0) {
            job_free(j);
            c->state = ST_HTTP;
            send_response(c, 503, "text/plain", "Service Unavailable", 19, 0);
        }
        return;
    }
}

/* ---- edge-triggered reading --------------------------------------------- */

static void pend_add(conn_t *c) {
    if (c->pending) return;
    if (g_npend == g_pendcap) {
        g_pendcap = g_pendcap ? g_pendcap * 2 : 64;
        g_pend = xrealloc(g_pend, g_pendcap * sizeof *g_pend);
    }
    c->pending = 1;
    g_pend[g_npend++] = (pend_t){c->fd, c->id};
}

/* With EPOLLET an event is reported only when new data ARRIVES, so we must read
 * until EAGAIN. Two reasons to stop early, both of which resume explicitly:
 *   - a request is with a worker (ST_BUSY): drain_mailbox() calls us again,
 *     and meanwhile unread data gives the client TCP backpressure;
 *   - the read budget is spent: the connection goes on the pending list so one
 *     fast sender cannot starve all the others. */
static void on_readable(conn_t *c) {
    for (int i = 0; i < READ_BUDGET; i++) {
        if (c->dead || c->state == ST_BUSY || c->close_after_write) return;
        /* Kafka/Redis are behind: stop taking chat input, so that TCP slows the
         * senders down instead of messages being dropped. HTTP is still read. */
        if (c->state == ST_WS && outbound_congested()) return pend_add(c);
        buf_reserve(&c->rbuf, &c->rcap, c->rlen + READ_CHUNK);
        ssize_t n = read(c->fd, c->rbuf + c->rlen, READ_CHUNK);
        if (n == 0) return conn_close(c);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) conn_close(c);
            return;
        }
        c->rlen += (size_t)n;
        c->last_active = mono_ms();
        /* a busy sender's pong is queued behind its data: any data means alive */
        if (c->awaiting_pong) c->pong_deadline = c->last_active + EIO_PING_TIMEOUT;
        if (c->state == ST_HTTP) http_process(c);
        else if (c->state == ST_WS) ws_process(c);
    }
    if (!c->dead) pend_add(c);
}

/* One more turn for each connection that was cut off by its budget or by
 * backpressure. */
static void run_pending(void) {
    size_t n = g_npend; /* entries added during this pass wait for the next */
    size_t i = 0;
    for (; i < n; i++) {
        pend_t p = g_pend[i];
        conn_t *c = g_conns[p.fd];
        if (!c || c->dead || c->id != p.cid) continue;
        /* Round robin: whoever has not had a turn stays at the front. Without
         * this the first connections take all the room every time and the rest
         * starve. */
        if (c->state == ST_WS && outbound_congested()) break;
        c->pending = 0;
        on_readable(c);
    }
    g_npend -= i;
    if (g_npend) memmove(g_pend, g_pend + i, g_npend * sizeof *g_pend);
}

/* ---- mailbox draining (I/O thread) -------------------------------------- */

static void drain_mailbox(void) {
    pthread_mutex_lock(&mb_mu);
    mbmsg_t *m = mb_head;
    mb_head = mb_tail = NULL;
    pthread_mutex_unlock(&mb_mu);

    while (m) {
        mbmsg_t *next = m->next;
        if (m->type == MB_RESPONSE) {
            conn_t *c = (m->fd >= 0 && m->fd < g_cap) ? g_conns[m->fd] : NULL;
            if (c && !c->dead && c->id == m->cid && c->state == ST_BUSY) {
                c->state = ST_HTTP;
                c->last_active = mono_ms();
                send_response(c, m->resp.status, m->resp.ctype, m->resp.body, m->resp.len,
                              c->keepalive);
                if (!c->dead && !c->close_after_write) {
                    http_process(c); /* pipelined request already buffered */
                    on_readable(c);  /* data that arrived while we were busy */
                }
            }
            free(m->resp.body);
        } else if (!server_room_has_members(m->room)) {
            free(m->payload);
        } else {
            /* Redis delivered a chat message: emit('message', rawJsonString) to the room */
            cJSON *arr = cJSON_CreateArray();
            cJSON_AddItemToArray(arr, cJSON_CreateString("message"));
            cJSON_AddItemToArray(arr, cJSON_CreateString(m->payload));
            char *json = cJSON_PrintUnformatted(arr);
            cJSON_Delete(arr);
            if (json) {
                size_t jl = strlen(json);
                char *pkt = malloc(jl + 3);
                memcpy(pkt, "42", 2);
                memcpy(pkt + 2, json, jl + 1);
                for (int fd = 0; fd <= g_hi; fd++) {
                    conn_t *c = g_conns[fd];
                    if (c && !c->dead && c->state == ST_WS && c->sio_connected &&
                        conn_in_room(c, m->room))
                        ws_send_text(c, pkt, jl + 2);
                }
                free(pkt);
                free(json);
            }
            free(m->payload);
        }
        free(m);
        m = next;
    }
}

/* ---- accept / read ------------------------------------------------------ */

/* Edge-triggered: accept until the backlog is empty. */
static void on_accept(void) {
    for (;;) {
        int fd = accept4(g_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) LOGE("accept: %s", strerror(errno));
            return; /* e.g. EMFILE: retried on the next tick */
        }
        if (fd >= g_cap) {
            close(fd);
            continue;
        }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        conn_t *c = calloc(1, sizeof *c);
        c->fd = fd;
        c->id = g_next_id++;
        c->state = ST_HTTP;
        c->last_active = mono_ms();
        g_conns[fd] = c;
        if (fd > g_hi) g_hi = fd;
        struct epoll_event ev = {.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET,
                                 .data.fd = fd};
        if (epoll_ctl(g_epoll, EPOLL_CTL_ADD, fd, &ev) != 0) conn_close(c);
    }
}

static void on_tick(void) {
    long long now = mono_ms();
    for (int fd = 0; fd <= g_hi; fd++) {
        conn_t *c = g_conns[fd];
        if (!c || c->dead) continue;
        if (c->state == ST_WS) {
            /* we are the ones not reading it: its pong may be waiting unread */
            if (c->pending && c->awaiting_pong) c->pong_deadline = now + EIO_PING_TIMEOUT;
            sio_on_tick(c, now);
        } else if (c->state == ST_HTTP && now - c->last_active > HTTP_IDLE_MS) {
            conn_close(c);
        }
    }
}

/* ---- lifecycle ---------------------------------------------------------- */

int server_init(void) {
    struct rlimit rl;
    int cap = 65536;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        if (rl.rlim_cur < rl.rlim_max) {
            rl.rlim_cur = rl.rlim_max;
            setrlimit(RLIMIT_NOFILE, &rl);
            getrlimit(RLIMIT_NOFILE, &rl);
        }
        if (rl.rlim_cur != RLIM_INFINITY && (int)rl.rlim_cur < cap) cap = (int)rl.rlim_cur;
        if (cap > 1048576) cap = 1048576;
    }
    g_cap = cap;
    g_conns = calloc((size_t)g_cap, sizeof *g_conns);

    g_listen = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int v6 = 1;
    if (g_listen < 0) {
        v6 = 0;
        g_listen = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    }
    if (g_listen < 0) { LOGE("socket: %s", strerror(errno)); return -1; }
    int one = 1;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    if (v6) {
        int off = 0; /* accept IPv4 too */
        setsockopt(g_listen, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        struct sockaddr_in6 a = {0};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_any;
        a.sin6_port = htons((uint16_t)cfg.port);
        if (bind(g_listen, (struct sockaddr *)&a, sizeof a) < 0) {
            LOGE("bind :%d: %s", cfg.port, strerror(errno));
            return -1;
        }
    } else {
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons((uint16_t)cfg.port);
        if (bind(g_listen, (struct sockaddr *)&a, sizeof a) < 0) {
            LOGE("bind :%d: %s", cfg.port, strerror(errno));
            return -1;
        }
    }
    if (listen(g_listen, SOMAXCONN) < 0) { LOGE("listen: %s", strerror(errno)); return -1; }

    g_epoll = epoll_create1(EPOLL_CLOEXEC);
    g_wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    struct epoll_event ev = {.events = EPOLLIN | EPOLLET, .data.fd = g_listen};
    epoll_ctl(g_epoll, EPOLL_CTL_ADD, g_listen, &ev);
    ev.data.fd = g_wake;
    epoll_ctl(g_epoll, EPOLL_CTL_ADD, g_wake, &ev);

    g_workers = calloc((size_t)cfg.workers, sizeof *g_workers);
    for (int i = 0; i < cfg.workers; i++) {
        int rc = pthread_create(&g_workers[i], NULL, worker_main, (void *)(intptr_t)i);
        if (rc != 0) { LOGE("pthread_create: %s", strerror(rc)); return -1; }
        g_nworkers++;
    }
    return 0;
}

void server_shutdown(void) {
    pthread_mutex_lock(&jq_mu);
    jq_stop = 1;
    pthread_cond_broadcast(&jq_cv); /* wake every idle worker */
    pthread_mutex_unlock(&jq_mu);
    for (int i = 0; i < g_nworkers; i++) pthread_join(g_workers[i], NULL);
    free(g_workers);
    g_nworkers = 0;
}

void server_stop(void) { g_stop = 1; }

void server_run(void) {
    struct epoll_event evs[256];
    long long last_tick = mono_ms();
    /* Pinned here, after every other thread exists, so that none of them
     * inherits the I/O thread's single-core mask. */
    thread_setup("io-epoll", CPU_SLOT_IO);
    while (!g_stop) {
        /* don't sleep while some connection still has unread data */
        /* while congested, wait 1 ms for the producer instead of spinning */
        int n = epoll_wait(g_epoll, evs, 256, g_npend ? (outbound_congested() ? 1 : 0) : 1000);
        if (n < 0 && errno != EINTR) {
            LOGE("epoll_wait: %s", strerror(errno));
            break;
        }
        for (int i = 0; i < n; i++) {
            int fd = evs[i].data.fd;
            uint32_t e = evs[i].events;
            if (fd == g_listen) {
                on_accept();
            } else if (fd == g_wake) {
                uint64_t v;
                ssize_t r = read(g_wake, &v, sizeof v);
                (void)r;
                drain_mailbox();
            } else {
                conn_t *c = g_conns[fd];
                if (!c || c->dead) continue;
                if (e & EPOLLOUT) conn_flush(c);
                /* a dead peer while we are not reading would never be noticed again */
                if (!c->dead && (e & (EPOLLERR | EPOLLHUP)) &&
                    (c->state == ST_BUSY || c->close_after_write))
                    conn_close(c);
                else if (!c->dead && (e & (EPOLLIN | EPOLLRDHUP | EPOLLERR | EPOLLHUP)))
                    on_readable(c);
            }
        }
        run_pending();
        long long now = mono_ms();
        if (now - last_tick >= 1000) {
            last_tick = now;
            on_tick();
            on_accept(); /* recovers connections left queued after EMFILE */
        }
        reap();
    }
}
