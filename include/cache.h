// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef CACHE_H
#define CACHE_H

#include <stdatomic.h>

#include "velox.h"

/* Fixed-memory exact-match LRU cache keyed by FNV-1a hash of the request
 * body. Only non-streaming, deterministic (temperature == 0) completions are
 * cached. */
typedef struct {
    uint64_t hash;      /* FNV-1a hash of the request body */
    char    *body;      /* cached request body (exact match key) */
    char    *response;  /* cached upstream response */
    size_t   body_len;
    size_t   resp_len;
    uint64_t hits;
    uint64_t ts;        /* LRU timestamp */
    int      in_use;
} cache_entry_t;

typedef struct {
    cache_entry_t *entries;
    size_t         capacity;
    size_t         count;
    _Atomic uint64_t lookups;
    _Atomic uint64_t hits;
    _Atomic uint64_t misses;
    _Atomic uint64_t evictions;
    uint64_t       ts;    /* global LRU clock (single-threaded mutator) */
} cache_t;

int   cache_init(cache_t *c, size_t capacity);
void  cache_cleanup(cache_t *c);

/* Look up by exact body match. Returns 1 on hit (fills out buffers), 0 on miss. */
int cache_get(cache_t *c, const char *body, size_t body_len,
              const char **out_resp, size_t *out_len);

/* Insert a response. Returns 0 on success. */
int cache_put(cache_t *c, const char *body, size_t body_len,
              const char *resp, size_t resp_len);

uint64_t cache_hit_ratio(const cache_t *c); /* basis points (0-10000) */
uint64_t cache_lookups(const cache_t *c);
uint64_t cache_hits(const cache_t *c);

#endif /* CACHE_H */
