// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef SLAB_H
#define SLAB_H

#include "velox.h"

/* Pre-allocated slab of connection state. One slot per concurrent connection. */
typedef struct {
    velox_fd_t fd;              /* -1 when slot is free */
    uint64_t   conn_id;
    uint64_t   last_active;     /* ns timestamp */
    uint8_t    in_use;
    uint8_t    is_streaming;    /* SSE pass-through mode */
} conn_slot_t;

typedef struct {
    conn_slot_t *slots;
    size_t       count;
    size_t       used;
} conn_slab_t;

int   conn_slab_init(conn_slab_t *slab, size_t count);
void  conn_slab_cleanup(conn_slab_t *slab);
int   conn_slab_acquire(conn_slab_t *slab, velox_fd_t fd, uint64_t conn_id,
                        conn_slot_t **out);
void  conn_slab_release(conn_slab_t *slab, conn_slot_t *slot);
conn_slot_t *conn_slab_lookup(conn_slab_t *slab, velox_fd_t fd);

#endif /* SLAB_H */
