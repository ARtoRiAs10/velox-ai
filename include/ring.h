// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef RING_H
#define RING_H

#include "velox.h"

/* Single-producer / single-consumer bounded byte ring (zero-copy hot path). */
typedef struct {
    uint8_t *buf;
    size_t    size;
    size_t    head;   /* write index */
    size_t    tail;   /* read index */
} ring_t;

int  ring_init(ring_t *ring, size_t size);
void ring_cleanup(ring_t *ring);

/* Returns bytes written (may be < n when full). Caller must check. */
size_t ring_write(ring_t *ring, const void *data, size_t n);
/* Returns bytes read (may be < n when empty). */
size_t ring_read(ring_t *ring, void *data, size_t n);

/* Direct access for zero-copy sends: fill up to n contiguous bytes, returns
 * the pointer to write into and advances nothing until ring_commit is called. */
uint8_t *ring_write_ptr(ring_t *ring, size_t *avail);
void    ring_commit(ring_t *ring, size_t n);

/* Direct access for zero-copy reads: contiguous readable region. */
const uint8_t *ring_read_ptr(ring_t *ring, size_t *avail);
void           ring_consume(ring_t *ring, size_t n);

size_t ring_space(const ring_t *ring);
size_t ring_avail(const ring_t *ring);
int    ring_empty(const ring_t *ring);
int    ring_full(const ring_t *ring);

#endif /* RING_H */
