// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "http_parser.h"

static int on_header(void *ctx, const char *name, size_t nlen,
                     const char *value, size_t vlen) {
    (void)ctx; (void)name; (void)nlen; (void)value; (void)vlen;
    return 0;
}

static int on_body(void *ctx, const char *data, size_t len) {
    (void)ctx; (void)data; (void)len;
    return 0;
}

static int on_complete(void *ctx, int status) {
    (void)ctx; (void)status;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) return 0;
    http_parser_t parser;
    http_type_t type = (data[0] & 1U) ? HTTP_REQ : HTTP_RESP;
    http_parser_init(&parser, type, NULL, on_header, on_body, on_complete);

    size_t off = 1;
    size_t step = 1 + (size_t)(data[0] % 17U);
    while (off < size && !http_parser_is_done(&parser) &&
           !http_parser_is_error(&parser)) {
        size_t take = (size - off < step) ? size - off : step;
        ssize_t n = http_parser_execute(&parser, (const char *)data + off,
                                        take);
        if (n <= 0) break;
        off += (size_t)n;
    }

    if (http_parser_is_error(&parser)) {
        (void)http_parser_has_header(&parser, "Content-Length");
        char out[32];
        (void)http_parser_get_header(&parser, "Transfer-Encoding", out,
                                     sizeof(out));
    }
    return 0;
}
