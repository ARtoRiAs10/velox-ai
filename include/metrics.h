// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef METRICS_H
#define METRICS_H

#include "velox.h"
#include <stdatomic.h>

typedef struct {
    _Atomic uint64_t req_total;
    _Atomic uint64_t req_ok;
    _Atomic uint64_t req_err;
    _Atomic uint64_t req_429;
    _Atomic uint64_t cache_hits;
    _Atomic uint64_t cache_lookups;
    _Atomic uint64_t fallback_count;
    _Atomic uint64_t sse_bytes;
    _Atomic uint64_t active_conns;
    _Atomic uint64_t active_sse;
} metrics_t;

/* Global metrics instance. */
extern metrics_t g_metrics;

void metrics_inc_req_total(void);
void metrics_inc_req_ok(void);
void metrics_inc_req_err(void);
void metrics_inc_req_429(void);
void metrics_inc_cache_hit(void);
void metrics_inc_cache_lookup(void);
void metrics_inc_fallback(void);
void metrics_add_sse_bytes(uint64_t n);
void metrics_inc_active(void);
void metrics_dec_active(void);
void metrics_inc_sse_active(void);
void metrics_dec_sse_active(void);

/* Process start time / uptime helpers for the stats exporter. */
void   metrics_init(void);
double metrics_uptime_sec(void);

/* Render Prometheus text exposition into buf. Returns bytes written. */
size_t metrics_render(char *buf, size_t buf_len);

#endif /* METRICS_H */
