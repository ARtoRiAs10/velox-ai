// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef GUARDRAIL_H
#define GUARDRAIL_H

#include <stdatomic.h>

#include "config.h"

#define GUARDRAIL_MAX_BODY 8192

typedef enum {
    GUARD_KIND_AC = 0,
    GUARD_KIND_CARD,
    GUARD_KIND_SSN
} guardrail_kind_t;

typedef struct ac_node ac_node_t;

typedef struct {
    char             pattern[GUARDRAIL_PATTERN_LEN];
    char             rule[GUARDRAIL_RULE_LEN];
    guard_action_t   action;
    guardrail_kind_t kind;
    _Atomic uint64_t triggers;
} guardrail_rule_t;

typedef struct {
    ac_node_t       *nodes;
    size_t           node_count;
    size_t           node_cap;
    guardrail_rule_t rules[MAX_GUARDRAIL_RULES];
    size_t           rule_count;
    _Atomic uint64_t blocked_total;
    _Atomic uint64_t redacted_total;
} guardrail_t;

typedef struct {
    int      blocked;
    int      redacted;
    size_t   redaction_count;
    char     rule[GUARDRAIL_RULE_LEN];
} guardrail_result_t;

extern guardrail_t g_guardrail;

int  guardrail_init(guardrail_t *g, const gateway_cfg_t *cfg);
void guardrail_cleanup(guardrail_t *g);

/* Inspect and, for redact rules, overwrite matching bytes in-place. Returns 1
 * when the request is blocked, 0 otherwise. Redaction preserves byte length. */
int guardrail_evaluate(guardrail_t *g, char *buf, size_t len,
                       guardrail_result_t *result);

size_t guardrail_render_metrics(const guardrail_t *g, char *buf,
                                size_t buf_len);

#endif /* GUARDRAIL_H */
