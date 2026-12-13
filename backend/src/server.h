#ifndef SERVER_H
#define SERVER_H

#include <libpq-fe.h>
#include <stddef.h>
#include <stdint.h>

enum { ST_HTTP = 0, ST_BUSY = 1, ST_WS = 2 };

typedef struct conn {
    int fd;
    uint64_t id;
    int state;
    int dead;

    uint8_t *rbuf;
    size_t rlen, rcap;
    uint8_t *wbuf;
    size_t wlen, woff, wcap;

    int close_after_write;
    int keepalive;
    int sent_continue;
    int pending;  /* queued for another read turn (see read budget) */
    long long last_active;

    /* WebSocket / Socket.IO session */
    char sid[32];
    int sio_connected;
    uint64_t rooms[2]; /* bit i set => joined cfg.rooms[i] (MAX_ROOMS = 128) */
    long long muted_until; /* spam timeout */
    long long noticed_at;  /* last spam:timeout sent */
    int awaiting_pong;
    long long next_ping, pong_deadline;
    uint8_t *frag;
    size_t fraglen;
    int fragop;
} conn_t;

typedef struct {
    char method[16];
    char *path;
    char *query;
    char *ctype;
    uint8_t *body;
    size_t body_len;
} http_req_t;

typedef struct {
    int status;
    const char *ctype;
    char *body; /* malloc'd, ownership passes to the server */
    size_t len;
} http_resp_t;

/* server.c */
int  server_init(void);
void server_run(void);
void server_shutdown(void); /* joins the worker pool */
void server_stop(void);
void server_post_broadcast(int room_idx, char *payload); /* takes ownership of payload */
void ws_send_text(conn_t *c, const char *data, size_t len);
void conn_set_room(conn_t *c, int room_idx, int joined); /* I/O thread only */
int  server_room_has_members(int room_idx);              /* any thread      */
void conn_close(conn_t *c);

/* routes.c (runs on worker threads) */
void route_request(http_req_t *req, http_resp_t *resp, PGconn **db);

/* sio.c (runs on the I/O thread) */
void sio_on_open(conn_t *c);
void sio_on_text(conn_t *c, const char *data, size_t len);
void sio_on_tick(conn_t *c, long long now);

/* Engine.IO / Socket.IO timing, ms */
#define EIO_PING_INTERVAL 25000
#define EIO_PING_TIMEOUT 20000
#define WS_MAX_PAYLOAD 1000000

#endif
