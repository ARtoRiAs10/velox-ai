// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "metrics.h"
#include <stdio.h>
#include <string.h>

metrics_t g_metrics;
static uint64_t g_start_ns = 0;

void metrics_init(void) {
    g_start_ns = velox_now_ns();
}

double metrics_uptime_sec(void) {
    if (g_start_ns == 0) return 0.0;
    uint64_t now = velox_now_ns();
    if (now < g_start_ns) return 0.0;
    return (double)(now - g_start_ns) / 1000000000.0;
}

void metrics_inc_req_total(void) {
    atomic_fetch_add(&g_metrics.req_total, 1);
}
void metrics_inc_req_ok(void) {
    atomic_fetch_add(&g_metrics.req_ok, 1);
}
void metrics_inc_req_err(void) {
    atomic_fetch_add(&g_metrics.req_err, 1);
}
void metrics_inc_req_429(void) {
    atomic_fetch_add(&g_metrics.req_429, 1);
}
void metrics_inc_cache_hit(void) {
    atomic_fetch_add(&g_metrics.cache_hits, 1);
}
void metrics_inc_cache_lookup(void) {
    atomic_fetch_add(&g_metrics.cache_lookups, 1);
}
void metrics_inc_fallback(void) {
    atomic_fetch_add(&g_metrics.fallback_count, 1);
}
void metrics_add_sse_bytes(uint64_t n) {
    atomic_fetch_add(&g_metrics.sse_bytes, n);
}
void metrics_inc_active(void) {
    atomic_fetch_add(&g_metrics.active_conns, 1);
}
void metrics_dec_active(void) {
    if (atomic_load(&g_metrics.active_conns) > 0) {
        atomic_fetch_sub(&g_metrics.active_conns, 1);
    }
}
void metrics_inc_sse_active(void) {
    atomic_fetch_add(&g_metrics.active_sse, 1);
}
void metrics_dec_sse_active(void) {
    if (atomic_load(&g_metrics.active_sse) > 0) {
        atomic_fetch_sub(&g_metrics.active_sse, 1);
    }
}

size_t metrics_render(char *buf, size_t buf_len) {
    size_t n = 0;
    uint64_t rt = atomic_load(&g_metrics.req_total);
    uint64_t rok = atomic_load(&g_metrics.req_ok);
    uint64_t rerr = atomic_load(&g_metrics.req_err);
    uint64_t r429 = atomic_load(&g_metrics.req_429);
    uint64_t ch = atomic_load(&g_metrics.cache_hits);
    uint64_t cl = atomic_load(&g_metrics.cache_lookups);
    uint64_t fc = atomic_load(&g_metrics.fallback_count);
    uint64_t sb = atomic_load(&g_metrics.sse_bytes);
    uint64_t ac = atomic_load(&g_metrics.active_conns);
    uint64_t as = atomic_load(&g_metrics.active_sse);

    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_requests_total Total HTTP requests\n"
                  "# TYPE velox_requests_total counter\n"
                  "velox_requests_total %llu\n\n",
                  (unsigned long long)rt);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_requests_ok Successful requests\n"
                  "# TYPE velox_requests_ok counter\n"
                  "velox_requests_ok %llu\n\n",
                  (unsigned long long)rok);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_requests_errors Errored requests\n"
                  "# TYPE velox_requests_errors counter\n"
                  "velox_requests_errors %llu\n\n",
                  (unsigned long long)rerr);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_requests_429 Total 429 responses\n"
                  "# TYPE velox_requests_429 counter\n"
                  "velox_requests_429 %llu\n\n",
                  (unsigned long long)r429);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_cache_hits_total Cache hits\n"
                  "# TYPE velox_cache_hits_total counter\n"
                  "velox_cache_hits_total %llu\n\n",
                  (unsigned long long)ch);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_cache_lookups_total Cache lookups\n"
                  "# TYPE velox_cache_lookups_total counter\n"
                  "velox_cache_lookups_total %llu\n\n",
                  (unsigned long long)cl);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_cache_hit_ratio Cache hit ratio (basis points)\n"
                  "# TYPE velox_cache_hit_ratio gauge\n"
                  "velox_cache_hit_ratio %llu\n\n",
                  (unsigned long long)((cl > 0) ? (ch * 10000ULL / cl) : 0));
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_fallback_count Fallover attempts\n"
                  "# TYPE velox_fallback_count counter\n"
                  "velox_fallback_count %llu\n\n",
                  (unsigned long long)fc);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_sse_bytes_total SSE bytes streamed\n"
                  "# TYPE velox_sse_bytes_total counter\n"
                  "velox_sse_bytes_total %llu\n\n",
                  (unsigned long long)sb);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_active_connections Active connections\n"
                  "# TYPE velox_active_connections gauge\n"
                  "velox_active_connections %llu\n\n",
                  (unsigned long long)ac);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                  "# HELP velox_active_sse_streams Active SSE streams\n"
                  "# TYPE velox_active_sse_streams gauge\n"
                  "velox_active_sse_streams %llu\n\n",
                  (unsigned long long)as);
    return n;
}
