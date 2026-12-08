// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "budget.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

budget_t g_budget;

static const char *find_bytes(const char *buf, size_t len, const char *needle,
                              size_t nlen) {
    if (buf == NULL || needle == NULL || nlen == 0 || len < nlen) {
        return NULL;
    }
    for (size_t i = 0; i + nlen <= len; i++) {
        if (buf[i] == needle[0] &&
            memcmp(buf + i, needle, nlen) == 0) {
            return buf + i;
        }
    }
    return NULL;
}

static const char *skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

static int parse_number(const char **pp, const char *end, uint64_t *out) {
    const char *p = skip_ws(*pp, end);
    if (p >= end || !isdigit((unsigned char)*p)) {
        return -1;
    }
    uint64_t v = 0;
    while (p < end && isdigit((unsigned char)*p)) {
        v = (v * 10U) + (uint64_t)(*p - '0');
        p++;
    }
    *pp = p;
    *out = v;
    return 0;
}

static int json_find_u64(const char *buf, size_t len, const char *key,
                         uint64_t *out) {
    size_t klen = strlen(key);
    const char *p = find_bytes(buf, len, key, klen);
    if (p == NULL) {
        return 0;
    }
    const char *end = buf + len;
    p += klen;
    p = skip_ws(p, end);
    if (p >= end || *p != ':') {
        return 0;
    }
    p++;
    uint64_t v = 0;
    if (parse_number(&p, end, &v) != 0) {
        return 0;
    }
    *out = v;
    return 1;
}

int budget_extract_usage(const char *buf, size_t len, uint64_t *prompt_tokens,
                         uint64_t *completion_tokens) {
    if (buf == NULL || prompt_tokens == NULL || completion_tokens == NULL) {
        return 0;
    }
    uint64_t prompt = 0;
    uint64_t completion = 0;
    int found_prompt = json_find_u64(buf, len, "\"prompt_tokens\"", &prompt);
    int found_completion = json_find_u64(buf, len, "\"completion_tokens\"",
                                        &completion);
    *prompt_tokens = prompt;
    *completion_tokens = completion;
    return (found_prompt || found_completion) ? 1 : 0;
}

int budget_extract_model(const char *buf, size_t len, char *out,
                         size_t out_len) {
    if (buf == NULL || out == NULL || out_len == 0) {
        return 0;
    }
    out[0] = '\0';
    const char *p = find_bytes(buf, len, "\"model\"", 7);
    if (p == NULL) {
        return 0;
    }
    const char *end = buf + len;
    p += 7;
    p = skip_ws(p, end);
    if (p >= end || *p != ':') {
        return 0;
    }
    p++;
    p = skip_ws(p, end);
    if (p >= end || *p != '"') {
        return 0;
    }
    p++;
    size_t n = 0;
    while (p < end && *p != '"' && n + 1 < out_len) {
        out[n++] = *p++;
    }
    out[n] = '\0';
    return n > 0 ? 1 : 0;
}

int budget_init(budget_t *b, const gateway_cfg_t *cfg) {
    if (b == NULL || cfg == NULL) {
        return -1;
    }
    memset(b, 0, sizeof(*b));
    b->count = cfg->key_count;
    for (size_t i = 0; i < cfg->key_count; i++) {
        budget_entry_t *e = &b->entries[i];
        strncpy(e->key, cfg->keys[i].key, KEY_LEN - 1);
        e->key[KEY_LEN - 1] = '\0';
        e->budget_micro_usd = cfg->keys[i].budget_micro_usd;
        atomic_init(&e->spent_micro_usd, 0);
        atomic_init(&e->in_flight, 0);
        atomic_init(&e->rejected, 0);
    }
    b->model_count = cfg->model_count;
    for (size_t i = 0; i < cfg->model_count; i++) {
        b->models[i] = cfg->models[i];
    }
    atomic_init(&b->rejected_total, 0);
    atomic_init(&b->estimated_total, 0);
    return 0;
}

void budget_cleanup(budget_t *b) {
    if (b == NULL) return;
    memset(b, 0, sizeof(*b));
}

static budget_entry_t *find_entry(budget_t *b, const char *key) {
    if (b == NULL || key == NULL) return NULL;
    for (size_t i = 0; i < b->count; i++) {
        if (strcmp(b->entries[i].key, key) == 0) {
            return &b->entries[i];
        }
    }
    return NULL;
}

static const model_cfg_t *find_model(const budget_t *b, const char *model) {
    if (b == NULL || model == NULL || model[0] == '\0') return NULL;
    for (size_t i = 0; i < b->model_count; i++) {
        if (strcmp(b->models[i].name, model) == 0) {
            return &b->models[i];
        }
    }
    return NULL;
}

int budget_check(budget_t *b, const char *key) {
    budget_entry_t *e = find_entry(b, key);
    if (e == NULL) {
        return 1; /* unknown keys are handled by the auth/rate-limit layer */
    }
    if (e->budget_micro_usd == 0) {
        return 1; /* unlimited */
    }
    /* Reserve one micro-dollar of admission capacity atomically. This keeps
     * concurrent requests from all passing the cap check at the same instant.
     * The reservation is released by budget_add_usage()/budget_release(). */
    uint64_t in_flight = atomic_load_explicit(&e->in_flight,
                                              memory_order_acquire);
    for (;;) {
        uint64_t spent = atomic_load_explicit(&e->spent_micro_usd,
                                              memory_order_acquire);
        if (spent >= e->budget_micro_usd ||
            in_flight >= e->budget_micro_usd - spent) {
            atomic_fetch_add_explicit(&e->rejected, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&b->rejected_total, 1,
                                      memory_order_relaxed);
            return 0;
        }
        if (atomic_compare_exchange_weak_explicit(
                &e->in_flight, &in_flight, in_flight + 1,
                memory_order_acq_rel, memory_order_acquire)) {
            return 1;
        }
    }
}

void budget_release(budget_t *b, const char *key) {
    budget_entry_t *e = find_entry(b, key);
    if (e == NULL) return;
    uint64_t in_flight = atomic_load_explicit(&e->in_flight,
                                              memory_order_acquire);
    while (in_flight > 0) {
        if (atomic_compare_exchange_weak_explicit(
                &e->in_flight, &in_flight, in_flight - 1,
                memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }
}

uint64_t budget_add_usage(budget_t *b, const char *key, const char *model,
                          uint64_t prompt_tokens, uint64_t completion_tokens) {
    budget_entry_t *e = find_entry(b, key);
    if (e == NULL || (prompt_tokens == 0 && completion_tokens == 0)) {
        return 0;
    }
    const model_cfg_t *m = find_model(b, model);
    if (m == NULL && b->model_count > 0) {
        m = &b->models[0];
    }
    if (m == NULL) {
        return 0;
    }
    uint64_t cost = (prompt_tokens * m->input_cost_per_1m +
                     completion_tokens * m->output_cost_per_1m) / 1000000ULL;
    if (cost > 0) {
        atomic_fetch_add_explicit(&e->spent_micro_usd, cost,
                                  memory_order_relaxed);
    }
    budget_release(b, key);
    return cost;
}

uint64_t budget_add_estimate(budget_t *b, const char *key, const char *model,
                             uint64_t response_bytes) {
    if (response_bytes == 0) return 0;
    uint64_t tokens = response_bytes / 4ULL;
    if (tokens == 0) tokens = 1;
    uint64_t cost = budget_add_usage(b, key, model, 0, tokens);
    atomic_fetch_add_explicit(&b->estimated_total, 1, memory_order_relaxed);
    return cost;
}

static uint64_t key_fingerprint(const char *key) {
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)key; *p != 0; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t budget_key_spent(const budget_t *b, const char *key) {
    if (b == NULL || key == NULL) return 0;
    for (size_t i = 0; i < b->count; i++) {
        if (strcmp(b->entries[i].key, key) == 0) {
            return atomic_load_explicit(&b->entries[i].spent_micro_usd,
                                        memory_order_acquire);
        }
    }
    return 0;
}

uint64_t budget_rejected_total(const budget_t *b) {
    if (b == NULL) return 0;
    return atomic_load_explicit(&b->rejected_total, memory_order_acquire);
}

size_t budget_render_metrics(const budget_t *b, char *buf, size_t buf_len) {
    if (b == NULL || buf == NULL || buf_len == 0) return 0;
    size_t n = 0;
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                          "# HELP velox_budget_spent_micro_usd Per-key spend "
                          "in micro-dollars\n"
                          "# TYPE velox_budget_spent_micro_usd gauge\n");
    for (size_t i = 0; i < b->count && n < buf_len; i++) {
        uint64_t spent = atomic_load_explicit(&b->entries[i].spent_micro_usd,
                                              memory_order_acquire);
        n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                              "velox_budget_spent_micro_usd{key_id=\"%016llx\"} "
                              "%llu\n",
                              (unsigned long long)key_fingerprint(
                                  b->entries[i].key),
                              (unsigned long long)spent);
    }
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                          "# HELP velox_budget_rejected_total Requests rejected "
                          "because the daily cap was reached\n"
                          "# TYPE velox_budget_rejected_total counter\n"
                          "velox_budget_rejected_total %llu\n"
                          "# HELP velox_budget_estimated_total Responses charged "
                          "with the byte-estimate fallback\n"
                          "# TYPE velox_budget_estimated_total counter\n"
                          "velox_budget_estimated_total %llu\n\n",
                          (unsigned long long)budget_rejected_total(b),
                          (unsigned long long)atomic_load_explicit(
                              &b->estimated_total, memory_order_acquire));
    return n;
}
