// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "slab.h"
#include <stdlib.h>
#include <string.h>

int conn_slab_init(conn_slab_t *slab, size_t count) {
    if (slab == NULL || count == 0 || count > MAX_CONNS) {
        return -1;
    }
    slab->slots = (conn_slot_t *)calloc(count, sizeof(conn_slot_t));
    if (slab->slots == NULL) {
        return -1;
    }
    slab->count = count;
    slab->used = 0;
    for (size_t i = 0; i < count; i++) {
        slab->slots[i].fd = -1;
        slab->slots[i].in_use = 0;
        slab->slots[i].last_active = 0;
        slab->slots[i].is_streaming = 0;
        slab->slots[i].conn_id = 0;
    }
    return 0;
}

void conn_slab_cleanup(conn_slab_t *slab) {
    if (slab == NULL || slab->slots == NULL) {
        return;
    }
    free(slab->slots);
    slab->slots = NULL;
    slab->count = 0;
    slab->used = 0;
}

int conn_slab_acquire(conn_slab_t *slab, velox_fd_t fd, uint64_t conn_id,
                      conn_slot_t **out) {
    if (slab == NULL || out == NULL || fd < 0) {
        return -1;
    }
    for (size_t i = 0; i < slab->count; i++) {
        conn_slot_t *s = &slab->slots[i];
        if (!s->in_use) {
            s->in_use = 1;
            s->fd = fd;
            s->conn_id = conn_id;
            s->last_active = velox_now_ns();
            s->is_streaming = 0;
            slab->used++;
            *out = s;
            return 0;
        }
    }
    return -1; /* slab full */
}

void conn_slab_release(conn_slab_t *slab, conn_slot_t *slot) {
    if (slab == NULL || slot == NULL) {
        return;
    }
    slot->in_use = 0;
    slot->fd = -1;
    slot->last_active = 0;
    slot->is_streaming = 0;
    if (slab->used > 0) {
        slab->used--;
    }
}

conn_slot_t *conn_slab_lookup(conn_slab_t *slab, velox_fd_t fd) {
    if (slab == NULL || fd < 0) {
        return NULL;
    }
    for (size_t i = 0; i < slab->count; i++) {
        conn_slot_t *s = &slab->slots[i];
        if (s->in_use && s->fd == fd) {
            return s;
        }
    }
    return NULL;
}
