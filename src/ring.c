// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "ring.h"
#include <stdlib.h>
#include <string.h>

int ring_init(ring_t *ring, size_t size) {
    if (ring == NULL || size == 0) {
        return -1;
    }
    ring->buf = (uint8_t *)malloc(size);
    if (ring->buf == NULL) {
        return -1;
    }
    ring->size = size;
    ring->head = 0;
    ring->tail = 0;
    return 0;
}

void ring_cleanup(ring_t *ring) {
    if (ring == NULL || ring->buf == NULL) {
        return;
    }
    free(ring->buf);
    ring->buf = NULL;
    ring->size = 0;
    ring->head = 0;
    ring->tail = 0;
}

static inline size_t ring_dist(size_t a, size_t b, size_t size) {
    return (a >= b) ? (a - b) : (size - b + a);
}

size_t ring_space(const ring_t *ring) {
    if (ring->size == 0) return 0;
    return ring->size - 1 - ring_dist(ring->head, ring->tail, ring->size);
}

size_t ring_avail(const ring_t *ring) {
    if (ring->size == 0) return 0;
    return ring_dist(ring->head, ring->tail, ring->size);
}

int ring_empty(const ring_t *ring) {
    return ring->head == ring->tail;
}

int ring_full(const ring_t *ring) {
    return ring_space(ring) == 0;
}

size_t ring_write(ring_t *ring, const void *data, size_t n) {
    size_t space = ring_space(ring);
    if (n > space) {
        n = space;
    }
    if (n == 0) {
        return 0;
    }
    size_t to_end = ring->size - ring->head;
    size_t first = (n < to_end) ? n : to_end;
    memcpy(ring->buf + ring->head, data, first);
    if (first < n) {
        memcpy(ring->buf, (const uint8_t *)data + first, n - first);
    }
    ring->head = (ring->head + n) % ring->size;
    return n;
}

size_t ring_read(ring_t *ring, void *data, size_t n) {
    size_t avail = ring_avail(ring);
    if (n > avail) {
        n = avail;
    }
    if (n == 0) {
        return 0;
    }
    size_t to_end = ring->size - ring->tail;
    size_t first = (n < to_end) ? n : to_end;
    memcpy(data, ring->buf + ring->tail, first);
    if (first < n) {
        memcpy((uint8_t *)data + first, ring->buf, n - first);
    }
    ring->tail = (ring->tail + n) % ring->size;
    return n;
}

uint8_t *ring_write_ptr(ring_t *ring, size_t *avail) {
    size_t space = ring_space(ring);
    if (space == 0) {
        *avail = 0;
        return NULL;
    }
    size_t to_end = ring->size - ring->head;
    /* Return only the contiguous writable region (may be less than total
     * space when the ring wraps around). */
    if (to_end == 0) {
        /* head at end: contiguous space from 0 to tail */
        *avail = (ring->tail == 0) ? 0 : ring->tail;
        return ring->buf;
    }
    *avail = (to_end < space) ? to_end : space;
    return ring->buf + ring->head;
}

void ring_commit(ring_t *ring, size_t n) {
    ring->head = (ring->head + n) % ring->size;
}

const uint8_t *ring_read_ptr(ring_t *ring, size_t *avail) {
    size_t a = ring_avail(ring);
    if (a == 0) {
        *avail = 0;
        return NULL;
    }
    size_t to_end = ring->size - ring->tail;
    /* Return only the contiguous readable region (may be less than total
     * available when the ring wraps around). */
    *avail = (to_end < a) ? to_end : a;
    return ring->buf + ring->tail;
}

void ring_consume(ring_t *ring, size_t n) {
    size_t avail = ring_avail(ring);
    if (n > avail) {
        n = avail;
    }
    ring->tail = (ring->tail + n) % ring->size;
}
