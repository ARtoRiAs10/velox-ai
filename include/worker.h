// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef WORKER_H
#define WORKER_H

#include "velox.h"
#include "config.h"
#include "ratelimit.h"
#include "cache.h"
#include "slab.h"
#include "upstream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque per-connection context. */
typedef struct conn_ctx conn_ctx_t;

/* Run the epoll event loop. Never returns (unless fatal). */
int worker_run(uint16_t listen_port,
               ratelimit_t *rl,
               cache_t *cache,
               upstream_pool_t *pool,
               conn_slab_t *slab);

/* Graceful shutdown request. */
void worker_stop(void);

/* Register a callback invoked safely from the event loop after SIGHUP. */
void worker_set_reload_cb(void (*cb)(void));

#ifdef __cplusplus
}
#endif

#endif /* WORKER_H */
