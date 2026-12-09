// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar

#define _GNU_SOURCE
/* Small C11 mock upstream for the benchmark suite. It replaces the Python
 * mock on the benchmark path so proxy overhead is not dominated by the GIL. */
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MOCK_MAX_REQ (256U * 1024U)

enum mock_mode {
    MODE_NORMAL = 0,
    MODE_429,
    MODE_SSE,
    MODE_SSE_SLOW,
    MODE_SSE_HOLD
};

typedef struct {
    int fd;
    enum mock_mode mode;
    int hold_sec;
} conn_arg_t;

static void sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static int write_all(int fd, const void *data, size_t len) {
    const char *p = (const char *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static void send_headers(int fd, int code, const char *reason,
                         const char *ctype, int chunked, size_t content_len,
                         const char *extra) {
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Connection: close\r\n"
                     "%s"
                     "%s"
                     "%s",
                     code, reason, ctype,
                     chunked ? "Transfer-Encoding: chunked\r\n" : "",
                     chunked ? "" : "Content-Length: ",
                     extra ? extra : "");
    size_t used = (n > 0) ? (size_t)n : 0;
    if (!chunked && used < sizeof(head)) {
        int m = snprintf(head + used, sizeof(head) - used, "%zu\r\n",
                         content_len);
        if (m > 0) used += (size_t)m;
    }
    if (used + 2 < sizeof(head)) {
        head[used++] = '\r';
        head[used++] = '\n';
        (void)write_all(fd, head, used);
    }
}

static void send_chunk(int fd, const char *data, size_t len) {
    char sizebuf[32];
    int n = snprintf(sizebuf, sizeof(sizebuf), "%zx\r\n", len);
    if (n <= 0) return;
    if (write_all(fd, sizebuf, (size_t)n) != 0) return;
    if (write_all(fd, data, len) != 0) return;
    (void)write_all(fd, "\r\n", 2);
}

static int read_request(int fd) {
    char buf[8192];
    size_t used = 0;
    size_t header_len = 0;
    for (;;) {
        if (used == sizeof(buf) - 1) return -1;
        ssize_t n = recv(fd, buf + used, sizeof(buf) - 1 - used, 0);
        if (n <= 0) return -1;
        used += (size_t)n;
        buf[used] = '\0';
        char *end = strstr(buf, "\r\n\r\n");
        if (end != NULL) {
            header_len = (size_t)(end - buf) + 4;
            break;
        }
    }
    size_t content_len = 0;
    char *cl = strcasestr(buf, "Content-Length:");
    if (cl != NULL && (size_t)(cl - buf) < header_len) {
        content_len = (size_t)strtoull(cl + 15, NULL, 10);
        if (content_len > MOCK_MAX_REQ) return -1;
    }
    size_t have = used - header_len;
    size_t need = (content_len > have) ? content_len - have : 0;
    while (need > 0) {
        size_t take = (need < sizeof(buf)) ? need : sizeof(buf);
        ssize_t n = recv(fd, buf, take, 0);
        if (n <= 0) return -1;
        need -= (size_t)n;
    }
    return 0;
}

static void handle_normal(int fd) {
    static const char body[] =
        "{\"id\":\"chatcmpl-mock\",\"model\":\"mock-model\","
        "\"choices\":[{\"message\":{\"role\":\"assistant\","
        "\"content\":\"mock reply\"}}],"
        "\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":50,"
        "\"total_tokens\":150}}";
    send_headers(fd, 200, "OK", "application/json", 0, sizeof(body) - 1, NULL);
    (void)write_all(fd, body, sizeof(body) - 1);
}

static void handle_429(int fd) {
    static const char body[] = "{\"error\":\"rate limited\",\"retry_after\":1}";
    send_headers(fd, 429, "Too Many Requests", "application/json", 0,
                 sizeof(body) - 1, "Retry-After: 1\r\n");
    (void)write_all(fd, body, sizeof(body) - 1);
}

static void handle_sse(int fd) {
    static const char body[] =
        "data: {\"token\":\"Hello\"}\n\n"
        "data: {\"token\":\" world\"}\n\n"
        "data: {\"token\":\"!\"}\n\n"
        "data: {\"token\":\"[DONE]\"}\n\n";
    send_headers(fd, 200, "OK", "text/event-stream", 0, sizeof(body) - 1,
                 "Cache-Control: no-cache\r\n");
    (void)write_all(fd, body, sizeof(body) - 1);
}

static void handle_sse_slow(int fd) {
    static const char *chunks[] = {
        "data: {\"token\":\"Hello\"}\n\n",
        "data: {\"token\":\" from\"}\n\n",
        "data: {\"token\":\" slow\"}\n\n",
        "data: {\"token\":\" upstream\"}\n\n",
        "data: {\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":20}}\n\n"
        "data: [DONE]\n\n"
    };
    send_headers(fd, 200, "OK", "text/event-stream", 1, 0,
                 "Cache-Control: no-cache\r\n");
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        send_chunk(fd, chunks[i], strlen(chunks[i]));
        /* Four 125 ms gaps between the five writes: ~500 ms total. */
        if (i + 1 < sizeof(chunks) / sizeof(chunks[0])) sleep_ms(125);
    }
    (void)write_all(fd, "0\r\n\r\n", 5);
}

static void handle_sse_hold(int fd, int hold_sec) {
    send_headers(fd, 200, "OK", "text/event-stream", 1, 0,
                 "Cache-Control: no-cache\r\n");
    struct timespec start;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) return;
    int64_t deadline = (int64_t)start.tv_sec * 1000 + start.tv_nsec / 1000000 +
                       (int64_t)hold_sec * 1000;
    int i = 0;
    for (;;) {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) break;
        int64_t now_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (now_ms >= deadline) break;
        char payload[64];
        int n = snprintf(payload, sizeof(payload),
                         "data: {\"token\":\"tok%d\"}\n\n", i++);
        if (n <= 0) break;
        send_chunk(fd, payload, (size_t)n);
        sleep_ms(100);
    }
    static const char done[] =
        "data: {\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":20}}\n\n"
        "data: [DONE]\n\n";
    send_chunk(fd, done, sizeof(done) - 1);
    (void)write_all(fd, "0\r\n\r\n", 5);
}

static void *conn_thread(void *ptr) {
    conn_arg_t *a = (conn_arg_t *)ptr;
    if (read_request(a->fd) == 0) {
        switch (a->mode) {
        case MODE_NORMAL: handle_normal(a->fd); break;
        case MODE_429: handle_429(a->fd); break;
        case MODE_SSE: handle_sse(a->fd); break;
        case MODE_SSE_SLOW: handle_sse_slow(a->fd); break;
        case MODE_SSE_HOLD: handle_sse_hold(a->fd, a->hold_sec); break;
        }
    }
    close(a->fd);
    free(a);
    return NULL;
}

static enum mock_mode parse_mode(const char *s) {
    if (strcmp(s, "429") == 0) return MODE_429;
    if (strcmp(s, "sse") == 0) return MODE_SSE;
    if (strcmp(s, "sse_slow") == 0) return MODE_SSE_SLOW;
    if (strcmp(s, "sse_hold") == 0) return MODE_SSE_HOLD;
    return MODE_NORMAL;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <port> [mode] [hold-sec]\n", argv[0]);
        return 1;
    }
    int port = atoi(argv[1]);
    enum mock_mode mode = parse_mode(argc > 2 ? argv[2] : "normal");
    const char *hold_env = getenv("SSE_HOLD_SEC");
    int hold_sec = (argc > 3) ? atoi(argv[3])
                              : (hold_env != NULL ? atoi(hold_env) : 60);
    if (hold_sec < 0) hold_sec = 0;

    signal(SIGPIPE, SIG_IGN);
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return 1;
    int one = 1;
    (void)setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(listen_fd, 4096) != 0) {
        close(listen_fd);
        return 1;
    }
    printf("C mock listening on 127.0.0.1:%d mode=%d hold=%d\n",
           port, (int)mode, hold_sec);
    fflush(stdout);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    (void)pthread_attr_setstacksize(&attr, 128U * 1024U);

    for (;;) {
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        conn_arg_t *a = (conn_arg_t *)malloc(sizeof(*a));
        if (a == NULL) { close(fd); continue; }
        a->fd = fd;
        a->mode = mode;
        a->hold_sec = hold_sec;
        pthread_t th;
        if (pthread_create(&th, &attr, conn_thread, a) != 0) {
            close(fd);
            free(a);
        }
    }
    pthread_attr_destroy(&attr);
    close(listen_fd);
    return 0;
}
