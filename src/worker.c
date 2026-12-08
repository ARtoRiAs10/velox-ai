// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#define _DEFAULT_SOURCE

#include "worker.h"
#include "http_parser.h"
#include "ring.h"
#include "metrics.h"
#include "budget.h"
#include "guardrail.h"
#include "exporter.h"
#include "ui_assets.h"
#include "tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netdb.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_EVENTS      128
#define BACKLOG         4096
#define CTX_RING        RING_SIZE       /* per-connection byte ring */
#define REQ_BODY_MAX    2048
#define RESP_BUF_MAX    16384
#define UP_HEAD_MAX     4096
#define CONNECT_TIMEOUT_NS (5ULL * 1000000000ULL)
#define CLIENT_READ_TIMEOUT_NS (10ULL * 1000000000ULL)
#define DRAIN_TIMEOUT_NS (5ULL * 1000000000ULL)
#define USAGE_TAIL_MAX     4096

enum conn_state {
    ST_READ_REQ = 0,
    ST_CONNECT,
    ST_TLS_HANDSHAKE,
    ST_SEND_REQ,
    ST_READ_RESP,
    ST_DONE_SEND,
    ST_DONE
};

struct conn_ctx;

struct epoll_tag {
    struct conn_ctx *c;
    uint64_t         gen;
    int              is_upstream;
};

struct conn_ctx {
    int      cfd;
    int      ufd;
    velox_conn_t up;
    uint64_t id;
    uint64_t gen;
    int      state;
    uint64_t req_start;

    struct epoll_tag tag_c;
    struct epoll_tag tag_u;

    ring_t   cin;        /* bytes read from client, not yet parsed */
    ring_t   cout;       /* bytes destined for client */
    ring_t   uout;       /* bytes destined for upstream */

    http_parser_t *reqp;

    char     req_body[REQ_BODY_MAX];
    size_t   req_body_len;
    int      req_body_overflow;
    char     api_key[KEY_LEN];
    char     budget_key[KEY_LEN];
    int      budget_reserved;
    char     req_model[MODEL_NAME_LEN];
    char     usage_tail[USAGE_TAIL_MAX];
    size_t   usage_len;
    uint64_t resp_bytes;

    int      is_get;
    int      is_metrics;
    int      is_sse;

    /* upstream selection */
    int      up_idx;
    uint32_t tried_mask;
    int      attempts;
    uint64_t connect_start;

    /* response head, retained until we decide whether to fall back */
    char     up_head[UP_HEAD_MAX];
    size_t   up_head_len;
    int      up_head_done;
    int      up_status;
    int      head_sent;
    int      resp_chunked;

    /* caching */
    int      cacheable;
    int      cache_checked;
    int      cache_hit;
    char    *cache_buf;
    size_t   cache_len;
    int      cache_overflow;

    int      upstream_eof;
};

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_reload_pending = 0;
static void (*g_reload_cb)(void) = NULL;
static cache_t *g_worker_cache = NULL;
static _Atomic uint64_t g_conn_gen = 0;
static uint64_t g_read_timeout_ns = CLIENT_READ_TIMEOUT_NS;

static void handle_reload(int sig) {
    (void)sig;
    g_reload_pending = 1;
}

void worker_set_reload_cb(void (*cb)(void)) {
    g_reload_cb = cb;
}

static int set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* ------------------------------------------------------------------ parsing */

static int capture_body(void *ctx, const char *data, size_t len) {
    struct conn_ctx *c = (struct conn_ctx *)ctx;
    size_t room = REQ_BODY_MAX - c->req_body_len;
    if (len > room) {
        c->req_body_overflow = 1;
        len = room;
    }
    if (len > 0) {
        memcpy(c->req_body + c->req_body_len, data, len);
        c->req_body_len += len;
    }
    return 0;
}

static int capture_header(void *ctx, const char *name, size_t nlen,
                          const char *value, size_t vlen) {
    struct conn_ctx *c = (struct conn_ctx *)ctx;
    if (nlen == 13 && strncasecmp(name, "authorization", nlen) == 0) {
        const char *prefix = "Bearer ";
        size_t plen = strlen(prefix);
        if (vlen > plen && strncasecmp(value, prefix, plen) == 0) {
            size_t klen = vlen - plen;
            if (klen >= KEY_LEN) klen = KEY_LEN - 1;
            memcpy(c->api_key, value + plen, klen);
            c->api_key[klen] = '\0';
        }
    }
    return 0;
}

/* Case-sensitive JSON fragment helpers: sufficient for the deterministic,
 * non-streaming chat completions this gateway caches. */
static int json_has_temperature_zero(const char *body, size_t len) {
    const char *p = body;
    const char *end = body + len;
    static const char key[] = "\"temperature\"";
    while (p < end) {
        const char *q = memmem(p, (size_t)(end - p), key, sizeof(key) - 1);
        if (q == NULL) return 0;
        q += sizeof(key) - 1;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end || *q != ':') { p = q; continue; }
        q++;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q < end && *q == '0') {
            q++;
            if (q >= end || (*q != '.' && *q != 'e' && *q != 'E' &&
                             *q != '0' && *q != '1' && *q != '2' &&
                             *q != '3' && *q != '4' && *q != '5' &&
                             *q != '6' && *q != '7' && *q != '8' &&
                             *q != '9')) {
                return 1;
            }
        }
        p = q;
    }
    return 0;
}

static int json_stream_true(const char *body, size_t len) {
    const char *p = body;
    const char *end = body + len;
    static const char key[] = "\"stream\"";
    while (p < end) {
        const char *q = memmem(p, (size_t)(end - p), key, sizeof(key) - 1);
        if (q == NULL) return 0;
        q += sizeof(key) - 1;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q >= end || *q != ':') { p = q; continue; }
        q++;
        while (q < end && (*q == ' ' || *q == '\t')) q++;
        if (q < end && *q == 't') return 1;
        p = q;
    }
    return 0;
}

static int path_matches(const http_parser_t *p, const char *path) {
    size_t n = strlen(path);
    if (p->path_len < n) return 0;
    if (memcmp(p->path, path, n) != 0) return 0;
    return (p->path_len == n || p->path[n] == '?');
}

static int is_cacheable(const struct conn_ctx *c) {
    if (c->is_get || c->req_body_len == 0 || c->req_body_overflow) return 0;
    if (json_stream_true(c->req_body, c->req_body_len)) return 0;
    return json_has_temperature_zero(c->req_body, c->req_body_len);
}

/* ------------------------------------------------------------- ring helpers */

static int flush_fd(int fd, ring_t *ring) {
    for (;;) {
        size_t avail = 0;
        const uint8_t *ptr = ring_read_ptr(ring, &avail);
        if (avail == 0) return 1;
        ssize_t w = write(fd, ptr, avail);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        ring_consume(ring, (size_t)w);
    }
}

static int flush_client(struct conn_ctx *c) {
    return flush_fd(c->cfd, &c->cout);
}

static int flush_upstream(struct conn_ctx *c) {
    if (c->ufd < 0) return -1;
    for (;;) {
        size_t avail = 0;
        const uint8_t *ptr = ring_read_ptr(&c->uout, &avail);
        if (avail == 0) return 1;
        ssize_t w = velox_conn_write(&c->up, ptr, avail);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (w == 0) return 0;
        ring_consume(&c->uout, (size_t)w);
    }
}

static void cache_append(struct conn_ctx *c, const char *data, size_t len) {
    if (!c->cacheable || c->cache_buf == NULL || c->cache_overflow) return;
    if (c->cache_len + len > RESP_BUF_MAX) {
        c->cache_overflow = 1;
        return;
    }
    memcpy(c->cache_buf + c->cache_len, data, len);
    c->cache_len += len;
}

/* ------------------------------------------------------------- response I/O */

static int send_bytes(struct conn_ctx *c, const char *data, size_t len) {
    if (len == 0) return 0;
    size_t written = ring_write(&c->cout, data, len);
    if (written != len) {
        /* Flush what we can and retry the remainder once. */
        if (flush_client(c) < 0) return -1;
        size_t rest = len - written;
        if (rest > 0) {
            size_t w2 = ring_write(&c->cout, data + written, rest);
            if (w2 != rest) return -1;
        }
    }
    return 0;
}

static int send_simple(struct conn_ctx *c, int code, const char *ctype,
                       const char *body, size_t body_len,
                       const char *extra_headers) {
    char head[1024];
    const char *reason = "OK";
    switch (code) {
    case 200: reason = "OK"; break;
    case 400: reason = "Bad Request"; break;
    case 402: reason = "Payment Required"; break;
    case 408: reason = "Request Timeout"; break;
    case 413: reason = "Payload Too Large"; break;
    case 431: reason = "Request Header Fields Too Large"; break;
    case 404: reason = "Not Found"; break;
    case 405: reason = "Method Not Allowed"; break;
    case 429: reason = "Too Many Requests"; break;
    case 502: reason = "Bad Gateway"; break;
    case 503: reason = "Service Unavailable"; break;
    default: reason = "Error"; break;
    }
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n",
                     code, reason, ctype ? ctype : "text/plain", body_len);
    if (n < 0 || (size_t)n >= sizeof(head)) return -1;
    size_t hn = (size_t)n;
    if (extra_headers != NULL) {
        size_t el = strlen(extra_headers);
        if (hn + el + 2 >= sizeof(head)) return -1;
        memcpy(head + hn, extra_headers, el);
        hn += el;
    }
    if (hn + 2 >= sizeof(head)) return -1;
    head[hn++] = '\r';
    head[hn++] = '\n';
    if (send_bytes(c, head, hn) < 0) return -1;
    if (body_len > 0 && send_bytes(c, body, body_len) < 0) return -1;
    return 0;
}

static int serve_429(struct conn_ctx *c, uint64_t retry_after_ns) {
    char extra[64];
    uint64_t sec = retry_after_ns / 1000000000ULL;
    if (sec == 0) sec = 1;
    snprintf(extra, sizeof(extra), "Retry-After: %llu\r\n",
             (unsigned long long)sec);
    static const char body[] = "{\"error\":\"rate limit exceeded\"}";
    metrics_inc_req_429();
    if (send_simple(c, 429, "application/json", body, sizeof(body) - 1,
                    extra) != 0) return -1;
    c->state = ST_DONE_SEND;
    return 0;
}

static int serve_402(struct conn_ctx *c) {
    static const char body[] =
        "{\"error\": {\"type\": \"budget_exceeded\", "
        "\"code\": \"daily_cap_reached\"}}";
    if (send_simple(c, 402, "application/json", body, sizeof(body) - 1,
                    NULL) != 0) return -1;
    metrics_inc_req_err();
    c->state = ST_DONE_SEND;
    return 0;
}

static int serve_guardrail_block(struct conn_ctx *c, const char *rule) {
    char body[GUARDRAIL_RULE_LEN + 96];
    int n = snprintf(body, sizeof(body),
                     "{\"error\": {\"type\": \"guardrail_blocked\", "
                     "\"rule\": \"%s\"}}", rule ? rule : "unknown");
    if (n < 0 || (size_t)n >= sizeof(body)) return -1;
    if (send_simple(c, 400, "application/json", body, (size_t)n, NULL) != 0) {
        return -1;
    }
    metrics_inc_req_err();
    c->state = ST_DONE_SEND;
    return 0;
}

static int serve_http_error(struct conn_ctx *c, int code) {
    char body[160];
    const char *type = "bad_request";
    if (code == 408) type = "request_timeout";
    else if (code == 413) type = "payload_too_large";
    else if (code == 431) type = "headers_too_large";
    int n = snprintf(body, sizeof(body),
                     "{\"error\": {\"type\": \"%s\"}}", type);
    if (n < 0 || (size_t)n >= sizeof(body)) return -1;
    if (send_simple(c, code, "application/json", body, (size_t)n, NULL) != 0) {
        return -1;
    }
    metrics_inc_req_err();
    c->state = ST_DONE_SEND;
    return 0;
}

static void usage_capture(struct conn_ctx *c, const char *data, size_t len) {
    if (len == 0) return;
    if (len >= sizeof(c->usage_tail)) {
        memcpy(c->usage_tail, data + len - sizeof(c->usage_tail),
               sizeof(c->usage_tail));
        c->usage_len = sizeof(c->usage_tail);
        return;
    }
    if (c->usage_len + len > sizeof(c->usage_tail)) {
        size_t drop = c->usage_len + len - sizeof(c->usage_tail);
        memmove(c->usage_tail, c->usage_tail + drop, c->usage_len - drop);
        c->usage_len -= drop;
    }
    memcpy(c->usage_tail + c->usage_len, data, len);
    c->usage_len += len;
}

static void budget_finalize_response(struct conn_ctx *c) {
    if (c->budget_key[0] == '\0') return;
    uint64_t prompt = 0;
    uint64_t completion = 0;
    if (c->usage_len > 0 &&
        budget_extract_usage(c->usage_tail, c->usage_len,
                             &prompt, &completion)) {
        budget_add_usage(&g_budget, c->budget_key, c->req_model,
                         prompt, completion);
    } else if (c->resp_bytes > 0) {
        budget_add_estimate(&g_budget, c->budget_key, c->req_model,
                            c->resp_bytes);
    } else {
        budget_release(&g_budget, c->budget_key);
    }
    c->budget_reserved = 0;
    c->usage_len = 0;
    c->resp_bytes = 0;
}

static int serve_dashboard(struct conn_ctx *c) {
    size_t total = 0;
    for (size_t i = 0; i < VELOX_DASHBOARD_PART_COUNT; i++) {
        total += strlen(VELOX_DASHBOARD_PARTS[i]);
    }
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: text/html; charset=utf-8\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n\r\n", total);
    if (n < 0 || (size_t)n >= sizeof(head)) return -1;
    if (send_bytes(c, head, (size_t)n) < 0) return -1;
    for (size_t i = 0; i < VELOX_DASHBOARD_PART_COUNT; i++) {
        const char *part = VELOX_DASHBOARD_PARTS[i];
        if (send_bytes(c, part, strlen(part)) < 0) return -1;
    }
    metrics_inc_req_ok();
    c->state = ST_DONE_SEND;
    return 0;
}

static int serve_cache_hit(struct conn_ctx *c, const char *resp, size_t rlen) {
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: application/json\r\n"
                     "X-Velox-Cache: HIT\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n\r\n", rlen);
    if (n < 0 || (size_t)n >= sizeof(head)) return -1;
    if (send_bytes(c, head, (size_t)n) < 0) return -1;
    if (send_bytes(c, resp, rlen) < 0) return -1;
    metrics_inc_req_ok();
    metrics_inc_cache_hit();
    c->state = ST_DONE_SEND;
    return 0;
}

/* --------------------------------------------------------------- upstream */

static int pick_next_upstream(upstream_pool_t *pool, uint32_t tried,
                              uint64_t now_ns) {
    if (pool == NULL || pool->count == 0) return -1;
    size_t n = pool->count;
    size_t start = pool->current % n;
    for (size_t i = 0; i < n; i++) {
        size_t idx = (start + i) % n;
        if (idx >= n) continue;
        if ((tried & (1u << idx)) != 0) continue;
        upstream_t *u = &pool->items[idx];
        if (u->state == UP_UNHEALTHY) {
            if (now_ns >= u->fail_until) {
                u->state = UP_HEALTHY;
                u->fail_count = 0;
            } else {
                continue;
            }
        }
        pool->current = (idx + 1) % n;
        return (int)idx;
    }
    return -1;
}

static int close_upstream(struct conn_ctx *c, int epoll_fd) {
    if (c->ufd >= 0) {
        int fd = c->ufd;
        epoll_ctl(epoll_fd, EPOLL_CTL_DEL, fd, NULL);
        velox_conn_cleanup(&c->up);
        close(fd);
        c->ufd = -1;
        return 1;
    }
    return 0;
}

static void build_upstream_path(const upstream_cfg_t *up,
                                const http_parser_t *reqp,
                                char *out, size_t out_len) {
    const char *client = (reqp->path_len > 0) ? reqp->path
                                               : "/v1/chat/completions";
    if (up->path_prefix[0] == '\0') {
        snprintf(out, out_len, "%s", client);
        return;
    }
    const char *suffix = client;
    if (strncmp(suffix, "/v1/", 4) == 0) {
        suffix += 3; /* "/v1/chat..." -> "/chat..." */
    } else if (strcmp(suffix, "/v1") == 0) {
        suffix = "";
    }
    snprintf(out, out_len, "%s%s", up->path_prefix, suffix);
}

static int build_upstream_request(struct conn_ctx *c, upstream_pool_t *pool) {
    const upstream_cfg_t *up = &pool->items[c->up_idx].cfg;
    char req[REQ_BODY_MAX + 2048];
    char path[1280];
    build_upstream_path(up, c->reqp, path, sizeof(path));

    char host_header[320];
    if ((up->use_ssl && up->port == 443) ||
        (!up->use_ssl && up->port == 80)) {
        snprintf(host_header, sizeof(host_header), "%s", up->host);
    } else {
        snprintf(host_header, sizeof(host_header), "%s:%u",
                 up->host, (unsigned)up->port);
    }

    int n = snprintf(req, sizeof(req),
                     "POST %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "Content-Type: application/json\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n",
                     path, host_header, c->req_body_len);
    if (n < 0 || (size_t)n >= sizeof(req)) return -1;
    size_t len = (size_t)n;

    if (up->auth_header[0] != '\0') {
        int k = snprintf(req + len, sizeof(req) - len,
                         "Authorization: %s\r\n", up->auth_header);
        if (k < 0 || len + (size_t)k >= sizeof(req)) return -1;
        len += (size_t)k;
    } else if (c->api_key[0] != '\0') {
        int k = snprintf(req + len, sizeof(req) - len,
                         "Authorization: Bearer %s\r\n", c->api_key);
        if (k < 0 || len + (size_t)k >= sizeof(req)) return -1;
        len += (size_t)k;
    }

    if (len + 2 >= sizeof(req)) return -1;
    req[len++] = '\r';
    req[len++] = '\n';
    if (c->req_body_len > 0) {
        if (len + c->req_body_len > sizeof(req)) return -1;
        memcpy(req + len, c->req_body, c->req_body_len);
        len += c->req_body_len;
    }
    if (ring_write(&c->uout, req, len) != len) return -1;
    return 0;
}

static int send_503(struct conn_ctx *c) {
    static const char body[] = "{\"error\":\"no healthy upstream\"}";
    if (send_simple(c, 503, "application/json", body, sizeof(body) - 1,
                    NULL) != 0) return -1;
    metrics_inc_req_err();
    c->state = ST_DONE_SEND;
    return 0;
}

static int find_head_end(const char *buf, size_t len) {
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            return (int)i;
        }
    }
    return -1;
}

static int extract_status(const char *head, size_t len) {
    const char *nl = memchr(head, '\n', len);
    if (nl == NULL) return 0;
    const char *p = head;
    while (p < nl && *p != ' ') p++;
    while (p < nl && *p == ' ') p++;
    return atoi(p);
}

static int head_has_chunked(const char *head, size_t len) {
    for (size_t i = 0; i + 17 < len; i++) {
        if (strncasecmp(head + i, "Transfer-Encoding", 17) == 0) {
            const char *p = head + i;
            const char *end = head + len;
            while (p < end && *p != '\r' && *p != '\n') {
                if (strncasecmp(p, "chunked", 7) == 0) return 1;
                p++;
            }
        }
    }
    return 0;
}

static void reset_upstream_response(struct conn_ctx *c) {
    c->up_head_len = 0;
    c->up_head_done = 0;
    c->up_status = 0;
    c->head_sent = 0;
    c->resp_chunked = 0;
    c->upstream_eof = 0;
    c->cache_len = 0;
    c->cache_overflow = 0;
    c->usage_len = 0;
    c->resp_bytes = 0;
    ring_consume(&c->uout, ring_avail(&c->uout));
}

static void process_upstream(struct conn_ctx *c, upstream_pool_t *pool,
                             int epoll_fd);

static void upstream_failed(struct conn_ctx *c, upstream_pool_t *pool,
                            int epoll_fd, int count_failure) {
    uint64_t now = velox_now_ns();
    if (count_failure && c->up_idx >= 0) {
        upstream_record_fail(pool, (size_t)c->up_idx, now);
    }
    close_upstream(c, epoll_fd);
    reset_upstream_response(c);
    c->state = ST_CONNECT;
    c->connect_start = now;
    c->attempts++;
    if (c->attempts > 1) metrics_inc_fallback();
    /* begin_connect is driven below */
}

static void begin_connect(struct conn_ctx *c, upstream_pool_t *pool,
                          int epoll_fd);

static int connect_upstream(const upstream_cfg_t *up) {
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char portbuf[16];
    snprintf(portbuf, sizeof(portbuf), "%u", (unsigned)up->port);
    if (getaddrinfo(up->host, portbuf, &hints, &res) != 0) {
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int candidate = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (candidate < 0) continue;
        if (set_nonblock(candidate) != 0) {
            close(candidate);
            continue;
        }
        int rc = connect(candidate, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0 || errno == EINPROGRESS) {
            fd = candidate;
            break;
        }
        close(candidate);
    }
    freeaddrinfo(res);
    return fd;
}

static void after_connect(struct conn_ctx *c, upstream_pool_t *pool,
                          int epoll_fd) {
    const upstream_cfg_t *up = &pool->items[c->up_idx].cfg;
    if (velox_conn_init(&c->up, c->ufd, up->use_ssl, up->host) != 0) {
        upstream_failed(c, pool, epoll_fd, 1);
        begin_connect(c, pool, epoll_fd);
        return;
    }
    if (up->use_ssl) {
        c->state = ST_TLS_HANDSHAKE;
        int hs = velox_conn_handshake(&c->up);
        if (hs < 0) {
            upstream_failed(c, pool, epoll_fd, 1);
            begin_connect(c, pool, epoll_fd);
            return;
        }
        if (hs == 0) return;
    }
    c->state = ST_SEND_REQ;
    if (build_upstream_request(c, pool) != 0) {
        upstream_failed(c, pool, epoll_fd, 1);
        begin_connect(c, pool, epoll_fd);
        return;
    }
    int fr = flush_upstream(c);
    if (fr < 0) {
        upstream_failed(c, pool, epoll_fd, 1);
        begin_connect(c, pool, epoll_fd);
        return;
    }
    if (fr == 1 && ring_empty(&c->uout)) {
        c->state = ST_READ_RESP;
        process_upstream(c, pool, epoll_fd);
    }
}

static void begin_connect(struct conn_ctx *c, upstream_pool_t *pool,
                          int epoll_fd) {
    (void)epoll_fd;
    uint64_t now = velox_now_ns();
    for (;;) {
        int idx = pick_next_upstream(pool, c->tried_mask, now);
        if (idx < 0) {
            send_503(c);
            return;
        }
        c->tried_mask |= (uint32_t)(1u << idx);
        c->up_idx = idx;
        const upstream_cfg_t *up = &pool->items[idx].cfg;

        int fd = connect_upstream(up);
        if (fd < 0) {
            upstream_record_fail(pool, (size_t)idx, now);
            continue;
        }
        c->ufd = fd;
        c->state = ST_CONNECT;
        c->connect_start = now;
        return;
    }
}

static void finish_connect(struct conn_ctx *c, upstream_pool_t *pool,
                           int epoll_fd) {
    int err = 0;
    socklen_t elen = sizeof(err);
    if (getsockopt(c->ufd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0) {
        err = errno;
    }
    if (err != 0) {
        upstream_failed(c, pool, epoll_fd, 1);
        begin_connect(c, pool, epoll_fd);
        return;
    }
    after_connect(c, pool, epoll_fd);
}

/* Handle a block of bytes received from the upstream. The caller guarantees
 * that c->cout has room for the upstream response head plus this block. */
static void handle_upstream_bytes(struct conn_ctx *c, const char *data,
                                  size_t len, upstream_pool_t *pool,
                                  int epoll_fd) {
    if (!c->up_head_done) {
        size_t room = UP_HEAD_MAX - c->up_head_len;
        size_t take = (len < room) ? len : room;
        memcpy(c->up_head + c->up_head_len, data, take);
        c->up_head_len += take;
        int end = find_head_end(c->up_head, c->up_head_len);
        if (end < 0) {
            if (c->up_head_len == UP_HEAD_MAX) {
                upstream_failed(c, pool, epoll_fd, 1);
                begin_connect(c, pool, epoll_fd);
            }
            return;
        }
        c->up_head_done = 1;
        c->up_status = extract_status(c->up_head, c->up_head_len);
        c->resp_chunked = head_has_chunked(c->up_head, c->up_head_len);

        if ((c->up_status == HTTP_TOO_MANY || c->up_status >= 500) &&
            !c->head_sent) {
            upstream_failed(c, pool, epoll_fd, 1);
            begin_connect(c, pool, epoll_fd);
            return;
        }

        size_t head_len = (size_t)end + 4;
        if (ring_write(&c->cout, c->up_head, head_len) != head_len) {
            c->state = ST_DONE;
            return;
        }
        c->head_sent = 1;
        if (c->up_status != 200) c->cacheable = 0;

        /* Any bytes after the header that were already buffered. */
        size_t buffered = c->up_head_len - head_len;
        if (buffered > 0) {
            if (ring_write(&c->cout, c->up_head + head_len, buffered) != buffered) {
                c->state = ST_DONE;
                return;
            }
            cache_append(c, c->up_head + head_len, buffered);
            usage_capture(c, c->up_head + head_len, buffered);
            c->resp_bytes += (uint64_t)buffered;
            metrics_add_sse_bytes((uint64_t)buffered);
        }
        /* Bytes from this read that did not fit into up_head. */
        if (take < len) {
            size_t body_len = len - take;
            if (ring_write(&c->cout, data + take, body_len) != body_len) {
                c->state = ST_DONE;
                return;
            }
            cache_append(c, data + take, body_len);
            usage_capture(c, data + take, body_len);
            c->resp_bytes += (uint64_t)body_len;
            metrics_add_sse_bytes((uint64_t)body_len);
        }
        return;
    }

    if (ring_write(&c->cout, data, len) != len) {
        c->state = ST_DONE;
        return;
    }
    cache_append(c, data, len);
    usage_capture(c, data, len);
    c->resp_bytes += (uint64_t)len;
    metrics_add_sse_bytes((uint64_t)len);
}

static void finish_response(struct conn_ctx *c, cache_t *cache,
                            upstream_pool_t *pool, int epoll_fd) {
    budget_finalize_response(c);
    if (c->cacheable && c->cache_buf != NULL && !c->cache_overflow &&
        c->up_status == HTTP_OK && !c->resp_chunked && c->head_sent &&
        c->cache_len > 0) {
        cache_put(cache, c->req_body, c->req_body_len,
                  c->cache_buf, c->cache_len);
    }
    if (c->up_idx >= 0 && c->head_sent) {
        upstream_record_ok(pool, (size_t)c->up_idx,
                           velox_now_ns() - c->connect_start);
    }
    close_upstream(c, epoll_fd);
    metrics_inc_req_ok();
    c->state = ST_DONE_SEND;
}

static void process_upstream(struct conn_ctx *c, upstream_pool_t *pool,
                             int epoll_fd) {
    char tmp[8192];
    for (;;) {
        if (c->ufd < 0 || c->state != ST_READ_RESP) return;
        size_t space = ring_space(&c->cout);
        if (space <= UP_HEAD_MAX) {
            if (flush_client(c) < 0) { c->state = ST_DONE; return; }
            space = ring_space(&c->cout);
            if (space <= UP_HEAD_MAX) return; /* wait for client to drain */
        }
        size_t cap = space - UP_HEAD_MAX;
        if (cap > sizeof(tmp)) cap = sizeof(tmp);
        ssize_t r = velox_conn_read(&c->up, tmp, cap);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            if (!c->head_sent) {
                upstream_failed(c, pool, epoll_fd, 1);
                begin_connect(c, pool, epoll_fd);
            } else {
                budget_finalize_response(c);
                c->state = ST_DONE;
            }
            return;
        }
        if (r == 0) {
            if (!c->head_sent) {
                upstream_failed(c, pool, epoll_fd, 1);
                begin_connect(c, pool, epoll_fd);
                return;
            }
            c->upstream_eof = 1;
            finish_response(c, g_worker_cache, pool, epoll_fd);
            return;
        }
        handle_upstream_bytes(c, tmp, (size_t)r, pool, epoll_fd);
        if (c->state != ST_READ_RESP) return;
        if (flush_client(c) < 0) { c->state = ST_DONE; return; }
    }
}

/* ------------------------------------------------------------ request flow */

static int read_client_all(struct conn_ctx *c) {
    for (;;) {
        size_t avail = 0;
        uint8_t *ptr = ring_write_ptr(&c->cin, &avail);
        if (avail == 0) return 0;
        ssize_t r = read(c->cfd, ptr, avail);
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (r == 0) return 1; /* EOF */
        ring_commit(&c->cin, (size_t)r);
    }
}

static int parse_client_request(struct conn_ctx *c) {
    for (;;) {
        size_t avail = 0;
        const uint8_t *ptr = ring_read_ptr(&c->cin, &avail);
        if (avail == 0) return 0;
        ssize_t n = http_parser_execute(c->reqp, (const char *)ptr, avail);
        if (n < 0) return -1;
        ring_consume(&c->cin, (size_t)n);
        if (http_parser_is_done(c->reqp)) return 1;
        if (http_parser_is_error(c->reqp)) return -1;
        if ((size_t)n < avail) return 0;
    }
}

static void start_request(struct conn_ctx *c, ratelimit_t *rl, cache_t *cache,
                          upstream_pool_t *pool, int epoll_fd) {
    uint64_t now = velox_now_ns();
    metrics_inc_req_total();

    c->is_get = http_parser_is_get(c->reqp);
    c->is_metrics = c->is_get && http_parser_is_metrics(c->reqp);

    if (!c->is_get &&
        (c->req_body_overflow || c->reqp->content_length > REQ_BODY_MAX)) {
        if (serve_http_error(c, HTTP_PAYLOAD_TOO_LARGE) != 0) {
            c->state = ST_DONE;
        }
        return;
    }

    if (c->is_metrics) {
        char buf[16384];
        size_t n = metrics_render(buf, sizeof(buf));
        if (n >= sizeof(buf)) n = sizeof(buf) - 1;
        for (size_t i = 0; i < pool->count && n < sizeof(buf); i++) {
            const upstream_t *u = &pool->items[i];
            int w = snprintf(buf + n, sizeof(buf) - n,
                "velox_upstream_requests_total{provider=\"%s:%u\"} %llu\n"
                "velox_upstream_failures_total{provider=\"%s:%u\"} %llu\n"
                "velox_upstream_latency_p50_ms{provider=\"%s:%u\"} %.3f\n"
                "velox_upstream_latency_p99_ms{provider=\"%s:%u\"} %.3f\n",
                u->cfg.host, (unsigned)u->cfg.port,
                (unsigned long long)u->total_req,
                u->cfg.host, (unsigned)u->cfg.port,
                (unsigned long long)u->total_fail,
                u->cfg.host, (unsigned)u->cfg.port,
                (double)u->latency_p50_ns / 1e6,
                u->cfg.host, (unsigned)u->cfg.port,
                (double)u->latency_p99_ns / 1e6);
            if (w < 0) break;
            n += (size_t)w;
        }
        if (n < sizeof(buf)) {
            n += budget_render_metrics(&g_budget, buf + n, sizeof(buf) - n);
        }
        if (n < sizeof(buf)) {
            n += guardrail_render_metrics(&g_guardrail, buf + n,
                                          sizeof(buf) - n);
        }
        if (n >= sizeof(buf)) n = sizeof(buf) - 1;
        if (send_simple(c, 200, "text/plain; version=0.0.4", buf, n, NULL) != 0) {
            c->state = ST_DONE;
            return;
        }
        metrics_inc_req_ok();
        c->state = ST_DONE_SEND;
        return;
    }

    if (c->is_get) {
        if (path_matches(c->reqp, "/dashboard")) {
            if (serve_dashboard(c) != 0) c->state = ST_DONE;
            return;
        }
        if (path_matches(c->reqp, "/api/stats")) {
            char stats[8192];
            size_t sn = exporter_render_stats(stats, sizeof(stats), pool);
            if (send_simple(c, 200, "application/json", stats, sn, NULL) != 0) {
                c->state = ST_DONE;
                return;
            }
            metrics_inc_req_ok();
            c->state = ST_DONE_SEND;
            return;
        }
        static const char body[] = "{\"error\":\"not found\"}";
        send_simple(c, 404, "application/json", body, sizeof(body) - 1, NULL);
        metrics_inc_req_err();
        c->state = ST_DONE_SEND;
        return;
    }
    if (c->reqp->method != 1) {
        static const char body[] = "{\"error\":\"method not allowed\"}";
        send_simple(c, 405, "application/json", body, sizeof(body) - 1, NULL);
        metrics_inc_req_err();
        c->state = ST_DONE_SEND;
        return;
    }

    const char *key = c->api_key;
    if (key[0] == '\0') {
        /* Single-tenant deployments may omit Authorization; apply the first
         * configured key so limits are still enforced. */
        key = (rl->count > 0) ? rl->entries[0].key : "default-key";
    }
    int configured = 0;
    for (size_t i = 0; i < rl->count; i++) {
        if (strcmp(rl->entries[i].key, key) == 0) {
            configured = 1;
            break;
        }
    }
    if (configured) {
        uint64_t retry = 0;
        if (!ratelimit_check(rl, key, now, &retry)) {
            if (serve_429(c, retry) != 0) c->state = ST_DONE;
            return;
        }
    }

    strncpy(c->budget_key, key, KEY_LEN - 1);
    c->budget_key[KEY_LEN - 1] = '\0';
    if (!budget_check(&g_budget, c->budget_key)) {
        if (serve_402(c) != 0) c->state = ST_DONE;
        return;
    }
    c->budget_reserved = 1;

    if (c->req_body_len > 0 && !c->req_body_overflow) {
        guardrail_result_t gr;
        if (guardrail_evaluate(&g_guardrail, c->req_body, c->req_body_len,
                               &gr)) {
            if (serve_guardrail_block(c, gr.rule) != 0) c->state = ST_DONE;
            return;
        }
        if (!budget_extract_model(c->req_body, c->req_body_len, c->req_model,
                                  sizeof(c->req_model))) {
            c->req_model[0] = '\0';
        }
    }

    if (c->req_body_len > 0 && !c->req_body_overflow &&
        json_stream_true(c->req_body, c->req_body_len)) {
        c->is_sse = 1;
        metrics_inc_sse_active();
    }

    c->cacheable = is_cacheable(c);
    if (c->cacheable) {
        c->cache_checked = 1;
        metrics_inc_cache_lookup();
        const char *resp = NULL;
        size_t rlen = 0;
        if (cache_get(cache, c->req_body, c->req_body_len, &resp, &rlen)) {
            c->cache_hit = 1;
            if (serve_cache_hit(c, resp, rlen) != 0) c->state = ST_DONE;
            return;
        }
        c->cache_buf = (char *)malloc(RESP_BUF_MAX);
        if (c->cache_buf == NULL) c->cacheable = 0;
    }

    c->state = ST_CONNECT;
    c->connect_start = now;
    c->attempts = 1;
    begin_connect(c, pool, epoll_fd);
}

/* --------------------------------------------------------------- epoll glue */

static void sync_interests(int epoll_fd, struct conn_ctx *c) {
    if (c->cfd >= 0) {
        uint32_t ev = EPOLLET;
        if (c->state == ST_READ_REQ) ev |= EPOLLIN;
        if (!ring_empty(&c->cout)) ev |= EPOLLOUT;
        if (ev == EPOLLET) ev |= EPOLLIN;
        c->tag_c.c = c;
        c->tag_c.gen = c->gen;
        c->tag_c.is_upstream = 0;
        struct epoll_event e;
        memset(&e, 0, sizeof(e));
        e.events = ev;
        e.data.ptr = &c->tag_c;
        if (epoll_ctl(epoll_fd, EPOLL_CTL_MOD, c->cfd, &e) != 0) {
            epoll_ctl(epoll_fd, EPOLL_CTL_ADD, c->cfd, &e);
        }
    }
    if (c->ufd >= 0) {
        uint32_t ev = EPOLLET;
        if (c->state == ST_CONNECT || c->state == ST_SEND_REQ) {
            ev |= EPOLLOUT;
        }
        if (c->state == ST_TLS_HANDSHAKE) {
            if (!velox_conn_want_read(&c->up) &&
                !velox_conn_want_write(&c->up)) {
                ev |= EPOLLIN | EPOLLOUT;
            } else {
                if (velox_conn_want_read(&c->up)) ev |= EPOLLIN;
                if (velox_conn_want_write(&c->up)) ev |= EPOLLOUT;
            }
        }
        if (c->state == ST_SEND_REQ || c->state == ST_READ_RESP) {
            ev |= EPOLLIN;
        }
        if (!ring_empty(&c->uout)) ev |= EPOLLOUT;
        if (c->state == ST_READ_RESP &&
            velox_conn_want_write(&c->up)) {
            ev |= EPOLLOUT;
        }
        if (c->state == ST_SEND_REQ &&
            velox_conn_want_read(&c->up)) {
            ev |= EPOLLIN;
        }
        c->tag_u.c = c;
        c->tag_u.gen = c->gen;
        c->tag_u.is_upstream = 1;
        struct epoll_event e;
        memset(&e, 0, sizeof(e));
        e.events = ev;
        e.data.ptr = &c->tag_u;
        if (epoll_ctl(epoll_fd, EPOLL_CTL_MOD, c->ufd, &e) != 0) {
            epoll_ctl(epoll_fd, EPOLL_CTL_ADD, c->ufd, &e);
        }
    }
}

static void handle_client_event(struct conn_ctx *c, uint32_t evs,
                                ratelimit_t *rl, cache_t *cache,
                                upstream_pool_t *pool, int epoll_fd) {
    if (evs & (EPOLLERR | EPOLLHUP)) {
        c->state = ST_DONE;
        return;
    }
    if (c->state == ST_READ_REQ) {
        if (evs & (EPOLLIN | EPOLLRDHUP)) {
            int rr = read_client_all(c);
            if (rr < 0) { c->state = ST_DONE; return; }
            int pr = parse_client_request(c);
            if (pr < 0) {
                if (serve_http_error(c, c->reqp->error_status) != 0) {
                    c->state = ST_DONE;
                }
                return;
            }
            if (pr == 1) {
                start_request(c, rl, cache, pool, epoll_fd);
            } else if (rr == 1) {
                c->state = ST_DONE; /* EOF before complete request */
            }
        }
        return;
    }
    if (evs & EPOLLOUT) {
        if (flush_client(c) < 0) { c->state = ST_DONE; return; }
        if (c->state == ST_READ_RESP) {
            process_upstream(c, pool, epoll_fd);
        }
    }
    if (c->state == ST_DONE_SEND && ring_empty(&c->cout)) {
        c->state = ST_DONE;
    }
}

static void handle_upstream_event(struct conn_ctx *c, uint32_t evs,
                                  upstream_pool_t *pool, int epoll_fd) {
    if (c->ufd < 0) return;
    if (c->state == ST_CONNECT) {
        if (evs & (EPOLLOUT | EPOLLIN | EPOLLERR | EPOLLHUP)) {
            finish_connect(c, pool, epoll_fd);
        }
        return;
    }
    if (c->state == ST_TLS_HANDSHAKE) {
        int hs = velox_conn_handshake(&c->up);
        if (hs < 0) {
            upstream_failed(c, pool, epoll_fd, 1);
            begin_connect(c, pool, epoll_fd);
            return;
        }
        if (hs == 0) return;
        c->state = ST_SEND_REQ;
        if (build_upstream_request(c, pool) != 0) {
            upstream_failed(c, pool, epoll_fd, 1);
            begin_connect(c, pool, epoll_fd);
            return;
        }
    }
    if (c->state == ST_SEND_REQ) {
        int fr = flush_upstream(c);
        if (fr < 0) {
            upstream_failed(c, pool, epoll_fd, 1);
            begin_connect(c, pool, epoll_fd);
            return;
        }
        if (fr == 1 && ring_empty(&c->uout)) {
            c->state = ST_READ_RESP;
            process_upstream(c, pool, epoll_fd);
        }
        return;
    }
    if (c->state == ST_READ_RESP) {
        if (evs & (EPOLLIN | EPOLLOUT | EPOLLHUP | EPOLLERR)) {
            process_upstream(c, pool, epoll_fd);
        }
    }
}

static void conn_free(struct conn_ctx *c) {
    if (c->budget_reserved) {
        budget_release(&g_budget, c->budget_key);
        c->budget_reserved = 0;
    }
    if (c->is_sse) {
        metrics_dec_sse_active();
        c->is_sse = 0;
    }
    if (c->ufd >= 0) {
        velox_conn_cleanup(&c->up);
        close(c->ufd);
        c->ufd = -1;
    }
    if (c->cfd >= 0) { close(c->cfd); c->cfd = -1; }
    if (c->reqp != NULL) {
        free(c->reqp);
        c->reqp = NULL;
    }
    free(c->cache_buf);
    c->cache_buf = NULL;
    ring_cleanup(&c->cin);
    ring_cleanup(&c->cout);
    ring_cleanup(&c->uout);
}

static int conn_init(struct conn_ctx *c, int cfd, uint64_t id) {
    memset(c, 0, sizeof(*c));
    c->cfd = cfd;
    c->ufd = -1;
    c->up.fd = -1;
    c->id = id;
    c->state = ST_READ_REQ;
    c->req_start = velox_now_ns();
    c->gen = atomic_fetch_add(&g_conn_gen, 1) + 1;
    c->tag_c.c = c;
    c->tag_c.gen = c->gen;
    c->tag_c.is_upstream = 0;
    c->tag_u.c = c;
    c->tag_u.gen = c->gen;
    c->tag_u.is_upstream = 1;
    c->up_idx = -1;
    if (ring_init(&c->cin, CTX_RING) != 0) return -1;
    if (ring_init(&c->cout, CTX_RING) != 0) { ring_cleanup(&c->cin); return -1; }
    if (ring_init(&c->uout, CTX_RING) != 0) {
        ring_cleanup(&c->cin);
        ring_cleanup(&c->cout);
        return -1;
    }
    c->reqp = (http_parser_t *)calloc(1, sizeof(*c->reqp));
    if (c->reqp == NULL) {
        ring_cleanup(&c->cin);
        ring_cleanup(&c->cout);
        ring_cleanup(&c->uout);
        return -1;
    }
    http_parser_init(c->reqp, HTTP_REQ, c, capture_header, capture_body, NULL);
    return 0;
}

static void sweep_connect_timeouts(int epoll_fd, struct conn_ctx *conns,
                                  int *live, upstream_pool_t *pool,
                                  uint64_t now) {
    for (int k = 0; k < MAX_CONNS; k++) {
        if (!live[k]) continue;
        struct conn_ctx *c = &conns[k];
        if (c->state != ST_CONNECT && c->state != ST_TLS_HANDSHAKE) continue;
        if (now - c->connect_start <= CONNECT_TIMEOUT_NS) continue;
        upstream_failed(c, pool, epoll_fd, 1);
        begin_connect(c, pool, epoll_fd);
        if (c->state == ST_DONE) {
            if (c->cfd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->cfd, NULL);
            if (c->ufd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->ufd, NULL);
            metrics_dec_active();
            live[k] = 0;
            conn_free(c);
        } else {
            sync_interests(epoll_fd, c);
        }
    }
}

static void sweep_client_timeouts(int epoll_fd, struct conn_ctx *conns,
                                 int *live, uint64_t now) {
    for (int k = 0; k < MAX_CONNS; k++) {
        if (!live[k]) continue;
        struct conn_ctx *c = &conns[k];
        if (c->state != ST_READ_REQ) continue;
        if (now - c->req_start <= g_read_timeout_ns) continue;
        if (serve_http_error(c, HTTP_REQUEST_TIMEOUT) != 0) {
            c->state = ST_DONE;
        }
        if (c->state == ST_DONE) {
            if (c->cfd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->cfd, NULL);
            if (c->ufd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->ufd, NULL);
            metrics_dec_active();
            live[k] = 0;
            conn_free(c);
        } else {
            sync_interests(epoll_fd, c);
        }
    }
}

int worker_run(uint16_t listen_port, ratelimit_t *rl, cache_t *cache,
               upstream_pool_t *pool, conn_slab_t *slab) {
    (void)slab;
    g_worker_cache = cache;
    const char *timeout_ms = getenv("VELOX_CLIENT_TIMEOUT_MS");
    if (timeout_ms != NULL) {
        unsigned long v = strtoul(timeout_ms, NULL, 10);
        if (v > 0) g_read_timeout_ns = (uint64_t)v * 1000000ULL;
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    if (set_nonblock(listen_fd) != 0) { close(listen_fd); return -1; }
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(listen_port);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(listen_fd);
        return -1;
    }
    if (listen(listen_fd, BACKLOG) < 0) {
        close(listen_fd);
        return -1;
    }

    int epoll_fd = epoll_create1(0);
    if (epoll_fd < 0) { close(listen_fd); return -1; }

    struct epoll_event lev;
    memset(&lev, 0, sizeof(lev));
    lev.events = EPOLLIN | EPOLLET;
    lev.data.ptr = NULL;
    if (epoll_ctl(epoll_fd, EPOLL_CTL_ADD, listen_fd, &lev) < 0) {
        close(epoll_fd);
        close(listen_fd);
        return -1;
    }

    signal(SIGHUP, handle_reload);

    struct conn_ctx *conns = (struct conn_ctx *)calloc(MAX_CONNS,
                                                       sizeof(struct conn_ctx));
    int *live = (int *)calloc(MAX_CONNS, sizeof(int));
    if (conns == NULL || live == NULL) {
        free(conns);
        free(live);
        close(epoll_fd);
        close(listen_fd);
        return -1;
    }

    uint64_t next_id = 0;
    int draining = 0;
    uint64_t drain_deadline = 0;

    while (1) {
        if (!g_running && !draining) {
            draining = 1;
            drain_deadline = velox_now_ns() + DRAIN_TIMEOUT_NS;
            epoll_ctl(epoll_fd, EPOLL_CTL_DEL, listen_fd, NULL);
        }
        if (draining) {
            int any_live = 0;
            for (int k = 0; k < MAX_CONNS; k++) {
                if (live[k]) { any_live = 1; break; }
            }
            if (!any_live || velox_now_ns() >= drain_deadline) break;
        }

        struct epoll_event events[MAX_EVENTS];
        int nfds = epoll_wait(epoll_fd, events, MAX_EVENTS, 200);
        if (nfds < 0) {
            if (errno == EINTR) {
                if (g_reload_pending) {
                    g_reload_pending = 0;
                    if (g_reload_cb != NULL) g_reload_cb();
                }
                continue;
            }
            break;
        }
        if (g_reload_pending) {
            g_reload_pending = 0;
            if (g_reload_cb != NULL) g_reload_cb();
        }
        uint64_t now = velox_now_ns();
        sweep_client_timeouts(epoll_fd, conns, live, now);
        sweep_connect_timeouts(epoll_fd, conns, live, pool, now);
        for (int i = 0; i < nfds; i++) {
            struct epoll_tag *tag = (struct epoll_tag *)events[i].data.ptr;
            uint32_t evs = events[i].events;

            if (tag == NULL) {
                for (;;) {
                    int cfd = accept(listen_fd, NULL, NULL);
                    if (cfd < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        break;
                    }
                    if (draining) { close(cfd); continue; }
                    if (set_nonblock(cfd) != 0) { close(cfd); continue; }
                    uint64_t id = MAX_CONNS;
                    for (uint64_t k = 0; k < (uint64_t)MAX_CONNS; k++) {
                        uint64_t cand = (next_id + k) % MAX_CONNS;
                        if (!live[cand]) { id = cand; break; }
                    }
                    if (id == MAX_CONNS) { close(cfd); continue; }
                    next_id = (id + 1) % MAX_CONNS;
                    if (conn_init(&conns[id], cfd, id) != 0) {
                        close(cfd);
                        continue;
                    }
                    live[id] = 1;
                    metrics_inc_active();
                    sync_interests(epoll_fd, &conns[id]);
                }
                continue;
            }

            struct conn_ctx *c = tag->c;
            if (c == NULL || c->gen != tag->gen || c->state == ST_DONE) {
                continue;
            }

            /* Connect timeout (before any bytes are sent to the client). */
            if (c->state == ST_CONNECT && now - c->connect_start >
                CONNECT_TIMEOUT_NS) {
                upstream_failed(c, pool, epoll_fd, 1);
                begin_connect(c, pool, epoll_fd);
            }

            if (tag->is_upstream) {
                handle_upstream_event(c, evs, pool, epoll_fd);
            } else {
                handle_client_event(c, evs, rl, cache, pool, epoll_fd);
            }

            if (c->state == ST_DONE_SEND && ring_empty(&c->cout)) {
                c->state = ST_DONE;
            }

            if (c->state == ST_DONE) {
                if (c->cfd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->cfd, NULL);
                if (c->ufd >= 0) epoll_ctl(epoll_fd, EPOLL_CTL_DEL, c->ufd, NULL);
                metrics_dec_active();
                live[c->id] = 0;
                conn_free(c);
                continue;
            }
            sync_interests(epoll_fd, c);
        }
    }

    for (int k = 0; k < MAX_CONNS; k++) {
        if (live[k]) {
            if (conns[k].cfd >= 0)
                epoll_ctl(epoll_fd, EPOLL_CTL_DEL, conns[k].cfd, NULL);
            conn_free(&conns[k]);
            live[k] = 0;
        }
    }
    free(conns);
    free(live);
    close(epoll_fd);
    close(listen_fd);
    return 0;
}

void worker_stop(void) {
    g_running = 0;
}
