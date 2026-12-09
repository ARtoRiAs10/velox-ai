// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "budget.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        fprintf(stderr, "  [FAIL] %s (%s:%d)\n", (msg), __FILE__, __LINE__); \
    } \
} while (0)

static void make_cfg(gateway_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->key_count = 1;
    strcpy(cfg->keys[0].key, "sk-budget");
    cfg->keys[0].budget_micro_usd = 1000;
    cfg->model_count = 1;
    strcpy(cfg->models[0].name, "priced-model");
    cfg->models[0].input_cost_per_1m = 1000000;  /* 1 micro / token */
    cfg->models[0].output_cost_per_1m = 2000000; /* 2 micro / token */
}

typedef struct {
    budget_t *b;
    int iterations;
} thread_arg_t;

static void *spend_thread(void *arg) {
    thread_arg_t *a = (thread_arg_t *)arg;
    for (int i = 0; i < a->iterations; i++) {
        budget_add_usage(a->b, "sk-budget", "priced-model", 1, 0);
    }
    return NULL;
}

static void test_usage_and_cutoff(void) {
    gateway_cfg_t cfg;
    make_cfg(&cfg);
    budget_t b;
    CHECK(budget_init(&b, &cfg) == 0, "budget init");
    CHECK(budget_key_spent(&b, "sk-budget") == 0, "budget starts at zero");
    CHECK(budget_check(&b, "sk-budget") == 1, "budget allows under cap");

    uint64_t cost = budget_add_usage(&b, "sk-budget", "priced-model", 100, 50);
    CHECK(cost == 200, "cost arithmetic (100 in + 50 out)");
    CHECK(budget_key_spent(&b, "sk-budget") == 200, "spend accumulates");

    budget_add_usage(&b, "sk-budget", "priced-model", 400, 200);
    CHECK(budget_key_spent(&b, "sk-budget") == 1000, "spend reaches cap");
    CHECK(budget_check(&b, "sk-budget") == 0, "budget rejects at cap");
    CHECK(budget_rejected_total(&b) == 1, "budget reject counter");
    CHECK(budget_check(&b, "sk-budget") == 0, "budget stays rejected");
    CHECK(budget_rejected_total(&b) == 2, "budget reject counter grows");
    budget_cleanup(&b);
}

static void test_atomic_concurrency(void) {
    gateway_cfg_t cfg;
    make_cfg(&cfg);
    cfg.keys[0].budget_micro_usd = 0; /* unlimited: only exercise atomics */
    budget_t b;
    CHECK(budget_init(&b, &cfg) == 0, "concurrency budget init");

    enum { THREADS = 8, ITERS = 2000 };
    pthread_t th[THREADS];
    thread_arg_t args[THREADS];
    for (int i = 0; i < THREADS; i++) {
        args[i].b = &b;
        args[i].iterations = ITERS;
        CHECK(pthread_create(&th[i], NULL, spend_thread, &args[i]) == 0,
              "spawn spend thread");
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(th[i], NULL);
    }
    CHECK(budget_key_spent(&b, "sk-budget") ==
          (uint64_t)THREADS * ITERS, "lock-free spend sum exact");
    budget_cleanup(&b);
}

static void *capped_thread(void *arg) {
    thread_arg_t *a = (thread_arg_t *)arg;
    for (int i = 0; i < a->iterations; i++) {
        if (budget_check(a->b, "sk-budget")) {
            budget_add_usage(a->b, "sk-budget", "priced-model", 1, 0);
        }
    }
    return NULL;
}

static void test_concurrent_cap_bound(void) {
    gateway_cfg_t cfg;
    make_cfg(&cfg);
    cfg.keys[0].budget_micro_usd = 1000;
    budget_t b;
    CHECK(budget_init(&b, &cfg) == 0, "bounded concurrency budget init");

    enum { THREADS = 8, ITERS = 2000 };
    pthread_t th[THREADS];
    thread_arg_t args[THREADS];
    for (int i = 0; i < THREADS; i++) {
        args[i].b = &b;
        args[i].iterations = ITERS;
        CHECK(pthread_create(&th[i], NULL, capped_thread, &args[i]) == 0,
              "spawn capped thread");
    }
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);

    uint64_t spent = budget_key_spent(&b, "sk-budget");
    CHECK(spent <= 1000, "concurrent spend never exceeds documented cap");
    CHECK(spent == 1000, "concurrent requests fill the cap exactly");
    budget_cleanup(&b);
}

static void test_estimated_usage(void) {
    gateway_cfg_t cfg;
    make_cfg(&cfg);
    cfg.keys[0].budget_micro_usd = 0;
    budget_t b;
    CHECK(budget_init(&b, &cfg) == 0, "estimated budget init");

    const char *body = "{\"choices\":[{\"delta\":{\"content\":\"hello\"}}]}";
    uint64_t cost = budget_add_estimate(&b, "sk-budget", "priced-model",
                                        (uint64_t)strlen(body));
    CHECK(cost > 0, "byte estimate charges non-zero cost");
    CHECK(budget_key_spent(&b, "sk-budget") == cost, "estimate accumulates");
    char metrics[2048];
    size_t n = budget_render_metrics(&b, metrics, sizeof(metrics));
    CHECK(n > 0 && strstr(metrics, "velox_budget_estimated_total 1") != NULL,
          "estimate fallback is exported in metrics");
    budget_cleanup(&b);
}

static void test_usage_extraction(void) {
    uint64_t p = 0;
    uint64_t c = 0;
    const char *json =
        "{\"id\":\"x\",\"usage\":{\"prompt_tokens\":123,"
        "\"completion_tokens\":45,\"total_tokens\":168}}";
    CHECK(budget_extract_usage(json, strlen(json), &p, &c) == 1,
          "JSON usage found");
    CHECK(p == 123 && c == 45, "JSON usage values");

    const char *sse =
        "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":12,"
        "\"completion_tokens\":34}}\n\ndata: [DONE]\n\n";
    p = c = 0;
    CHECK(budget_extract_usage(sse, strlen(sse), &p, &c) == 1,
          "SSE usage found");
    CHECK(p == 12 && c == 34, "SSE usage values");

    const char *none = "{\"choices\":[{\"message\":\"hi\"}]}";
    CHECK(budget_extract_usage(none, strlen(none), &p, &c) == 0,
          "missing usage not misdetected");

    char model[64];
    const char *req = "{\"model\": \"priced-model\", \"messages\":[]}";
    CHECK(budget_extract_model(req, strlen(req), model, sizeof(model)) == 1,
          "model extraction found");
    CHECK(strcmp(model, "priced-model") == 0, "model extraction value");
}

int main(void) {
    test_usage_and_cutoff();
    test_atomic_concurrency();
    test_concurrent_cap_bound();
    test_estimated_usage();
    test_usage_extraction();
    printf("budget tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
