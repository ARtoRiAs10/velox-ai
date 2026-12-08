// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef VELOX_H
#define VELOX_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ---------------------------------------------------------------- limits */
#define MAX_CONNS          4096
#define MAX_UPSTREAMS      16
#define MAX_HEADERS        64
#define HEADER_NAME_LEN    64
#define HEADER_VALUE_LEN   512
#define REQUEST_LINE_LEN   2048
#define CONF_PATH          "gateway.conf"
#define CACHE_SIZE_DEFAULT 1024
#define RING_SIZE          65536
#define SOCK_BUF_SIZE      16384

#define HTTP_OK            200
#define HTTP_TOO_MANY      429
#define HTTP_SERVICE_UNAV  503
#define HTTP_BAD_GATEWAY   502
#define HTTP_BAD_REQUEST   400
#define HTTP_REQUEST_TIMEOUT 408
#define HTTP_PAYLOAD_TOO_LARGE 413
#define HTTP_HEADERS_TOO_LARGE 431

typedef int32_t velox_fd_t;

/* Monotonic clock helper (nanoseconds). */
uint64_t velox_now_ns(void);

/* Simple string view used by the zero-copy parser. */
typedef struct {
    const char *data;
    size_t      len;
} velox_str_t;

#endif /* VELOX_H */
