// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "budget.h"

/* Exercise SSE line framing and final-chunk usage extraction on arbitrary
 * bytes, including truncated frames and embedded NULs. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0) return 0;

    const char *buf = (const char *)data;
    size_t line_start = 0;
    for (size_t i = 0; i < size; i++) {
        if (buf[i] == '\n') {
            size_t line_len = i - line_start;
            if (line_len > 0 && buf[line_start] == 'd' && line_len > 5) {
                const char *payload = buf + line_start + 5;
                size_t payload_len = line_len - 5;
                if (payload_len > 0 && payload[0] == ' ') {
                    payload++;
                    payload_len--;
                }
                uint64_t prompt = 0;
                uint64_t completion = 0;
                (void)budget_extract_usage(payload, payload_len,
                                           &prompt, &completion);
            }
            line_start = i + 1;
        }
    }

    uint64_t prompt = 0;
    uint64_t completion = 0;
    (void)budget_extract_usage(buf, size, &prompt, &completion);

    size_t tail = (size > 4096) ? size - 4096 : 0;
    (void)budget_extract_usage(buf + tail, size - tail, &prompt, &completion);
    return 0;
}
