// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef EXPORTER_H
#define EXPORTER_H

#include "upstream.h"
#include "velox.h"

/* Render the compact /api/stats JSON snapshot. */
size_t exporter_render_stats(char *buf, size_t buf_len,
                             const upstream_pool_t *pool);

#endif /* EXPORTER_H */
