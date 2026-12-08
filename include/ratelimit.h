// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef RATELIMIT_H
#define RATELIMIT_H

#include "config.h"
#include <stdatomic.h>

/* Lock-free token bucket per API key. */
typedef struct {
    _Atomic uint64_t tokens;      /* current token count (fixed-point *1000) */
    _Atomic uint64_t last_refill; /* last refill timestamp (ns) */
    uint64_t         refill_ns;   /* ns per token */
    uint64_t         capacity;    /* bucket capacity (fixed-point *1000) */
} token_bucket_t;

typedef struct {
    char            key[KEY_LEN];
    token_bucket_t  bucket;
    uint64_t        hits;       /* requests allowed */
    uint64_t        rejects;    /* requests rejected (429) */
} ratelimit_entry_t;

typedef struct {
    ratelimit_entry_t entries[MAX_API_KEYS];
    size_t            count;
} ratelimit_t;

/* Initialize from config. */
int ratelimit_init(ratelimit_t *rl, const gateway_cfg_t *cfg);

/* Try to consume one token for the given key. Returns 1 if allowed, 0 if
 * rate limited (caller should respond 429 + Retry-After). */
int ratelimit_check(ratelimit_t *rl, const char *key, uint64_t now_ns,
                    uint64_t *retry_after_ns);

/* Re-apply config at runtime (hot reload). */
int ratelimit_reload(ratelimit_t *rl, const gateway_cfg_t *cfg);

uint64_t ratelimit_hits(const ratelimit_t *rl);
uint64_t ratelimit_rejects(const ratelimit_t *rl);

#endif /* RATELIMIT_H */
