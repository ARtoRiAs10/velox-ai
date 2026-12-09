// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar

/* velox-ai benchmark load generator: pure C11, pthreads, zero external tools. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int make_addr(const char *host, int port, struct sockaddr_in *addr) {
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = htons((uint16_t)port);
    return inet_pton(AF_INET, host, &addr->sin_addr) == 1 ? 0 : -1;
}

static int connect_to(const char *host, int port) {
    struct sockaddr_in addr;
    if (make_addr(host, port, &addr) != 0) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

typedef struct {
    int     tid;
    long    count;
    const char *host;
    int     port;
    const char *path;
    const char *body;
    uint64_t *lat;
    long    errors;
    uint64_t sum_ns;
} thread_arg_t;

static size_t build_request(char *buf, size_t cap, const char *host, int port,
                            const char *path, const char *body) {
    int n = snprintf(buf, cap,
                     "POST %s HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "Content-Type: application/json\r\n"
                     "Content-Length: %zu\r\n"
                     "Authorization: Bearer sk-test-key\r\n"
                     "Connection: close\r\n\r\n%s",
                     path, host, port, strlen(body), body);
    if (n < 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}

static void *load_thread(void *ptr) {
    thread_arg_t *a = (thread_arg_t *)ptr;
    char req[4096];
    size_t req_len = build_request(req, sizeof(req), a->host, a->port,
                                   a->path, a->body);
    char rbuf[8192];
    for (long i = 0; i < a->count; i++) {
        uint64_t t0 = now_ns();
        int ok = 1;
        int fd = connect_to(a->host, a->port);
        if (fd < 0) {
            ok = 0;
        } else {
            if (req_len == 0 || send_all(fd, req, req_len) != 0) ok = 0;
            size_t total = 0;
            for (;;) {
                ssize_t r = recv(fd, rbuf, sizeof(rbuf), 0);
                if (r < 0) {
                    if (errno == EINTR) continue;
                    ok = 0;
                    break;
                }
                if (r == 0) break;
                if (total == 0) {
                    if ((size_t)r < 10 || memcmp(rbuf, "HTTP/1.1 2", 10) != 0) {
                        ok = 0;
                    }
                }
                total += (size_t)r;
            }
            close(fd);
        }
        uint64_t t1 = now_ns();
        a->lat[i] = (t1 > t0) ? (t1 - t0) : 0;
        a->sum_ns += a->lat[i];
        if (!ok) a->errors++;
    }
    return NULL;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x < y) ? -1 : (x > y) ? 1 : 0;
}

static int run_http(const char *host, int port, int threads, long requests,
                    const char *path, const char *body) {
    if (threads <= 0 || requests <= 0) return 1;
    uint64_t *lat = (uint64_t *)calloc((size_t)requests, sizeof(uint64_t));
    pthread_t *th = (pthread_t *)calloc((size_t)threads, sizeof(pthread_t));
    thread_arg_t *args = (thread_arg_t *)calloc((size_t)threads,
                                                sizeof(thread_arg_t));
    if (lat == NULL || th == NULL || args == NULL) {
        free(lat); free(th); free(args);
        return 1;
    }

    long base = requests / threads;
    long extra = requests % threads;
    long offset = 0;
    uint64_t start = now_ns();
    for (int i = 0; i < threads; i++) {
        args[i].tid = i;
        args[i].count = base + (i < extra ? 1 : 0);
        args[i].host = host;
        args[i].port = port;
        args[i].path = path;
        args[i].body = body;
        args[i].lat = lat + offset;
        offset += args[i].count;
        if (pthread_create(&th[i], NULL, load_thread, &args[i]) != 0) {
            args[i].count = 0;
        }
    }
    long errors = 0;
    uint64_t sum_ns = 0;
    for (int i = 0; i < threads; i++) {
        pthread_join(th[i], NULL);
        errors += args[i].errors;
        sum_ns += args[i].sum_ns;
    }
    uint64_t end = now_ns();
    double elapsed_s = (double)(end - start) / 1e9;
    if (elapsed_s <= 0.0) elapsed_s = 1e-9;

    qsort(lat, (size_t)requests, sizeof(uint64_t), cmp_u64);
    size_t p50i = (size_t)((requests - 1) * 50 / 100);
    size_t p99i = (size_t)((requests - 1) * 99 / 100);
    double p50 = (double)lat[p50i] / 1e6;
    double p99 = (double)lat[p99i] / 1e6;
    double mean = (double)sum_ns / (double)requests / 1e6;

    printf("REQUESTS=%ld\n", requests);
    printf("ERRORS=%ld\n", errors);
    printf("ERROR_RATE=%.3f\n", (double)errors * 100.0 / (double)requests);
    printf("ELAPSED_MS=%.3f\n", elapsed_s * 1000.0);
    printf("RPS=%.2f\n", (double)requests / elapsed_s);
    printf("P50_MS=%.3f\n", p50);
    printf("P99_MS=%.3f\n", p99);
    printf("MEAN_MS=%.3f\n", mean);

    free(lat);
    free(th);
    free(args);
    return 0;
}

static int run_sse_hold(const char *host, int port, int conns, int hold_sec,
                        const char *path, const char *body) {
    if (conns <= 0 || hold_sec < 0) return 1;
    int *fds = (int *)calloc((size_t)conns, sizeof(int));
    struct pollfd *pfds = (struct pollfd *)calloc((size_t)conns,
                                                  sizeof(struct pollfd));
    if (fds == NULL || pfds == NULL) {
        free(fds); free(pfds);
        return 1;
    }
    for (int i = 0; i < conns; i++) fds[i] = -1;

    char req[4096];
    size_t req_len = build_request(req, sizeof(req), host, port, path, body);
    int connected = 0;
    for (int i = 0; i < conns; i++) {
        int fd = connect_to(host, port);
        if (fd < 0) continue;
        if (req_len == 0 || send_all(fd, req, req_len) != 0) {
            close(fd);
            continue;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        fds[i] = fd;
        connected++;
    }

    uint64_t deadline = now_ns() + (uint64_t)hold_sec * UINT64_C(1000000000);
    char buf[4096];
    while (now_ns() < deadline) {
        int nfds = 0;
        for (int i = 0; i < conns; i++) {
            if (fds[i] >= 0) {
                pfds[nfds].fd = fds[i];
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds++;
            }
        }
        if (nfds == 0) break;
        int rc = poll(pfds, (nfds_t)nfds, 100);
        if (rc <= 0) continue;
        int p = 0;
        for (int i = 0; i < conns; i++) {
            if (fds[i] < 0) continue;
            short rev = pfds[p++].revents;
            if (rev & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t r = recv(fds[i], buf, sizeof(buf), 0);
                if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK
                               && errno != EINTR)) {
                    close(fds[i]);
                    fds[i] = -1;
                }
            }
        }
    }
    for (int i = 0; i < conns; i++) {
        if (fds[i] >= 0) close(fds[i]);
    }
    printf("CONNECTIONS=%d\n", conns);
    printf("CONNECTED=%d\n", connected);
    printf("HOLD_SEC=%d\n", hold_sec);
    free(fds);
    free(pfds);
    return 0;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "usage: %s -H host -p port [-t threads] [-n requests] "
            "[-P path] [-b body]\n"
            "       %s -H host -p port -c connections --hold seconds "
            "[-P path] [-b body]\n", prog, prog);
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    const char *path = "/v1/chat/completions";
    const char *body = "{\"model\":\"mock-model\",\"messages\":[],"
                       "\"temperature\":0.7}";
    int port = 8080;
    int threads = 8;
    long requests = 1000;
    int connections = 0;
    int hold = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-H") == 0 && i + 1 < argc) host = argv[++i];
        else if (strcmp(a, "-p") == 0 && i + 1 < argc) port = atoi(argv[++i]);
        else if (strcmp(a, "-t") == 0 && i + 1 < argc) threads = atoi(argv[++i]);
        else if (strcmp(a, "-n") == 0 && i + 1 < argc) requests = atol(argv[++i]);
        else if (strcmp(a, "-c") == 0 && i + 1 < argc) connections = atoi(argv[++i]);
        else if (strcmp(a, "-P") == 0 && i + 1 < argc) path = argv[++i];
        else if (strcmp(a, "-b") == 0 && i + 1 < argc) body = argv[++i];
        else if (strcmp(a, "--hold") == 0 && i + 1 < argc) hold = atoi(argv[++i]);
        else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "unknown option: %s\n", a);
            usage(argv[0]);
            return 1;
        }
    }
    if (connections > 0 || hold > 0) {
        return run_sse_hold(host, port, connections, hold, path, body);
    }
    return run_http(host, port, threads, requests, path, body);
}
