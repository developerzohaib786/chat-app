#define _GNU_SOURCE
#include <cjson/cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "common.h"
#include "db.h"
#include "search.h"
#include "server.h"
#include "services.h"
#include "stats.h"

/* ---- response helpers --------------------------------------------------- */

static void respond_json(http_resp_t *r, int status, cJSON *obj) {
    r->status = status;
    r->ctype = "application/json; charset=utf-8";
    r->body = cJSON_PrintUnformatted(obj);
    r->len = r->body ? strlen(r->body) : 0;
    cJSON_Delete(obj);
}

static void respond_text(http_resp_t *r, int status, const char *ctype, const char *s) {
    r->status = status;
    r->ctype = ctype;
    r->body = strdup(s);
    r->len = strlen(s);
}

static void respond_error(http_resp_t *r, int status, const char *error, const char *message) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", error);
    if (message) cJSON_AddStringToObject(o, "message", message);
    respond_json(r, status, o);
}

/* ---- /api/messages ------------------------------------------------------ */

static int query_value(const char *query, const char *key, char *out, size_t on);

static void get_room_messages(http_resp_t *resp, PGconn **db, const char *room_name,
                              const char *query) {
    char err[512], rid[64], before[128];
    if (query_value(query, "before=", before, sizeof before) != 0) before[0] = '\0';
    int f = db_find_room_by_name(db, room_name, rid, err, sizeof err);
    if (f < 0) {
        LOGE("Error fetching messages: %s", err);
        return respond_error(resp, 500, "Failed to fetch messages", err);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "success", 1);
    if (f == 0) { /* unknown room => empty list, like the Node service */
        cJSON_AddItemToObject(o, "messages", cJSON_CreateArray());
        cJSON_AddNumberToObject(o, "count", 0);
        return respond_json(resp, 200, o);
    }
    cJSON *msgs = db_messages_for_room(db, rid, before, err, sizeof err);
    if (!msgs) {
        cJSON_Delete(o);
        LOGE("Error fetching messages: %s", err);
        return respond_error(resp, 500, "Failed to fetch messages", err);
    }
    int n = cJSON_GetArraySize(msgs);
    cJSON_AddItemToObject(o, "messages", msgs);
    cJSON_AddNumberToObject(o, "count", n);
    respond_json(resp, 200, o);
}

static void get_last_message(http_resp_t *resp, PGconn **db, const char *room_name) {
    char err[512], rid[64];
    int f = db_find_room_by_name(db, room_name, rid, err, sizeof err);
    if (f < 0) {
        LOGE("Error fetching last message: %s", err);
        return respond_error(resp, 500, "Failed to fetch last message", err);
    }
    cJSON *o = cJSON_CreateObject();
    if (f == 0) {
        cJSON_AddBoolToObject(o, "success", 0);
        cJSON_AddStringToObject(o, "error", "Room not found");
        return respond_json(resp, 404, o);
    }
    cJSON *msg = NULL;
    int m = db_last_message(db, rid, &msg, err, sizeof err);
    if (m < 0) {
        cJSON_Delete(o);
        LOGE("Error fetching last message: %s", err);
        return respond_error(resp, 500, "Failed to fetch last message", err);
    }
    cJSON_AddBoolToObject(o, "success", 1);
    if (m == 1) cJSON_AddItemToObject(o, "message", msg);
    else cJSON_AddNullToObject(o, "message");
    cJSON_AddStringToObject(o, "room", room_name);
    respond_json(resp, 200, o);
}

static void get_room_info(http_resp_t *resp, PGconn **db, const char *room_id) {
    char err[512];
    cJSON *info = NULL;
    int f = db_room_info(db, room_id, &info, err, sizeof err);
    if (f < 0) {
        LOGE("Error fetching room info: %s", err);
        return respond_error(resp, 500, "Failed to fetch room info", err);
    }
    if (f == 0) return respond_error(resp, 404, "Room not found", NULL);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "success", 1);
    cJSON_AddItemToObject(o, "room", info);
    respond_json(resp, 200, o);
}

#define SEARCH_LIMIT 50

/* Value of key (such as "q=") in the query string, decoded. 0 = found and not empty. */
static int query_value(const char *query, const char *key, char *out, size_t on) {
    size_t k = strlen(key);
    while (query && *query) {
        size_t len = strcspn(query, "&");
        if (len > k && strncmp(query, key, k) == 0) {
            snprintf(out, on, "%.*s", (int)(len - k), query + k);
            for (char *p = out; *p; p++)
                if (*p == '+') *p = ' ';
            url_decode(out);
            return out[0] ? 0 : -1;
        }
        query += len + (query[len] == '&');
    }
    return -1;
}

static void search_room(http_resp_t *resp, PGconn **db, const char *room_name, const char *query) {
    char text[512], err[512], rid[64];
    if (query_value(query, "q=", text, sizeof text) != 0)
        return respond_error(resp, 400, "Query parameter q is required", NULL);

    int f = db_find_room_by_name(db, room_name, rid, err, sizeof err);
    size_t total = 0;
    cJSON *msgs = NULL;
    if (f == 1) msgs = search_messages(db, rid, text, SEARCH_LIMIT, &total, err, sizeof err);
    else if (f == 0) msgs = cJSON_CreateArray(); /* unknown room => no results */
    if (!msgs) {
        LOGE("Error searching messages: %s", err);
        return respond_error(resp, 500, "Failed to search messages", err);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "success", 1);
    cJSON_AddItemToObject(o, "messages", msgs);
    cJSON_AddNumberToObject(o, "count", (double)total);
    respond_json(resp, 200, o);
}

/* ---- /api/cloudinary/upload -------------------------------------------- */

#define UPLOAD_LIMIT (100u * 1024u * 1024u)

static const char *const ALLOWED_MIME[] = {
    "image/jpeg", "image/jpg", "image/png", "image/gif", "image/webp", "image/svg+xml",
    "video/mp4", "video/mpeg", "video/quicktime", "video/x-msvideo", "video/x-matroska",
    "application/pdf", "application/msword",
    "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
    "application/vnd.ms-powerpoint",
    "application/vnd.openxmlformats-officedocument.presentationml.presentation",
    NULL};

static int mime_allowed(const char *m) {
    for (int i = 0; ALLOWED_MIME[i]; i++)
        if (strcasecmp(ALLOWED_MIME[i], m) == 0) return 1;
    return 0;
}

/* Extract a quoted parameter (name="value") from a header value. */
static int header_param(const char *hdr, const char *name, char *out, size_t on) {
    char pat[64];
    snprintf(pat, sizeof pat, "%s=\"", name);
    const char *p = hdr;
    while ((p = strcasestr(p, pat))) {
        /* must be at start or preceded by ';' / space, so "name=" does not match "filename=" */
        if (p == hdr || p[-1] == ';' || p[-1] == ' ') {
            p += strlen(pat);
            size_t i = 0;
            while (*p && *p != '"' && i + 1 < on) {
                if (*p == '\\' && p[1]) p++;
                out[i++] = *p++;
            }
            out[i] = '\0';
            return 0;
        }
        p += strlen(pat);
    }
    return -1;
}

typedef struct {
    char filename[512];
    char mimetype[256];
    const uint8_t *data;
    size_t len;
} upload_t;

/* Finds the part named "file" in a multipart/form-data body. 0 = found. */
static int parse_multipart(const http_req_t *req, upload_t *up) {
    char boundary[200] = {0};
    if (!req->ctype) return -1;
    if (header_param(req->ctype, "boundary", boundary, sizeof boundary) != 0) {
        /* unquoted form: boundary=xyz */
        const char *b = strcasestr(req->ctype, "boundary=");
        if (!b) return -1;
        b += 9;
        size_t i = 0;
        while (*b && *b != ';' && *b != ' ' && i + 1 < sizeof boundary) boundary[i++] = *b++;
        boundary[i] = '\0';
    }
    if (!boundary[0]) return -1;

    char delim[260];
    int dl = snprintf(delim, sizeof delim, "--%s", boundary);
    const uint8_t *p = req->body, *end = req->body + req->body_len;

    p = memmem(p, (size_t)(end - p), delim, (size_t)dl);
    while (p) {
        p += dl;
        if (end - p >= 2 && p[0] == '-' && p[1] == '-') break; /* closing delimiter */
        if (end - p < 2 || p[0] != '\r' || p[1] != '\n') return -1;
        p += 2;

        const uint8_t *hend = memmem(p, (size_t)(end - p), "\r\n\r\n", 4);
        if (!hend) return -1;
        size_t hl = (size_t)(hend - p);
        char *hdrs = malloc(hl + 1);
        memcpy(hdrs, p, hl);
        hdrs[hl] = '\0';
        const uint8_t *body = hend + 4;

        /* next boundary: "\r\n--boundary" */
        char next[264];
        int nl = snprintf(next, sizeof next, "\r\n%s", delim);
        const uint8_t *nb = memmem(body, (size_t)(end - body), next, (size_t)nl);
        if (!nb) { free(hdrs); return -1; }

        char name[128] = {0}, fname[512] = {0}, ptype[256] = "text/plain";
        for (char *line = hdrs; line && *line;) {
            char *nl2 = strstr(line, "\r\n");
            if (nl2) *nl2 = '\0';
            if (strncasecmp(line, "content-disposition:", 20) == 0) {
                header_param(line + 20, "name", name, sizeof name);
                header_param(line + 20, "filename", fname, sizeof fname);
            } else if (strncasecmp(line, "content-type:", 13) == 0) {
                const char *v = line + 13;
                while (*v == ' ') v++;
                snprintf(ptype, sizeof ptype, "%s", v);
            }
            line = nl2 ? nl2 + 2 : NULL;
        }
        free(hdrs);

        if (strcmp(name, "file") == 0 && fname[0]) {
            snprintf(up->filename, sizeof up->filename, "%s", fname);
            /* multer exposes only the mime type, not parameters */
            char *semi = strchr(ptype, ';');
            if (semi) *semi = '\0';
            size_t tl = strlen(ptype);
            while (tl > 0 && ptype[tl - 1] == ' ') ptype[--tl] = '\0';
            snprintf(up->mimetype, sizeof up->mimetype, "%s", ptype);
            up->data = body;
            up->len = (size_t)(nb - body);
            return 0;
        }
        p = nb + 2; /* skip the CRLF, land on the delimiter */
    }
    return -1;
}

static void post_upload(http_req_t *req, http_resp_t *resp) {
    upload_t up = {0};
    if (parse_multipart(req, &up) != 0)
        return respond_error(resp, 400, "No file uploaded", NULL);

    if (!mime_allowed(up.mimetype)) {
        char m[300];
        snprintf(m, sizeof m, "File type not supported: %s", up.mimetype);
        return respond_error(resp, 400, m, NULL);
    }
    if (up.len > UPLOAD_LIMIT) return respond_error(resp, 413, "File too large", NULL);

    const char *rtype = strncmp(up.mimetype, "image/", 6) == 0   ? "image"
                        : strncmp(up.mimetype, "video/", 6) == 0 ? "video"
                                                                 : "raw";

    /* public_id = original filename without its last extension */
    char public_id[512];
    snprintf(public_id, sizeof public_id, "%s", up.filename);
    char *dot = strrchr(public_id, '.');
    if (dot) *dot = '\0'; else public_id[0] = '\0';
    if (strlen(public_id) > 400) return respond_error(resp, 400, "File name too long", NULL);

    char err[512], *json = NULL;
    if (cloudinary_upload(rtype, public_id, up.filename, up.mimetype, up.data, up.len, &json, err,
                          sizeof err) != 0) {
        LOGE("Upload error: %s", err);
        return respond_error(resp, 500, "Failed to upload file", err);
    }

    cJSON *cr = cJSON_Parse(json);
    free(json);
    const cJSON *cerr = cr ? cJSON_GetObjectItemCaseSensitive(cr, "error") : NULL;
    const cJSON *url = cr ? cJSON_GetObjectItemCaseSensitive(cr, "secure_url") : NULL;
    if (!cr || cerr || !cJSON_IsString(url)) {
        const cJSON *em = cerr ? cJSON_GetObjectItemCaseSensitive(cerr, "message") : NULL;
        const char *msg = cJSON_IsString(em) ? em->valuestring : "Unexpected response from Cloudinary";
        LOGE("Upload error: %s", msg);
        respond_error(resp, 500, "Failed to upload file", msg);
        cJSON_Delete(cr);
        return;
    }

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "success", 1);
    cJSON_AddStringToObject(o, "message", "File uploaded successfully");
    cJSON_AddStringToObject(o, "url", url->valuestring);
#define COPY(dst, src)                                                    \
    do {                                                                  \
        const cJSON *it = cJSON_GetObjectItemCaseSensitive(cr, src);      \
        if (it) cJSON_AddItemToObject(o, dst, cJSON_Duplicate(it, 1));    \
    } while (0)
    COPY("publicId", "public_id");
    COPY("resourceType", "resource_type");
    COPY("format", "format"); /* absent for raw files, omitted like undefined in JS */
    COPY("size", "bytes");
#undef COPY
    cJSON_Delete(cr);
    respond_json(resp, 200, o);
}

/* ---- dispatcher --------------------------------------------------------- */

static int starts_with(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

void route_request(http_req_t *req, http_resp_t *resp, PGconn **db) {
    const char *path = req->path;
    int is_get = strcmp(req->method, "GET") == 0;

    if (strcmp(req->method, "OPTIONS") == 0) return respond_text(resp, 200, "text/plain; charset=utf-8", "OK");

    if (is_get && strcmp(path, "/") == 0)
        return respond_text(resp, 200, "text/html; charset=utf-8", "Hello World from developer zohaib");

    if (strcmp(req->method, "POST") == 0 && strcmp(path, "/api/cloudinary/upload") == 0)
        return post_upload(req, resp);

    if (is_get && strcmp(path, "/api/stats") == 0) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddItemToObject(o, "instances", stats_instances());
        return respond_json(resp, 200, o);
    }

    const char *pre = "/api/messages/room/";
    if (is_get && starts_with(path, pre)) {
        char seg[1024];
        snprintf(seg, sizeof seg, "%s", path + strlen(pre));
        char *slash = strchr(seg, '/');
        const char *sub = NULL;
        if (slash) {
            *slash = '\0';
            sub = slash + 1;
        }
        url_decode(seg);
        if (!seg[0]) return respond_error(resp, 400, "Room ID is required", NULL);

        if (!sub || !*sub) return get_room_messages(resp, db, seg, req->query);
        if (strcmp(sub, "last") == 0) return get_last_message(resp, db, seg);
        if (strcmp(sub, "info") == 0) return get_room_info(resp, db, seg);
        if (strcmp(sub, "search") == 0) return search_room(resp, db, seg, req->query);
    }

    char m[2200];
    snprintf(m, sizeof m, "<!DOCTYPE html><html><body><pre>Cannot %s %.2000s</pre></body></html>",
             req->method, path);
    respond_text(resp, 404, "text/html; charset=utf-8", m);
}
