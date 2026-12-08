// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef BUDGET_H
#define BUDGET_H

#include <stdatomic.h>

#include "config.h"

/* Fixed-size, lock-free per-key spend accounting. All counters are atomics so
 * worker threads can update spend concurrently without locks. */
typedef struct {
    char             key[KEY_LEN];
    uint64_t         budget_micro_usd;
    _Atomic uint64_t spent_micro_usd;
    _Atomic uint64_t in_flight;   /* admitted requests not yet finalized */
    _Atomic uint64_t rejected;
} budget_entry_t;

typedef struct {
    budget_entry_t entries[MAX_API_KEYS];
    size_t         count;
    model_cfg_t    models[MAX_MODELS];
    size_t         model_count;
    _Atomic uint64_t rejected_total;
    _Atomic uint64_t estimated_total;
} budget_t;

extern budget_t g_budget;

int  budget_init(budget_t *b, const gateway_cfg_t *cfg);
void budget_cleanup(budget_t *b);

/* Returns 1 when the request may proceed, 0 when the daily cap is reached. */
int budget_check(budget_t *b, const char *key);

/* Add spend for a completed request and release its admission reservation.
 * Returns the micro-dollar cost charged. */
uint64_t budget_add_usage(budget_t *b, const char *key, const char *model,
                          uint64_t prompt_tokens, uint64_t completion_tokens);

/* Release an admission reservation without charging (cache hit, local error). */
void budget_release(budget_t *b, const char *key);

/* Charge a deterministic byte-based estimate when a provider omits usage.
 * Returns the micro-dollar cost charged. */
uint64_t budget_add_estimate(budget_t *b, const char *key, const char *model,
                             uint64_t response_bytes);

uint64_t budget_key_spent(const budget_t *b, const char *key);
uint64_t budget_rejected_total(const budget_t *b);

/* Zero-allocation JSON usage extraction. Looks for "prompt_tokens" and
 * "completion_tokens" anywhere in the supplied body/SSE tail. */
int budget_extract_usage(const char *buf, size_t len, uint64_t *prompt_tokens,
                         uint64_t *completion_tokens);

/* Extract the request model name from a JSON body (zero allocation). */
int budget_extract_model(const char *buf, size_t len, char *out,
                         size_t out_len);

/* Render Prometheus metrics for budget state. Returns bytes written. */
size_t budget_render_metrics(const budget_t *b, char *buf, size_t buf_len);

#endif /* BUDGET_H */
