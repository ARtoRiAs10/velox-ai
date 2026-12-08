// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "http_parser.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

static int is_hex_digit(char c, int *v) {
    if (c >= '0' && c <= '9') { *v = c - '0'; return 1; }
    if (c >= 'a' && c <= 'f') { *v = c - 'a' + 10; return 1; }
    if (c >= 'A' && c <= 'F') { *v = c - 'A' + 10; return 1; }
    return 0;
}

static int str_ieqn(const char *a, const char *b, size_t n);
static int str_icontains(const char *hay, const char *needle);

static int str_ieqn(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char ca = (char)tolower((unsigned char)a[i]);
        char cb = (char)tolower((unsigned char)b[i]);
        if (ca != cb) return 0;
    }
    return 1;
}

static int str_icontains(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    if (n == 0) return 1;
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, n) == 0) return 1;
    }
    return 0;
}

static int method_id(const char *s, size_t len) {
    if (len == 3 && memcmp(s, "GET", 3) == 0) return 0;
    if (len == 4 && memcmp(s, "POST", 4) == 0) return 1;
    return 2;
}

static void line_clear(http_parser_t *p) {
    p->line_len = 0;
    p->line[0] = '\0';
}

static int line_append(http_parser_t *p, char c) {
    if (p->line_len + 1 >= sizeof(p->line)) {
        p->error_status = HTTP_HEADERS_TOO_LARGE;
        return -1; /* line too long */
    }
    p->line[p->line_len++] = c;
    p->line[p->line_len] = '\0';
    return 0;
}

static int store_header(http_parser_t *p, const char *name, size_t nlen,
                        const char *value, size_t vlen) {
    if (p->header_count >= MAX_HEADERS) {
        return -1;
    }
    size_t nn = (nlen < HEADER_NAME_LEN - 1) ? nlen : HEADER_NAME_LEN - 1;
    size_t vn = (vlen < HEADER_VALUE_LEN - 1) ? vlen : HEADER_VALUE_LEN - 1;
    memcpy(p->header_names[p->header_count], name, nn);
    p->header_names[p->header_count][nn] = '\0';
    memcpy(p->header_values[p->header_count], value, vn);
    p->header_values[p->header_count][vn] = '\0';
    p->header_count++;
    return 0;
}

static int on_headers_complete(http_parser_t *p) {
    if (p->on_header) {
        for (size_t i = 0; i < p->header_count; i++) {
            if (p->on_header(p->ctx, p->header_names[i],
                             strlen(p->header_names[i]),
                             p->header_values[i],
                             strlen(p->header_values[i])) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int finalize(http_parser_t *p) {
    p->state = PS_DONE;
    if (p->on_complete) {
        return p->on_complete(p->ctx, p->status_code);
    }
    return 0;
}

static char *skip_spaces(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static int header_index_of(const http_parser_t *p, const char *name, size_t nlen) {
    for (size_t i = 0; i < p->header_count; i++) {
        if (strlen(p->header_names[i]) == nlen &&
            strncasecmp(p->header_names[i], name, nlen) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int parse_startline_request(http_parser_t *p) {
    char *line = p->line;
    char *method = skip_spaces(line);
    char *uri = strchr(method, ' ');
    if (uri == NULL) return -1;
    *uri = '\0';
    uri = skip_spaces(uri + 1);
    char *proto = strchr(uri, ' ');
    if (proto == NULL) return -1;
    *proto = '\0';
    proto = skip_spaces(proto + 1);

    p->method = method_id(method, strlen(method));
    /* store request path */
    size_t uri_len = strlen(uri);
    if (uri_len >= sizeof(p->path)) uri_len = sizeof(p->path) - 1;
    memcpy(p->path, uri, uri_len);
    p->path[uri_len] = '\0';
    p->path_len = uri_len;

    if (!str_ieqn(proto, "HTTP/", 5)) return -1;
    proto += 5;
    char *dot = strchr(proto, '.');
    if (dot == NULL) return -1;
    *dot = '\0';
    p->http_major = atoi(proto);
    p->http_minor = atoi(dot + 1);
    return 0;
}

static int parse_startline_response(http_parser_t *p) {
    char *line = p->line;
    char *proto = skip_spaces(line);
    if (!str_ieqn(proto, "HTTP/", 5)) return -1;
    proto += 5;
    char *dot = strchr(proto, '.');
    if (dot == NULL) return -1;
    *dot = '\0';
    p->http_major = atoi(proto);
    char *minor = dot + 1;
    char *sp = strchr(minor, ' ');
    if (sp == NULL) return -1;
    *sp = '\0';
    p->http_minor = atoi(minor);
    char *code = skip_spaces(sp + 1);
    p->status_code = atoi(code);
    return 0;
}

void http_parser_init(http_parser_t *p, http_type_t type, void *ctx,
                      http_on_header on_header, http_on_body on_body,
                      http_on_complete on_complete) {
    memset(p, 0, sizeof(*p));
    p->type = type;
    p->ctx = ctx;
    p->on_header = on_header;
    p->on_body = on_body;
    p->on_complete = on_complete;
    p->state = PS_STARTLINE;
    p->error_status = 0;
    p->http_major = 1;
    p->http_minor = 1;
    p->header_count = 0;
    p->chunked = 0;
    p->content_length = 0;
    p->body_read = 0;
    p->close = 0;
    p->chunk_left = 0;
    p->chunk_last = 0;
    line_clear(p);
}

ssize_t http_parser_execute(http_parser_t *p, const char *buf, size_t len) {
    size_t consumed = 0;
    while (consumed < len && p->state != PS_DONE && p->state != PS_ERROR) {
        char c = buf[consumed];

        switch (p->state) {
        case PS_STARTLINE: {
            if (c == '\n') {
                /* process the accumulated line */
                if (p->type == HTTP_REQ) {
                    if (parse_startline_request(p) != 0) {
                        p->state = PS_ERROR;
                        break;
                    }
                } else {
                    p->status_code = 0;
                    if (parse_startline_response(p) != 0) {
                        p->state = PS_ERROR;
                        break;
                    }
                }
                line_clear(p);
                p->state = PS_HEADERS;
            } else if (c != '\r') {
                if (line_append(p, c) != 0) {
                    p->state = PS_ERROR;
                }
            }
            consumed++;
            break;
        }

        case PS_HEADERS: {
            if (c == '\n') {
                if (p->line_len == 0) {
                    /* blank line -> end of headers */
                    if (on_headers_complete(p) != 0) {
                        p->state = PS_ERROR;
                        break;
                    }
                    /* Decide body framing. Reject ambiguous framing rather
                     * than guessing: CL+TE is the classic smuggling shape. */
                    int cl_idx = header_index_of(p, "Content-Length", 14);
                    int te_idx = header_index_of(p, "Transfer-Encoding", 17);
                    p->chunked = 0;
                    p->content_length = 0;
                    if (cl_idx >= 0 && te_idx >= 0) {
                        p->error_status = HTTP_BAD_REQUEST;
                        p->state = PS_ERROR;
                        break;
                    }
                    if (te_idx >= 0) {
                        const char *te = p->header_values[te_idx];
                        if (str_icontains(te, "chunked")) {
                            p->chunked = 1;
                        } else {
                            p->error_status = HTTP_BAD_REQUEST;
                            p->state = PS_ERROR;
                            break;
                        }
                    }
                    if (cl_idx >= 0) {
                        const char *cls = p->header_values[cl_idx];
                        char *endp = NULL;
                        errno = 0;
                        unsigned long long parsed = strtoull(cls, &endp, 10);
                        if (errno != 0 || endp == cls || *endp != '\0' ||
                            parsed > (unsigned long long)SIZE_MAX) {
                            p->error_status = HTTP_BAD_REQUEST;
                            p->state = PS_ERROR;
                            break;
                        }
                        p->content_length = (size_t)parsed;
                    }
                    if (p->content_length == 0 && !p->chunked) {
                        /* no body */
                        p->has_body = 0;
                        finalize(p);
                    } else {
                        p->has_body = 1;
                        if (p->chunked) {
                            p->state = PS_CHUNK_SIZE;
                            line_clear(p);
                        } else {
                            p->state = PS_BODY_LEN;
                            p->body_read = 0;
                        }
                    }
                } else {
                    /* end of a header line: name: value */
                    char *colon = strchr(p->line, ':');
                    if (colon != NULL) {
                        *colon = '\0';
                        char *name = p->line;
                        char *value = skip_spaces(colon + 1);
                        /* trim trailing cr/wsp */
                        size_t nlen = strlen(name);
                        size_t vlen = strlen(value);
                        while (vlen > 0 && (value[vlen-1] == ' ' ||
                                            value[vlen-1] == '\t')) {
                            value[--vlen] = '\0';
                        }
                        store_header(p, name, nlen, value, vlen);
                    }
                    line_clear(p);
                }
            } else if (c != '\r') {
                if (line_append(p, c) != 0) {
                    p->state = PS_ERROR;
                }
            }
            consumed++;
            break;
        }

        case PS_BODY_LEN: {
            size_t take = len - consumed;
            size_t remain = p->content_length - p->body_read;
            if (take > remain) take = remain;
            if (take > 0 && p->on_body) {
                if (p->on_body(p->ctx, buf + consumed, take) != 0) {
                    p->state = PS_ERROR;
                    break;
                }
            }
            p->body_read += take;
            consumed += take;
            if (p->body_read >= p->content_length) {
                finalize(p);
            }
            break;
        }

        case PS_CHUNK_SIZE: {
            if (c == '\n') {
                /* parse hex size */
                size_t sz = 0;
                int ok = 0;
                for (size_t i = 0; i < p->line_len; i++) {
                    int d;
                    if (!is_hex_digit(p->line[i], &d)) { ok = 0; break; }
                    if (sz > (SIZE_MAX - (size_t)d) / 16U) { ok = 0; break; }
                    sz = sz * 16 + (size_t)d;
                    ok = 1;
                }
                if (!ok) {
                    p->error_status = HTTP_BAD_REQUEST;
                    p->state = PS_ERROR;
                    break;
                }
                p->chunk_left = sz;
                line_clear(p);
                if (sz == 0) {
                    p->chunk_last = 1;
                    p->state = PS_CHUNK_TRAILER; /* trailer section */
                } else {
                    p->chunk_last = 0;
                    p->state = PS_CHUNK_DATA;
                }
            } else if (c != '\r') {
                if (line_append(p, c) != 0) {
                    p->state = PS_ERROR;
                }
            }
            consumed++;
            break;
        }

        case PS_CHUNK_DATA: {
            size_t take = len - consumed;
            if (take > p->chunk_left) take = p->chunk_left;
            if (take > 0 && p->on_body) {
                if (p->on_body(p->ctx, buf + consumed, take) != 0) {
                    p->state = PS_ERROR;
                    break;
                }
            }
            p->chunk_left -= take;
            consumed += take;
            if (p->chunk_left == 0) {
                p->state = PS_CHUNK_TRAILER; /* consume CRLF after data */
            }
            break;
        }

        case PS_CHUNK_TRAILER: {
            if (c == '\n') {
                if (!p->chunk_last) {
                    /* CRLF terminating chunk data: next chunk-size line */
                    p->state = PS_CHUNK_SIZE;
                    line_clear(p);
                } else if (p->line_len == 0) {
                    /* blank line ends the trailer section */
                    finalize(p);
                } else {
                    line_clear(p); /* ignore trailer header */
                }
            } else if (c != '\r' && p->chunk_last) {
                if (line_append(p, c) != 0) {
                    p->state = PS_ERROR;
                }
            }
            consumed++;
            break;
        }

        case PS_DONE:
        case PS_ERROR:
            break;
        }
    }
    if (p->state == PS_ERROR && p->error_status == 0) {
        p->error_status = HTTP_BAD_REQUEST;
    }
    return (ssize_t)consumed;
}

int http_parser_has_header(const http_parser_t *p, const char *name) {
    return header_index_of(p, name, strlen(name)) >= 0;
}

size_t http_parser_get_header(const http_parser_t *p, const char *name,
                              char *out, size_t out_len) {
    int idx = header_index_of(p, name, strlen(name));
    if (idx < 0 || out_len == 0) return 0;
    const char *v = p->header_values[idx];
    size_t vlen = strlen(v);
    size_t copy = (vlen < out_len - 1) ? vlen : out_len - 1;
    memcpy(out, v, copy);
    out[copy] = '\0';
    return vlen;
}

size_t http_build_response(char *out, size_t out_len, int status_code,
                           const char *content_type, size_t content_len,
                           int close) {
    const char *reason;
    switch (status_code) {
    case HTTP_OK: reason = "OK"; break;
    case HTTP_TOO_MANY: reason = "Too Many Requests"; break;
    case HTTP_SERVICE_UNAV: reason = "Service Unavailable"; break;
    case HTTP_BAD_GATEWAY: reason = "Bad Gateway"; break;
    default: reason = "Unknown"; break;
    }
    size_t n = 0;
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "HTTP/1.1 %d %s\r\n", status_code, reason);
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Connection: %s\r\n", close ? "close" : "keep-alive");
    if (content_type) {
        n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                      "Content-Type: %s\r\n", content_type);
    }
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Content-Length: %zu\r\n\r\n", content_len);
    return n;
}

size_t http_build_429(char *out, size_t out_len, uint64_t retry_after_sec) {
    const char *body = "{\"error\":\"rate limit exceeded\"}";
    size_t blen = strlen(body);
    size_t n = 0;
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "HTTP/1.1 429 Too Many Requests\r\n");
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Connection: close\r\n");
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Content-Type: application/json\r\n");
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Retry-After: %llu\r\n",
                  (unsigned long long)retry_after_sec);
    n += (size_t)snprintf(out + n, out_len > n ? out_len - n : 0,
                  "Content-Length: %zu\r\n\r\n%s", blen, body);
    return n;
}
