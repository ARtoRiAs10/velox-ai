// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef TLS_H
#define TLS_H

#include <sys/types.h>

#include "velox.h"

/* Thin transport wrapper: raw read()/write() by default, non-blocking
 * OpenSSL when the library is built with -DVELOX_USE_TLS. */
typedef struct {
    velox_fd_t fd;
    int        use_tls;
    int        want_read;
    int        want_write;
#ifdef VELOX_USE_TLS
    void      *ssl; /* SSL * */
#endif
} velox_conn_t;

/* Initialize the shared client context and default CA verification. */
int  velox_tls_init(int insecure_skip_verify);
void velox_tls_shutdown(void);
int  velox_tls_available(void);

/* Attach a transport to an already-connected non-blocking fd. */
int velox_conn_init(velox_conn_t *c, velox_fd_t fd, int use_tls,
                    const char *hostname);
void velox_conn_cleanup(velox_conn_t *c);

/* Returns 1 when complete, 0 on WANT_READ/WANT_WRITE, -1 on error. */
int velox_conn_handshake(velox_conn_t *c);

/* Return bytes, 0 on clean EOF, -1 on error/EAGAIN. errno is set to EAGAIN
 * for non-blocking retry. */
ssize_t velox_conn_read(velox_conn_t *c, void *buf, size_t len);
ssize_t velox_conn_write(velox_conn_t *c, const void *buf, size_t len);

int velox_conn_want_read(const velox_conn_t *c);
int velox_conn_want_write(const velox_conn_t *c);
int velox_conn_is_tls(const velox_conn_t *c);

#endif /* TLS_H */
