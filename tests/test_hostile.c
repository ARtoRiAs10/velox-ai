// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar
/* Hostile-input regression test: parser rejection plus live gateway status
 * checks for oversized headers/bodies, smuggling, and Slowloris timeouts. */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "http_parser.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        fprintf(stderr, "  [FAIL] %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
    } \
} while (0)

static int ignore_header(void *ctx, const char *name, size_t nlen,
                         const char *value, size_t vlen) {
    (void)ctx; (void)name; (void)nlen; (void)value; (void)vlen;
    return 0;
}

static int ignore_body(void *ctx, const char *data, size_t len) {
    (void)ctx; (void)data; (void)len;
    return 0;
}

static int ignore_complete(void *ctx, int status) {
    (void)ctx; (void)status;
    return 0;
}

static void parser_case(const char *name, const char *raw, size_t len,
                        int want_status) {
    http_parser_t p;
    http_parser_init(&p, HTTP_REQ, NULL, ignore_header, ignore_body,
                     ignore_complete);
    (void)http_parser_execute(&p, raw, len);
    CHECK(http_parser_is_error(&p), name);
    CHECK(p.error_status == want_status, name);
}

static void test_parser_hostile(void) {
    char big[900];
    memset(big, 'A', sizeof(big));
    const char *prefix = "GET / HTTP/1.1\r\nX-Oversized: ";
    char req[1200];
    int n = snprintf(req, sizeof(req), "%s%.*s\r\n\r\n", prefix,
                     (int)sizeof(big), big);
    parser_case("oversized header rejected", req, (size_t)n,
                HTTP_HEADERS_TOO_LARGE);

    const char *smuggle =
        "POST /v1/chat/completions HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Length: 4\r\n"
        "Transfer-Encoding: chunked\r\n\r\n"
        "0\r\n\r\n";
    parser_case("CL+TE smuggling rejected", smuggle, strlen(smuggle),
                HTTP_BAD_REQUEST);

    const char *bad_chunk =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n";
    http_parser_t resp;
    http_parser_init(&resp, HTTP_RESP, NULL, ignore_header, ignore_body,
                     ignore_complete);
    (void)http_parser_execute(&resp, bad_chunk, strlen(bad_chunk));
    CHECK(http_parser_is_error(&resp), "malformed SSE chunk rejected");

    const char *truncated =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhel";
    http_parser_init(&resp, HTTP_RESP, NULL, ignore_header, ignore_body,
                     ignore_complete);
    (void)http_parser_execute(&resp, truncated, strlen(truncated));
    CHECK(!http_parser_is_done(&resp), "truncated SSE chunk stays incomplete");
    CHECK(!http_parser_is_error(&resp), "truncated SSE chunk does not crash/hang");
}

static int connect_port(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int wait_port(int port, int attempts) {
    for (int i = 0; i < attempts; i++) {
        int fd = connect_port(port);
        if (fd >= 0) { close(fd); return 0; }
        struct timespec ts = {0, 20000000L};
        nanosleep(&ts, NULL);
    }
    return -1;
}

static int send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int read_status(int fd, int timeout_ms) {
    struct pollfd pfd = {fd, POLLIN, 0};
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0) return 0;
    char buf[512];
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return 0;
    buf[n] = '\0';
    int status = 0;
    if (sscanf(buf, "HTTP/1.1 %d", &status) != 1) return 0;
    return status;
}

static int live_case(int port, const char *payload, size_t len,
                     int timeout_ms, int close_after_send) {
    int fd = connect_port(port);
    if (fd < 0) return 0;
    int ok = send_all(fd, payload, len);
    if (ok == 0 && close_after_send) (void)shutdown(fd, SHUT_WR);
    int status = (ok == 0) ? read_status(fd, timeout_ms) : 0;
    close(fd);
    return status;
}

static void write_conf(const char *path, int port) {
    FILE *f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "listen_port = %d\n"
            "cache_size = 8\n"
            "[[api_key]]\n"
            "key = \"sk-hostile\"\n"
            "rate_per_min = 100000\n"
            "burst = 1000\n"
            "[[upstream]]\n"
            "host = \"127.0.0.1\"\n"
            "port = 9\n"
            "weight = 1\n", port);
    fclose(f);
}

static int start_gateway(const char *bin, const char *conf) {
    pid_t pid = fork();
    if (pid != 0) return (int)pid;
    setenv("VELOX_CLIENT_TIMEOUT_MS", "300", 1);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        close(devnull);
    }
    execl(bin, bin, conf, (char *)NULL);
    _exit(127);
}

static void stop_gateway(int pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 50; i++) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) return;
        struct timespec ts = {0, 20000000L};
        nanosleep(&ts, NULL);
    }
    kill(pid, SIGKILL);
    (void)waitpid(pid, NULL, 0);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    test_parser_hostile();

    const char *bin = (argc > 1) ? argv[1] : "./velox-ai";
    if (access(bin, X_OK) != 0) {
        fprintf(stderr, "hostile tests: gateway binary not found: %s\n", bin);
        return 1;
    }

    char conf[] = "/tmp/velox-hostile-XXXXXX";
    int cfd = mkstemp(conf);
    if (cfd < 0) { perror("mkstemp"); return 1; }
    close(cfd);
    const int port = 9499;
    write_conf(conf, port);

    int pid = start_gateway(bin, conf);
    CHECK(pid > 0, "gateway fork");
    if (pid > 0 && wait_port(port, 250) == 0) {
        char big[700];
        memset(big, 'A', sizeof(big));
        char req[1024];
        int n = snprintf(req, sizeof(req),
                         "GET /metrics HTTP/1.1\r\nHost: localhost\r\n"
                         "X-Oversized: %.*s\r\n\r\n", (int)sizeof(big), big);
        int status = live_case(port, req, (size_t)n, 1000, 0);
        CHECK(status == HTTP_HEADERS_TOO_LARGE, "live 431 oversized header");

        const char *smuggle =
            "POST /v1/chat/completions HTTP/1.1\r\n"
            "Host: localhost\r\n"
            "Content-Length: 4\r\n"
            "Transfer-Encoding: chunked\r\n\r\n"
            "0\r\n\r\n";
        status = live_case(port, smuggle, strlen(smuggle), 1000, 0);
        CHECK(status == HTTP_BAD_REQUEST, "live 400 CL+TE smuggling");

        char body[4096];
        memset(body, 'x', sizeof(body));
        char payload[4600];
        n = snprintf(payload, sizeof(payload),
                     "POST /v1/chat/completions HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Content-Type: application/json\r\n"
                     "Content-Length: %zu\r\n\r\n", sizeof(body));
        memcpy(payload + n, body, sizeof(body));
        status = live_case(port, payload, (size_t)n + sizeof(body), 2000, 0);
        CHECK(status == HTTP_PAYLOAD_TOO_LARGE, "live 413 oversized body");

        const char *slow = "GET /metrics HTTP/1.1\r\nHost: localhost\r\n";
        status = live_case(port, slow, strlen(slow), 2000, 0);
        CHECK(status == HTTP_REQUEST_TIMEOUT, "live 408 Slowloris timeout");
    } else {
        CHECK(0, "gateway listening");
    }
    stop_gateway(pid);
    unlink(conf);

    printf("hostile tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
