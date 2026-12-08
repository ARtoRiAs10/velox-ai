// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "tls.h"

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

#ifdef VELOX_USE_TLS
#include <openssl/err.h>
#include <openssl/ssl.h>

static SSL_CTX *g_ssl_ctx = NULL;
static int g_insecure_skip_verify = 0;

int velox_tls_available(void) {
    return 1;
}

int velox_tls_init(int insecure_skip_verify) {
    if (g_ssl_ctx != NULL) {
        g_insecure_skip_verify = insecure_skip_verify;
        SSL_CTX_set_verify(g_ssl_ctx,
                           insecure_skip_verify ? SSL_VERIFY_NONE
                                                : SSL_VERIFY_PEER,
                           NULL);
        return 0;
    }
    if (OPENSSL_init_ssl(0, NULL) != 1) {
        return -1;
    }
    g_ssl_ctx = SSL_CTX_new(TLS_client_method());
    if (g_ssl_ctx == NULL) {
        return -1;
    }
    if (SSL_CTX_set_min_proto_version(g_ssl_ctx, TLS1_2_VERSION) != 1) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = NULL;
        return -1;
    }
    g_insecure_skip_verify = insecure_skip_verify;
    SSL_CTX_set_verify(g_ssl_ctx,
                       insecure_skip_verify ? SSL_VERIFY_NONE
                                            : SSL_VERIFY_PEER,
                       NULL);
    if (!insecure_skip_verify) {
        if (SSL_CTX_set_default_verify_paths(g_ssl_ctx) != 1) {
            SSL_CTX_free(g_ssl_ctx);
            g_ssl_ctx = NULL;
            return -1;
        }
    }
    SSL_CTX_set_mode(g_ssl_ctx, SSL_MODE_ENABLE_PARTIAL_WRITE |
                                SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    SSL_CTX_set_session_cache_mode(g_ssl_ctx, SSL_SESS_CACHE_CLIENT);
    return 0;
}

void velox_tls_shutdown(void) {
    if (g_ssl_ctx != NULL) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = NULL;
    }
    ERR_clear_error();
}

static int ssl_retry_error(SSL *ssl, int rc, velox_conn_t *c) {
    int err = SSL_get_error(ssl, rc);
    switch (err) {
    case SSL_ERROR_WANT_READ:
        c->want_read = 1;
        c->want_write = 0;
        errno = EAGAIN;
        return 0;
    case SSL_ERROR_WANT_WRITE:
        c->want_write = 1;
        c->want_read = 0;
        errno = EAGAIN;
        return 0;
    case SSL_ERROR_ZERO_RETURN:
        errno = 0;
        return 1; /* clean TLS shutdown -> EOF */
    case SSL_ERROR_SYSCALL:
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            errno = EAGAIN;
            return 0;
        }
        return -1;
    default:
        errno = EIO;
        ERR_clear_error();
        return -1;
    }
}

int velox_conn_init(velox_conn_t *c, velox_fd_t fd, int use_tls,
                    const char *hostname) {
    if (c == NULL) return -1;
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->use_tls = use_tls;
    if (!use_tls) return 0;
    if (g_ssl_ctx == NULL) {
        errno = EINVAL;
        return -1;
    }
    SSL *ssl = SSL_new(g_ssl_ctx);
    if (ssl == NULL) {
        errno = ENOMEM;
        return -1;
    }
    if (SSL_set_fd(ssl, fd) != 1) {
        SSL_free(ssl);
        errno = EINVAL;
        return -1;
    }
    if (hostname != NULL && hostname[0] != '\0') {
        if (SSL_set_tlsext_host_name(ssl, hostname) != 1) {
            SSL_free(ssl);
            errno = EINVAL;
            return -1;
        }
        if (!g_insecure_skip_verify && SSL_set1_host(ssl, hostname) != 1) {
            SSL_free(ssl);
            errno = EINVAL;
            return -1;
        }
    }
    if (g_insecure_skip_verify) {
        SSL_set_verify(ssl, SSL_VERIFY_NONE, NULL);
    }
    SSL_set_connect_state(ssl);
    c->ssl = ssl;
    return 0;
}

void velox_conn_cleanup(velox_conn_t *c) {
    if (c == NULL) return;
    if (c->ssl != NULL) {
        SSL *ssl = (SSL *)c->ssl;
        if (c->fd >= 0) {
            (void)SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        c->ssl = NULL;
    }
    c->fd = -1;
    c->use_tls = 0;
    c->want_read = 0;
    c->want_write = 0;
}

int velox_conn_handshake(velox_conn_t *c) {
    if (c == NULL) return -1;
    if (!c->use_tls || c->ssl == NULL) return 1;
    c->want_read = 0;
    c->want_write = 0;
    int rc = SSL_connect((SSL *)c->ssl);
    if (rc == 1) return 1;
    if (ssl_retry_error((SSL *)c->ssl, rc, c) == 0) return 0;
    return -1;
}

ssize_t velox_conn_read(velox_conn_t *c, void *buf, size_t len) {
    if (c == NULL || buf == NULL) {
        errno = EINVAL;
        return -1;
    }
    c->want_read = 0;
    c->want_write = 0;
    if (!c->use_tls || c->ssl == NULL) {
        return read(c->fd, buf, len);
    }
    int rc = SSL_read((SSL *)c->ssl, buf, (int)(len > INT_MAX ? INT_MAX : len));
    if (rc > 0) return (ssize_t)rc;
    int r = ssl_retry_error((SSL *)c->ssl, rc, c);
    if (r == 1) return 0;
    return -1;
}

ssize_t velox_conn_write(velox_conn_t *c, const void *buf, size_t len) {
    if (c == NULL || buf == NULL) {
        errno = EINVAL;
        return -1;
    }
    c->want_read = 0;
    c->want_write = 0;
    if (!c->use_tls || c->ssl == NULL) {
        return write(c->fd, buf, len);
    }
    int rc = SSL_write((SSL *)c->ssl, buf,
                       (int)(len > INT_MAX ? INT_MAX : len));
    if (rc > 0) return (ssize_t)rc;
    int r = ssl_retry_error((SSL *)c->ssl, rc, c);
    if (r == 1) {
        errno = EPIPE;
        return -1;
    }
    return -1;
}

int velox_conn_want_read(const velox_conn_t *c) {
    return c != NULL && c->want_read;
}

int velox_conn_want_write(const velox_conn_t *c) {
    return c != NULL && c->want_write;
}

int velox_conn_is_tls(const velox_conn_t *c) {
    return c != NULL && c->use_tls;
}

#else /* !VELOX_USE_TLS */

int velox_tls_available(void) {
    return 0;
}

int velox_tls_init(int insecure_skip_verify) {
    (void)insecure_skip_verify;
    return 0;
}

void velox_tls_shutdown(void) {
}

int velox_conn_init(velox_conn_t *c, velox_fd_t fd, int use_tls,
                    const char *hostname) {
    (void)hostname;
    if (c == NULL) return -1;
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    if (use_tls) {
        errno = EPROTONOSUPPORT;
        return -1;
    }
    return 0;
}

void velox_conn_cleanup(velox_conn_t *c) {
    if (c == NULL) return;
    c->fd = -1;
    c->use_tls = 0;
    c->want_read = 0;
    c->want_write = 0;
}

int velox_conn_handshake(velox_conn_t *c) {
    (void)c;
    return 1;
}

ssize_t velox_conn_read(velox_conn_t *c, void *buf, size_t len) {
    return read(c->fd, buf, len);
}

ssize_t velox_conn_write(velox_conn_t *c, const void *buf, size_t len) {
    return write(c->fd, buf, len);
}

int velox_conn_want_read(const velox_conn_t *c) {
    (void)c;
    return 0;
}

int velox_conn_want_write(const velox_conn_t *c) {
    (void)c;
    return 0;
}

int velox_conn_is_tls(const velox_conn_t *c) {
    (void)c;
    return 0;
}

#endif /* VELOX_USE_TLS */
