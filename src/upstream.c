// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "upstream.h"
#include <string.h>

int upstream_pool_init(upstream_pool_t *pool, const gateway_cfg_t *cfg) {
    if (pool == NULL || cfg == NULL) {
        return -1;
    }
    memset(pool, 0, sizeof(*pool));
    pool->count = cfg->upstream_count;
    pool->current = 0;
    for (size_t i = 0; i < cfg->upstream_count; i++) {
        upstream_t *u = &pool->items[i];
        u->cfg = cfg->upstreams[i];
        u->state = UP_HEALTHY;
        u->fail_count = 0;
        u->fail_until = 0;
        u->total_req = 0;
        u->total_ok = 0;
        u->total_fail = 0;
        u->latency_ns_sum = 0;
        u->latency_p50_ns = 0;
        u->latency_p99_ns = 0;
    }
    return 0;
}

int upstream_pick(upstream_pool_t *pool, uint64_t now_ns) {
    if (pool == NULL || pool->count == 0) {
        return -1;
    }
    size_t start = pool->current % pool->count;
    for (size_t i = 0; i < pool->count; i++) {
        size_t idx = (start + i) % pool->count;
        upstream_t *u = &pool->items[idx];
        if (u->state == UP_UNHEALTHY) {
            if (now_ns >= u->fail_until) {
                u->state = UP_HEALTHY;
                u->fail_count = 0;
            } else {
                continue;
            }
        }
        pool->current = (idx + 1) % pool->count;
        return (int)idx;
    }
    return -1;
}

void upstream_record_ok(upstream_pool_t *pool, size_t idx,
                        uint64_t latency_ns) {
    if (pool == NULL || idx >= pool->count) return;
    upstream_t *u = &pool->items[idx];
    u->total_req++;
    u->total_ok++;
    if (u->state == UP_DEGRADED) {
        u->state = UP_HEALTHY;
        u->fail_count = 0;
    }
    /* EWMA for p50 / p99 approximations. */
    u->latency_ns_sum += latency_ns;
    u->latency_p50_ns = (u->latency_p50_ns * 9 + latency_ns) / 10;
    u->latency_p99_ns = (u->latency_p99_ns * 97 + latency_ns * 3) / 100;
    if (u->latency_p99_ns < u->latency_p50_ns) {
        u->latency_p99_ns = u->latency_p50_ns;
    }
}

void upstream_record_fail(upstream_pool_t *pool, size_t idx,
                          uint64_t now_ns) {
    if (pool == NULL || idx >= pool->count) return;
    upstream_t *u = &pool->items[idx];
    u->total_req++;
    u->total_fail++;
    u->fail_count++;
    if (u->fail_count >= 3) {
        u->state = UP_UNHEALTHY;
        u->fail_until = now_ns + (uint64_t)5 * 1000000000ULL; /* 5s cooldown */
    } else {
        u->state = UP_DEGRADED;
    }
}

int upstream_count(const upstream_pool_t *pool) {
    return pool ? (int)pool->count : 0;
}

int upstream_ok_count(const upstream_pool_t *pool) {
    if (!pool) return 0;
    int n = 0;
    for (size_t i = 0; i < pool->count; i++) {
        if (pool->items[i].state == UP_HEALTHY) n++;
    }
    return n;
}

const char *upstream_host(const upstream_pool_t *pool, size_t idx) {
    if (!pool || idx >= pool->count) return "";
    return pool->items[idx].cfg.host;
}

uint16_t upstream_port(const upstream_pool_t *pool, size_t idx) {
    if (!pool || idx >= pool->count) return 0;
    return pool->items[idx].cfg.port;
}
