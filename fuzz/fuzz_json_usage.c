// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 Gaurav Kumar
#include <stddef.h>
#include <stdint.h>

#include "budget.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    uint64_t prompt = 0;
    uint64_t completion = 0;
    char model[MODEL_NAME_LEN];
    (void)budget_extract_usage((const char *)data, size, &prompt, &completion);
    (void)budget_extract_model((const char *)data, size, model, sizeof(model));
    return 0;
}
