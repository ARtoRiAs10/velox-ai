// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef HTTP_PARSER_H
#define HTTP_PARSER_H

#include <string.h>
#include <sys/types.h>

#include "velox.h"

/* Callback signatures. Return 0 on success, non-zero to abort. */
typedef int (*http_on_header)(void *ctx, const char *name, size_t nlen,
                              const char *value, size_t vlen);
typedef int (*http_on_body)(void *ctx, const char *data, size_t len);
typedef int (*http_on_complete)(void *ctx, int status_code);

typedef enum {
    HTTP_REQ,   /* parsing an incoming client request   */
    HTTP_RESP   /* parsing an upstream response           */
} http_type_t;

typedef enum {
    PS_STARTLINE = 0,
    PS_HEADERS,
    PS_BODY_LEN,
    PS_CHUNK_SIZE,
    PS_CHUNK_DATA,
    PS_CHUNK_TRAILER,
    PS_DONE,
    PS_ERROR
} http_state_t;

typedef struct {
    http_type_t type;
    http_state_t state;
    int          error_status;   /* HTTP status to return on protocol error */
    void       *ctx;
    http_on_header on_header;
    http_on_body   on_body;
    http_on_complete on_complete;

    int      http_major;
    int      http_minor;
    int      status_code;
    int      method;            /* 0=GET,1=POST,2=other */
    int      close;             /* connection: close requested */
    char     path[1024];        /* request URI path (for REQ) */
    size_t   path_len;
    int      chunked;           /* Transfer-Encoding: chunked */
    int      has_body;
    size_t   content_length;
    size_t   body_read;

    /* line buffer for parsing header lines / chunk sizes */
    char     line[512];
    size_t   line_len;

    /* temporary header storage */
    char     header_names[MAX_HEADERS][HEADER_NAME_LEN];
    char     header_values[MAX_HEADERS][HEADER_VALUE_LEN];
    size_t   header_count;

    /* chunked framing */
    size_t   chunk_left;
    int      chunk_last;   /* terminal 0-size chunk seen */
} http_parser_t;

/* Initialize parser. */
void http_parser_init(http_parser_t *p, http_type_t type, void *ctx,
                      http_on_header on_header, http_on_body on_body,
                      http_on_complete on_complete);

/* Feed bytes. Returns bytes consumed, or -1 on protocol error. */
ssize_t http_parser_execute(http_parser_t *p, const char *buf, size_t len);

/* Convenience accessors. */
static inline int http_parser_is_done(const http_parser_t *p) {
    return p->state == PS_DONE;
}
static inline int http_parser_is_error(const http_parser_t *p) {
    return p->state == PS_ERROR;
}

static inline int http_parser_is_get(const http_parser_t *p) {
    return p->method == 0;
}

static inline int http_parser_is_metrics(const http_parser_t *p) {
    return p->path_len > 0 && memcmp(p->path, "/metrics", 8) == 0;
}

/* Convenience: check if a header is present (after completion). */
int http_parser_has_header(const http_parser_t *p, const char *name);

/* Convenience: get header value (after completion). Returns len, 0 if absent. */
size_t http_parser_get_header(const http_parser_t *p, const char *name,
                              char *out, size_t out_len);

/* Build an HTTP/1.1 response into a buffer. Returns bytes written. */
size_t http_build_response(char *out, size_t out_len, int status_code,
                           const char *content_type, size_t content_len,
                           int close);

/* Build a 429 rate-limit response. */
size_t http_build_429(char *out, size_t out_len, uint64_t retry_after_sec);

#endif /* HTTP_PARSER_H */
