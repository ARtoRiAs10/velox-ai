// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar

/* velox-ai unit tests: ring buffer, cache, rate limiter, config and the
 * incremental HTTP/1.1 + SSE/chunked parser. Built by `make unit`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cache.h"
#include "config.h"
#include "http_parser.h"
#include "ratelimit.h"
#include "ring.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        fprintf(stderr, "  [FAIL] %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
    } \
} while (0)

/* ------------------------------------------------------------------ parser */

typedef struct {
    char   body[1024];
    size_t body_len;
    int    complete;
    int    status;
    int    header_calls;
} capture_t;

static int cap_header(void *ctx, const char *name, size_t nlen,
                      const char *value, size_t vlen) {
    (void)ctx; (void)name; (void)nlen; (void)value; (void)vlen;
    capture_t *cp = (capture_t *)ctx;
    cp->header_calls++;
    return 0;
}

static int cap_body(void *ctx, const char *data, size_t len) {
    capture_t *cp = (capture_t *)ctx;
    if (cp->body_len + len <= sizeof(cp->body)) {
        memcpy(cp->body + cp->body_len, data, len);
        cp->body_len += len;
    }
    return 0;
}

static int cap_complete(void *ctx, int status) {
    capture_t *cp = (capture_t *)ctx;
    cp->complete = 1;
    cp->status = status;
    return 0;
}

static void parse_piece(http_parser_t *p, const char *s, size_t n) {
    ssize_t r = http_parser_execute(p, s, n);
    CHECK(r == (ssize_t)n, "parser consumed whole piece");
}

static void test_parser_request_split(void) {
    const char *req =
        "POST /v1/chat/completions HTTP/1.1\r\n"
        "Host: 127.0.0.1\r\n"
        "Authorization: Bearer sk-abc\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 11\r\n"
        "\r\n"
        "hello world";
    size_t len = strlen(req);
    capture_t cap;
    memset(&cap, 0, sizeof(cap));
    http_parser_t p;
    http_parser_init(&p, HTTP_REQ, &cap, cap_header, cap_body, cap_complete);

    /* Split inside the request line, then inside the body. */
    parse_piece(&p, req, 7);
    CHECK(!cap.complete, "request not complete after first fragment");
    parse_piece(&p, req + 7, len - 7 - 5);
    CHECK(!cap.complete, "request not complete before body fragment");
    parse_piece(&p, req + len - 5, 5);
    CHECK(cap.complete, "request completed after split body");
    CHECK(p.method == 1, "request method is POST");
    CHECK(p.content_length == 11, "request content-length parsed");
    CHECK(cap.body_len == 11, "request body captured");
    CHECK(memcmp(cap.body, "hello world", 11) == 0, "request body exact");
    CHECK(strcmp(p.path, "/v1/chat/completions") == 0, "request path");

    char val[64];
    size_t vl = http_parser_get_header(&p, "Authorization", val, sizeof(val));
    CHECK(vl == strlen("Bearer sk-abc"), "authorization header length");
    CHECK(strcmp(val, "Bearer sk-abc") == 0, "authorization header value");
}

static void test_parser_chunked_response(void) {
    const char *resp =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "5\r\nhello\r\n"
        "6\r\n world\r\n"
        "0\r\n"
        "\r\n";
    size_t len = strlen(resp);
    capture_t cap;
    memset(&cap, 0, sizeof(cap));
    http_parser_t p;
    http_parser_init(&p, HTTP_RESP, &cap, cap_header, cap_body, cap_complete);

    /* Feed one byte at a time to exercise every state transition. */
    for (size_t i = 0; i < len; i++) {
        parse_piece(&p, resp + i, 1);
        if (http_parser_is_error(&p)) break;
    }
    CHECK(!http_parser_is_error(&p), "chunked response parsed without error");
    CHECK(cap.complete, "chunked response completed");
    CHECK(cap.status == 200, "chunked response status");
    CHECK(cap.body_len == 11, "chunked body length");
    CHECK(memcmp(cap.body, "hello world", 11) == 0, "chunked body content");
}

static void test_parser_sse_response(void) {
    const char *body =
        "data: {\"token\":\"Hello\"}\n\n"
        "data: {\"token\":\" world\"}\n\n"
        "data: [DONE]\n\n";
    char resp[512];
    int n = snprintf(resp, sizeof(resp),
                     "HTTP/1.1 200 OK\r\n"
                     "Content-Type: text/event-stream\r\n"
                     "Content-Length: %zu\r\n"
                     "\r\n%s", strlen(body), body);
    capture_t cap;
    memset(&cap, 0, sizeof(cap));
    http_parser_t p;
    http_parser_init(&p, HTTP_RESP, &cap, cap_header, cap_body, cap_complete);
    parse_piece(&p, resp, (size_t)n);
    CHECK(cap.complete, "SSE response completed");
    CHECK(cap.body_len == strlen(body), "SSE body length");
    CHECK(memcmp(cap.body, body, strlen(body)) == 0, "SSE body passthrough");
}

/* -------------------------------------------------------------------- ring */

static void test_ring_wraparound(void) {
    ring_t r;
    CHECK(ring_init(&r, 16) == 0, "ring init");
    char in[32];
    for (int i = 0; i < 32; i++) in[i] = (char)('a' + i);

    CHECK(ring_write(&r, in, 10) == 10, "ring write 10");
    CHECK(ring_avail(&r) == 10, "ring avail 10");
    char out[32];
    CHECK(ring_read(&r, out, 8) == 8, "ring read 8");
    CHECK(memcmp(out, "abcdefgh", 8) == 0, "ring read content");
    CHECK(ring_space(&r) == 13, "ring space after read");

    /* This write wraps the physical buffer. */
    CHECK(ring_write(&r, in + 10, 12) == 12, "ring write wrapping");
    CHECK(ring_avail(&r) == 14, "ring avail after wrapping write");
    CHECK(ring_read(&r, out, 14) == 14, "ring read wrapped bytes");
    CHECK(memcmp(out, "ijklmnopqrstuv", 14) == 0, "ring wrapped content");
    CHECK(ring_empty(&r), "ring empty after drain");
    ring_cleanup(&r);
}

/* ------------------------------------------------------------------- cache */

static void test_cache_lru(void) {
    cache_t c;
    CHECK(cache_init(&c, 3) == 0, "cache init");

    CHECK(cache_put(&c, "A", 1, "ra", 2) == 0, "cache put A");
    CHECK(cache_put(&c, "B", 1, "rb", 2) == 0, "cache put B");
    CHECK(cache_put(&c, "C", 1, "rc", 2) == 0, "cache put C");

    const char *resp = NULL;
    size_t rlen = 0;
    CHECK(cache_get(&c, "A", 1, &resp, &rlen) == 1, "cache hit A");
    CHECK(rlen == 2 && memcmp(resp, "ra", 2) == 0, "cache response A");

    CHECK(cache_put(&c, "D", 1, "rd", 2) == 0, "cache put D evicts B");
    CHECK(cache_get(&c, "B", 1, &resp, &rlen) == 0, "cache miss B (evicted)");
    CHECK(cache_get(&c, "A", 1, &resp, &rlen) == 1, "cache hit A after evict");
    CHECK(cache_get(&c, "C", 1, &resp, &rlen) == 1, "cache hit C after evict");
    CHECK(cache_get(&c, "D", 1, &resp, &rlen) == 1, "cache hit D after evict");
    CHECK(cache_hits(&c) == 4, "cache hit counter");
    CHECK(cache_lookups(&c) == 5, "cache lookup counter");
    cache_cleanup(&c);
}

/* --------------------------------------------------------------- ratelimit */

static void test_ratelimit(void) {
    gateway_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.key_count = 1;
    strcpy(cfg.keys[0].key, "sk-rl");
    cfg.keys[0].rate_per_min = 60;
    cfg.keys[0].burst = 2;

    ratelimit_t rl;
    CHECK(ratelimit_init(&rl, &cfg) == 0, "ratelimit init");
    uint64_t retry = 0;
    uint64_t now = 1000000000ULL;
    CHECK(ratelimit_check(&rl, "sk-rl", now, &retry) == 1, "rl token 1");
    CHECK(ratelimit_check(&rl, "sk-rl", now, &retry) == 1, "rl token 2");
    CHECK(ratelimit_check(&rl, "sk-rl", now, &retry) == 0, "rl exhausted");
    CHECK(retry > 0, "rl retry-after positive");
    CHECK(ratelimit_check(&rl, "sk-rl", now + 1000000000ULL, &retry) == 1,
          "rl refills after one token interval");
    CHECK(ratelimit_rejects(&rl) == 1, "rl reject counter");

    gateway_cfg_t zero;
    memset(&zero, 0, sizeof(zero));
    zero.key_count = 1;
    strcpy(zero.keys[0].key, "sk-zero");
    zero.keys[0].rate_per_min = 0;
    zero.keys[0].burst = 0;
    ratelimit_t zrl;
    CHECK(ratelimit_init(&zrl, &zero) == 0, "zero rl init");
    CHECK(ratelimit_check(&zrl, "sk-zero", now, &retry) == 0,
          "zero-rate bucket always rejects");
}

/* ------------------------------------------------------------------ config */

static void test_config(void) {
    gateway_cfg_t cfg;
    CHECK(config_load("gateway.conf", &cfg) == 0, "config load gateway.conf");
    CHECK(cfg.listen_port == 8080, "config listen port");
    CHECK(cfg.cache_size == 256, "config cache size");
    CHECK(cfg.key_count == 1, "config key count");
    CHECK(strcmp(cfg.keys[0].key, "sk-test-key") == 0, "config key value");
    CHECK(cfg.keys[0].rate_per_min == 120, "config key rate");
    CHECK(cfg.keys[0].burst == 10, "config key burst");
    CHECK(cfg.upstream_count == 2, "config upstream count");
    CHECK(strcmp(cfg.upstreams[0].host, "127.0.0.1") == 0, "config host");
    CHECK(cfg.upstreams[0].port == 9001, "config port");
}

int main(void) {
    test_ring_wraparound();
    test_cache_lru();
    test_ratelimit();
    test_config();
    test_parser_request_split();
    test_parser_chunked_response();
    test_parser_sse_response();

    printf("unit tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
