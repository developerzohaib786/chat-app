#define _GNU_SOURCE
#include <curl/curl.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "config.h"
#include "services.h"

typedef struct {
    char *data;
    size_t len;
} sbuf_t;

static size_t write_cb(char *p, size_t sz, size_t nm, void *ud) {
    sbuf_t *b = ud;
    size_t n = sz * nm;
    if (b->len + n > (1u << 20)) return 0; /* a reply bigger than 1 MiB is not Cloudinary */
    b->data = xrealloc(b->data, b->len + n + 1);
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

static void sha1_hex(const char *in, char out[41]) {
    unsigned char d[SHA_DIGEST_LENGTH];
    SHA1((const unsigned char *)in, strlen(in), d);
    for (int i = 0; i < SHA_DIGEST_LENGTH; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

int cloudinary_upload(const char *resource_type, const char *public_id,
                      const char *filename, const char *mimetype,
                      const void *data, size_t len, char **resp_json,
                      char *err, size_t errn) {
    *resp_json = NULL;
    if (!cfg.cld_key[0] || !cfg.cld_secret[0]) {
        snprintf(err, errn, "Cloudinary credentials are not configured");
        return -1;
    }

    char ts[32];
    snprintf(ts, sizeof ts, "%lld", wall_ms() / 1000);

    /* Signature = sha1( sorted "k=v&k=v" of signed params + api_secret ).
     * resource_type and file are not part of the signature. */
    char to_sign[2048];
    if (public_id && *public_id)
        snprintf(to_sign, sizeof to_sign, "folder=%s&public_id=%s&timestamp=%s%s",
                 cfg.cld_folder, public_id, ts, cfg.cld_secret);
    else
        snprintf(to_sign, sizeof to_sign, "folder=%s&timestamp=%s%s", cfg.cld_folder, ts,
                 cfg.cld_secret);
    char sig[41];
    sha1_hex(to_sign, sig);

    char url[512];
    snprintf(url, sizeof url, "https://api.cloudinary.com/v1_1/%s/%s/upload", cfg.cld_name,
             resource_type);

    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(err, errn, "curl init failed");
        return -1;
    }
    curl_mime *mime = curl_mime_init(curl);
    curl_mimepart *part;

#define FIELD(name, val)                         \
    part = curl_mime_addpart(mime);              \
    curl_mime_name(part, name);                  \
    curl_mime_data(part, val, CURL_ZERO_TERMINATED)

    FIELD("api_key", cfg.cld_key);
    FIELD("timestamp", ts);
    FIELD("signature", sig);
    FIELD("folder", cfg.cld_folder);
    if (public_id && *public_id) { FIELD("public_id", public_id); }
#undef FIELD

    part = curl_mime_addpart(mime);
    curl_mime_name(part, "file");
    curl_mime_data(part, data, len);
    curl_mime_filename(part, filename && *filename ? filename : "upload");
    if (mimetype && *mimetype) curl_mime_type(part, mimetype);

    sbuf_t out = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 600L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(curl);
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_mime_free(mime);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        snprintf(err, errn, "%s", curl_easy_strerror(rc));
        free(out.data);
        return -1;
    }
    /* Cloudinary returns {"error":{"message":...}} with a 4xx on failure; the
     * caller inspects the JSON, so hand it back whatever the status was. */
    (void)http;
    *resp_json = out.data ? out.data : strdup("{}");
    return 0;
}
