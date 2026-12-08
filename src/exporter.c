// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "exporter.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "budget.h"
#include "guardrail.h"
#include "metrics.h"

static uint64_t read_rss_bytes(void) {
    int fd = open("/proc/self/statm", O_RDONLY);
    if (fd < 0) return 0;
    char buf[128];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    char *end = NULL;
    (void)strtoull(buf, &end, 10); /* total program pages */
    if (end == NULL) return 0;
    unsigned long long resident = strtoull(end, NULL, 10);
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0) return 0;
    return (uint64_t)resident * (uint64_t)page;
}

static size_t appf(char *buf, size_t buf_len, size_t off, const char *fmt,
                   ...) {
    if (off >= buf_len) return off;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + off, buf_len - off, fmt, ap);
    va_end(ap);
    if (n < 0) return off;
    if ((size_t)n >= buf_len - off) return buf_len;
    return off + (size_t)n;
}

size_t exporter_render_stats(char *buf, size_t buf_len,
                             const upstream_pool_t *pool) {
    if (buf == NULL || buf_len == 0) return 0;

    uint64_t reqs = atomic_load(&g_metrics.req_total);
    uint64_t hits = atomic_load(&g_metrics.cache_hits);
    uint64_t lookups = atomic_load(&g_metrics.cache_lookups);
    uint64_t fallback = atomic_load(&g_metrics.fallback_count);
    uint64_t active = atomic_load(&g_metrics.active_conns);
    uint64_t active_sse = atomic_load(&g_metrics.active_sse);
    uint64_t blocks = atomic_load(&g_guardrail.blocked_total);
    uint64_t budget_rej = budget_rejected_total(&g_budget);
    double uptime = metrics_uptime_sec();
    double rps = (uptime > 0.001) ? (double)reqs / uptime : 0.0;
    double hit_pct = (lookups > 0)
                         ? ((double)hits * 100.0) / (double)lookups
                         : 0.0;
    double rss_mb = (double)read_rss_bytes() / (1024.0 * 1024.0);

    size_t n = 0;
    n = appf(buf, buf_len, n,
             "{\"uptime_sec\":%.1f,\"active_connections\":%llu,"
             "\"active_sse_streams\":%llu,\"rps\":%.2f,"
             "\"cache_hit_ratio_pct\":%.2f,\"fallback_count\":%llu,"
             "\"guardrail_blocks\":%llu,\"budget_rejections\":%llu,"
             "\"rss_mb\":%.2f,\"requests_total\":%llu,\"providers\":[",
             uptime, (unsigned long long)active,
             (unsigned long long)active_sse, rps, hit_pct,
             (unsigned long long)fallback, (unsigned long long)blocks,
             (unsigned long long)budget_rej, rss_mb,
             (unsigned long long)reqs);

    if (pool != NULL) {
        for (size_t i = 0; i < pool->count && n < buf_len; i++) {
            const upstream_t *u = &pool->items[i];
            n = appf(buf, buf_len, n,
                     "%s{\"provider\":\"%s:%u\",\"p50_ms\":%.3f,"
                     "\"p99_ms\":%.3f,\"requests\":%llu,\"failures\":%llu}",
                     (i == 0) ? "" : ",", u->cfg.host,
                     (unsigned)u->cfg.port,
                     (double)u->latency_p50_ns / 1e6,
                     (double)u->latency_p99_ns / 1e6,
                     (unsigned long long)u->total_req,
                     (unsigned long long)u->total_fail);
        }
    }
    n = appf(buf, buf_len, n, "]}\n");
    if (n >= buf_len) n = buf_len - 1;
    return n;
}
