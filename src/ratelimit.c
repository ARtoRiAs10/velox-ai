// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "ratelimit.h"
#include <string.h>

#define FIXED_UNIT 1000ULL

static uint64_t ns_per_token(uint64_t rate_per_min) {
    if (rate_per_min == 0) {
        return 0; /* no refill: zero-rate bucket */
    }
    /* 60 seconds / rate, in nanoseconds per token. */
    uint64_t ns = (60ULL * 1000000000ULL) / rate_per_min;
    return (ns == 0) ? 1 : ns;
}

int ratelimit_init(ratelimit_t *rl, const gateway_cfg_t *cfg) {
    if (rl == NULL || cfg == NULL) {
        return -1;
    }
    memset(rl, 0, sizeof(*rl));
    rl->count = cfg->key_count;
    for (size_t i = 0; i < cfg->key_count; i++) {
        const api_key_cfg_t *kc = &cfg->keys[i];
        ratelimit_entry_t *e = &rl->entries[i];
        strncpy(e->key, kc->key, KEY_LEN - 1);
        e->key[KEY_LEN - 1] = '\0';
        e->bucket.refill_ns = ns_per_token(kc->rate_per_min);
        e->bucket.capacity = kc->burst * FIXED_UNIT;
        e->bucket.tokens = e->bucket.capacity;
        e->bucket.last_refill = velox_now_ns();
        atomic_store(&e->bucket.tokens, e->bucket.tokens);
        atomic_store(&e->bucket.last_refill, e->bucket.last_refill);
        atomic_init(&e->hits, 0);
        atomic_init(&e->rejects, 0);
    }
    return 0;
}

int ratelimit_check(ratelimit_t *rl, const char *key, uint64_t now_ns,
                    uint64_t *retry_after_ns) {
    if (rl == NULL || key == NULL) {
        return 0;
    }
    for (size_t i = 0; i < rl->count; i++) {
        ratelimit_entry_t *e = &rl->entries[i];
        if (strcmp(e->key, key) != 0) {
            continue;
        }
        token_bucket_t *b = &e->bucket;
        if (b->capacity == 0) {
            if (retry_after_ns) *retry_after_ns = 1000000000ULL;
            atomic_fetch_add(&e->rejects, 1);
            return 0;
        }
        uint64_t last = atomic_load_explicit(&b->last_refill,
                                             memory_order_acquire);
        uint64_t tokens = atomic_load_explicit(&b->tokens,
                                               memory_order_acquire);

        uint64_t new_tokens = tokens;
        if (b->refill_ns > 0) {
            uint64_t elapsed = (now_ns >= last) ? (now_ns - last) : 0;
            uint64_t add = (elapsed * FIXED_UNIT) / b->refill_ns;
            new_tokens = tokens + add;
            if (new_tokens > b->capacity) {
                new_tokens = b->capacity;
            }
        }

        if (new_tokens >= FIXED_UNIT) {
            new_tokens -= FIXED_UNIT;
            last = now_ns;
        } else {
            uint64_t deficit = FIXED_UNIT - new_tokens;
            uint64_t retry;
            if (b->refill_ns > 0) {
                retry = (deficit * b->refill_ns) / FIXED_UNIT;
            } else {
                retry = 60000000000ULL;
            }
            if (retry_after_ns) *retry_after_ns = retry;
            atomic_fetch_add(&e->rejects, 1);
            return 0;
        }

        atomic_store_explicit(&b->tokens, new_tokens, memory_order_release);
        atomic_store_explicit(&b->last_refill, last, memory_order_release);
        atomic_fetch_add(&e->hits, 1);
        return 1;
    }
    /* Unknown key: reject. */
    if (retry_after_ns) *retry_after_ns = 0;
    return 0;
}

int ratelimit_reload(ratelimit_t *rl, const gateway_cfg_t *cfg) {
    return ratelimit_init(rl, cfg);
}

uint64_t ratelimit_hits(const ratelimit_t *rl) {
    uint64_t s = 0;
    for (size_t i = 0; i < rl->count; i++) {
        s += atomic_load_explicit(&rl->entries[i].hits, memory_order_acquire);
    }
    return s;
}

uint64_t ratelimit_rejects(const ratelimit_t *rl) {
    uint64_t s = 0;
    for (size_t i = 0; i < rl->count; i++) {
        s += atomic_load_explicit(&rl->entries[i].rejects, memory_order_acquire);
    }
    return s;
}
