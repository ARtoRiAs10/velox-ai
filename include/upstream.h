// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef UPSTREAM_H
#define UPSTREAM_H

#include "config.h"
#include "velox.h"

typedef enum {
    UP_HEALTHY,
    UP_DEGRADED,   /* recently saw 429/5xx, still usable */
    UP_UNHEALTHY   /* circuit open — skip for cooldown */
} upstream_state_t;

typedef struct {
    upstream_cfg_t cfg;
    upstream_state_t state;
    uint64_t   fail_count;
    uint64_t   fail_until;    /* ns: circuit cooldown until this time */
    uint64_t   total_req;
    uint64_t   total_ok;
    uint64_t   total_fail;
    uint64_t   latency_ns_sum;
    uint64_t   latency_p50_ns;  /* crude EWMA */
    uint64_t   latency_p99_ns;
} upstream_t;

typedef struct {
    upstream_t items[MAX_UPSTREAMS];
    size_t     count;
    size_t     current; /* round-robin cursor */
} upstream_pool_t;

int upstream_pool_init(upstream_pool_t *pool, const gateway_cfg_t *cfg);

/* Pick the next healthy upstream (round-robin, skip unhealthy). Returns index
 * or -1 if none available. */
int upstream_pick(upstream_pool_t *pool, uint64_t now_ns);

/* Record outcome for the chosen upstream. */
void upstream_record_ok(upstream_pool_t *pool, size_t idx, uint64_t latency_ns);
void upstream_record_fail(upstream_pool_t *pool, size_t idx, uint64_t now_ns);

int  upstream_count(const upstream_pool_t *pool);
int  upstream_ok_count(const upstream_pool_t *pool);
const char *upstream_host(const upstream_pool_t *pool, size_t idx);
uint16_t upstream_port(const upstream_pool_t *pool, size_t idx);

#endif /* UPSTREAM_H */
