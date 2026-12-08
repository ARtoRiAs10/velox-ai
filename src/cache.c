// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "cache.h"
#include <stdlib.h>
#include <string.h>

#define FNV_OFFSET 14695981039346656037ULL
#define FNV_PRIME  1099511628211ULL

static uint64_t fnv1a(const char *data, size_t len) {
    uint64_t hash = FNV_OFFSET;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)(unsigned char)data[i];
        hash *= FNV_PRIME;
    }
    return hash;
}

int cache_init(cache_t *c, size_t capacity) {
    if (c == NULL || capacity == 0) {
        return -1;
    }
    c->entries = (cache_entry_t *)calloc(capacity, sizeof(cache_entry_t));
    if (c->entries == NULL) {
        return -1;
    }
    c->capacity = capacity;
    c->count = 0;
    c->lookups = 0;
    c->hits = 0;
    c->misses = 0;
    c->evictions = 0;
    c->ts = 1;
    return 0;
}

void cache_cleanup(cache_t *c) {
    if (c == NULL || c->entries == NULL) {
        return;
    }
    for (size_t i = 0; i < c->capacity; i++) {
        free(c->entries[i].body);
        free(c->entries[i].response);
    }
    free(c->entries);
    c->entries = NULL;
    c->capacity = 0;
    c->count = 0;
}

static int find_slot(cache_t *c, uint64_t hash, const char *body,
                     size_t body_len, size_t *out_idx) {
    size_t start = hash % c->capacity;
    size_t tombstone = c->capacity; /* not found */
    for (size_t probe = 0; probe < c->capacity; probe++) {
        size_t idx = (start + probe) % c->capacity;
        cache_entry_t *e = &c->entries[idx];
        if (!e->in_use) {
            if (e->body == NULL && e->response == NULL) {
                /* truly empty: stop here */
                *out_idx = (tombstone == c->capacity) ? idx : tombstone;
                return 0; /* not present */
            }
            if (tombstone == c->capacity) tombstone = idx;
            continue;
        }
        if (e->hash == hash && e->body_len == body_len &&
            memcmp(e->body, body, body_len) == 0) {
            *out_idx = idx;
            return 1; /* hit */
        }
    }
    *out_idx = (tombstone == c->capacity) ? start : tombstone;
    return 0;
}

int cache_get(cache_t *c, const char *body, size_t body_len,
              const char **out_resp, size_t *out_len) {
    if (c == NULL || body == NULL || out_resp == NULL || out_len == NULL) {
        return 0;
    }
    atomic_fetch_add(&c->lookups, 1);
    uint64_t hash = fnv1a(body, body_len);
    size_t idx;
    if (!find_slot(c, hash, body, body_len, &idx)) {
        atomic_fetch_add(&c->misses, 1);
        return 0;
    }
    cache_entry_t *e = &c->entries[idx];
    atomic_fetch_add(&c->hits, 1);
    e->hits++;
    e->ts = c->ts++;
    *out_resp = e->response;
    *out_len = e->resp_len;
    return 1;
}

int cache_put(cache_t *c, const char *body, size_t body_len,
              const char *resp, size_t resp_len) {
    if (c == NULL || body == NULL || resp == NULL) {
        return -1;
    }
    uint64_t hash = fnv1a(body, body_len);
    size_t idx;
    int present = find_slot(c, hash, body, body_len, &idx);
    cache_entry_t *e = &c->entries[idx];

    if (present) {
        /* update existing */
        free(e->response);
        e->response = (char *)malloc(resp_len + 1);
        if (e->response == NULL) return -1;
        memcpy(e->response, resp, resp_len);
        e->response[resp_len] = '\0';
        e->resp_len = resp_len;
        e->ts = c->ts++;
        e->hits++;
        return 0;
    }

    /* need to insert; evict LRU if full */
    if (c->count >= c->capacity) {
        size_t lru = 0;
        uint64_t oldest = c->entries[0].ts;
        for (size_t i = 1; i < c->capacity; i++) {
            if (!c->entries[i].in_use) continue;
            if (c->entries[i].ts < oldest) {
                oldest = c->entries[i].ts;
                lru = i;
            }
        }
        e = &c->entries[lru];
        idx = lru;
        free(e->body);
        free(e->response);
        memset(e, 0, sizeof(*e));
        c->count--;
        atomic_fetch_add(&c->evictions, 1);
    }

    e->in_use = 1;
    e->hash = hash;
    e->body = (char *)malloc(body_len + 1);
    if (e->body == NULL) return -1;
    memcpy(e->body, body, body_len);
    e->body[body_len] = '\0';
    e->body_len = body_len;
    e->response = (char *)malloc(resp_len + 1);
    if (e->response == NULL) { free(e->body); e->body = NULL; return -1; }
    memcpy(e->response, resp, resp_len);
    e->response[resp_len] = '\0';
    e->resp_len = resp_len;
    e->ts = c->ts++;
    e->hits = 1;
    c->count++;
    return 0;
}

uint64_t cache_hit_ratio(const cache_t *c) {
    if (c == NULL || c->lookups == 0) return 0;
    return (c->hits * 10000ULL) / c->lookups;
}

uint64_t cache_lookups(const cache_t *c) {
    return c ? c->lookups : 0;
}

uint64_t cache_hits(const cache_t *c) {
    return c ? c->hits : 0;
}
