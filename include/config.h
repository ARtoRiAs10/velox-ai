// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#ifndef CONFIG_H
#define CONFIG_H

#include "velox.h"

#define MAX_API_KEYS        128
#define MAX_UPSTREAMS       16
#define MAX_MODELS          64
#define MAX_GUARDRAIL_RULES 64
#define KEY_LEN             128
#define MODEL_NAME_LEN      96
#define GUARDRAIL_PATTERN_LEN 160
#define GUARDRAIL_RULE_LEN  64

typedef struct {
    char     key[KEY_LEN];
    uint64_t rate_per_min;   /* tokens per minute (token bucket refill rate) */
    uint64_t burst;          /* max burst tokens */
    uint64_t budget_micro_usd; /* per-key daily cap; 0 = unlimited */
} api_key_cfg_t;

typedef struct {
    char     host[256];
    uint16_t port;
    int      use_ssl;         /* connect with upstream TLS */
    double   weight;
    char     path_prefix[256]; /* e.g. /api/v1 for OpenRouter */
    char     auth_header[512]; /* optional pre-rendered Authorization value */
} upstream_cfg_t;

/* Per-model token pricing, expressed in micro-dollars per 1M tokens. */
typedef struct {
    char     name[MODEL_NAME_LEN];
    uint64_t input_cost_per_1m;
    uint64_t output_cost_per_1m;
} model_cfg_t;

typedef enum {
    GUARD_ACTION_BLOCK = 0,
    GUARD_ACTION_REDACT = 1
} guard_action_t;

typedef struct {
    char          pattern[GUARDRAIL_PATTERN_LEN];
    char          rule[GUARDRAIL_RULE_LEN];
    guard_action_t action;
} guardrail_rule_cfg_t;

typedef struct {
    uint16_t listen_port;
    size_t   cache_size;
    api_key_cfg_t keys[MAX_API_KEYS];
    size_t   key_count;
    upstream_cfg_t upstreams[MAX_UPSTREAMS];
    size_t   upstream_count;
    int      tls_insecure_skip_verify;
    model_cfg_t models[MAX_MODELS];
    size_t   model_count;
    guardrail_rule_cfg_t guardrails[MAX_GUARDRAIL_RULES];
    size_t   guardrail_count;
} gateway_cfg_t;

/* Parse config file into cfg. Returns 0 on success. */
int config_load(const char *path, gateway_cfg_t *cfg);

/* Apply a freshly loaded config (hot-reload safe). Returns 0 on success. */
int config_apply(gateway_cfg_t *cfg);

gateway_cfg_t *config_get(void);

#endif /* CONFIG_H */
