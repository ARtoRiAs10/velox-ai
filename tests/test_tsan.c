// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar
/* TSan concurrency test for lock-free budget and token-bucket accounting. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "budget.h"
#include "ratelimit.h"

#define THREADS 8
#define ITERS   10000

typedef struct {
    budget_t    *budget;
    ratelimit_t *rl;
} worker_arg_t;

static void *worker(void *ptr) {
    worker_arg_t *a = (worker_arg_t *)ptr;
    uint64_t now = velox_now_ns();
    for (int i = 0; i < ITERS; i++) {
        uint64_t retry = 0;
        (void)ratelimit_check(a->rl, "sk-tsan", now + (uint64_t)i, &retry);
        (void)budget_add_usage(a->budget, "sk-tsan", "tsan-model", 1, 1);
        if ((i & 255) == 0) (void)budget_check(a->budget, "sk-tsan");
    }
    return NULL;
}

int main(void) {
    gateway_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.key_count = 1;
    strcpy(cfg.keys[0].key, "sk-tsan");
    cfg.keys[0].rate_per_min = 1000000000ULL;
    cfg.keys[0].burst = 1000000000ULL;
    cfg.keys[0].budget_micro_usd = 0;
    cfg.model_count = 1;
    strcpy(cfg.models[0].name, "tsan-model");
    cfg.models[0].input_cost_per_1m = 500000;
    cfg.models[0].output_cost_per_1m = 500000;

    budget_t budget;
    ratelimit_t rl;
    if (budget_init(&budget, &cfg) != 0 || ratelimit_init(&rl, &cfg) != 0) {
        fprintf(stderr, "init failed\n");
        return 1;
    }

    pthread_t th[THREADS];
    worker_arg_t args[THREADS];
    for (int i = 0; i < THREADS; i++) {
        args[i].budget = &budget;
        args[i].rl = &rl;
        if (pthread_create(&th[i], NULL, worker, &args[i]) != 0) return 1;
    }
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);

    uint64_t expected = (uint64_t)THREADS * (uint64_t)ITERS;
    uint64_t actual = budget_key_spent(&budget, "sk-tsan");
    if (actual != expected) {
        fprintf(stderr, "budget accounting mismatch: %llu != %llu\n",
                (unsigned long long)actual, (unsigned long long)expected);
        return 1;
    }
    (void)ratelimit_hits(&rl);
    (void)ratelimit_rejects(&rl);
    budget_cleanup(&budget);
    printf("tsan concurrency test: %d threads x %d iterations passed\n",
           THREADS, ITERS);
    return 0;
}
