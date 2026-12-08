// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "config.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void trim(char *s) {
    char *start = s;
    char *end;
    while (isspace((unsigned char)*start)) start++;
    if (*start == 0) {
        *s = '\0';
        return;
    }
    end = start + strlen(start) - 1;
    while (end > start && isspace((unsigned char)*end)) end--;
    end[1] = '\0';
    if (start != s) {
        memmove(s, start, (size_t)(end - start + 2));
    }
}

static int strip_quotes(char *s) {
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        s[len - 1] = '\0';
        memmove(s, s + 1, len - 1);
        s[len - 2] = '\0';
        return 1;
    }
    return 0;
}

static int parse_u16(const char *s, uint16_t *out) {
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0' || v > 65535) {
        return -1;
    }
    *out = (uint16_t)v;
    return 0;
}

static int parse_u64(const char *s, uint64_t *out) {
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s || *end != '\0') {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

static int parse_double(const char *s, double *out) {
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || (*end != '\0' && !isspace((unsigned char)*end))) {
        return -1;
    }
    *out = v;
    return 0;
}

static int parse_action(const char *s, guard_action_t *out) {
    if (strcmp(s, "redact") == 0) {
        *out = GUARD_ACTION_REDACT;
        return 0;
    }
    if (strcmp(s, "block") == 0) {
        *out = GUARD_ACTION_BLOCK;
        return 0;
    }
    return -1;
}

static int parse_bool(const char *s, int *out) {
    if (strcmp(s, "1") == 0 || strcmp(s, "true") == 0 ||
        strcmp(s, "yes") == 0 || strcmp(s, "on") == 0) {
        *out = 1;
        return 0;
    }
    if (strcmp(s, "0") == 0 || strcmp(s, "false") == 0 ||
        strcmp(s, "no") == 0 || strcmp(s, "off") == 0) {
        *out = 0;
        return 0;
    }
    return -1;
}

/* Expand ${ENV_VAR} references without allocating. Missing variables expand
 * to the empty string so secrets never need to live in the config file. */
static int expand_env(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] != '\0'; ) {
        if (in[i] == '$' && in[i + 1] == '{') {
            const char *end = strchr(in + i + 2, '}');
            if (end == NULL) {
                if (o + 1 >= cap) return -1;
                out[o++] = in[i++];
                continue;
            }
            size_t klen = (size_t)(end - (in + i + 2));
            char key[128];
            if (klen < sizeof(key)) {
                memcpy(key, in + i + 2, klen);
                key[klen] = '\0';
                const char *val = getenv(key);
                if (val != NULL) {
                    size_t vlen = strlen(val);
                    if (o + vlen >= cap) return -1;
                    memcpy(out + o, val, vlen);
                    o += vlen;
                }
            }
            i = (size_t)(end - in) + 1;
            continue;
        }
        if (o + 1 >= cap) return -1;
        out[o++] = in[i++];
    }
    out[o] = '\0';
    return 0;
}

static int parse_upstream_url(const char *url, upstream_cfg_t *u) {
    const char *p = url;
    uint16_t default_port = 80;
    if (strncmp(p, "https://", 8) == 0) {
        u->use_ssl = 1;
        default_port = 443;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        u->use_ssl = 0;
        p += 7;
    } else {
        return -1;
    }
    const char *slash = strchr(p, '/');
    const char *host_end = (slash != NULL) ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(host_end - p));
    const char *host_stop = (colon != NULL) ? colon : host_end;
    size_t hlen = (size_t)(host_stop - p);
    if (hlen == 0 || hlen >= sizeof(u->host)) return -1;
    memcpy(u->host, p, hlen);
    u->host[hlen] = '\0';
    if (colon != NULL) {
        size_t plen = (size_t)(host_end - (colon + 1));
        if (plen == 0 || plen >= 16) return -1;
        char portbuf[16];
        memcpy(portbuf, colon + 1, plen);
        portbuf[plen] = '\0';
        uint16_t port = 0;
        if (parse_u16(portbuf, &port) != 0 || port == 0) return -1;
        u->port = port;
    } else {
        u->port = default_port;
    }
    if (slash != NULL) {
        strncpy(u->path_prefix, slash, sizeof(u->path_prefix) - 1);
        u->path_prefix[sizeof(u->path_prefix) - 1] = '\0';
        size_t slen = strlen(u->path_prefix);
        while (slen > 1 && u->path_prefix[slen - 1] == '/') {
            u->path_prefix[--slen] = '\0';
        }
    }
    return 0;
}

static int set_field(gateway_cfg_t *cfg, const char *key, const char *val) {
    if (strcmp(key, "listen_port") == 0) {
        uint16_t p;
        if (parse_u16(val, &p) != 0) return -1;
        cfg->listen_port = p;
        return 0;
    }
    if (strcmp(key, "cache_size") == 0) {
        uint64_t v;
        if (parse_u64(val, &v) != 0 || v == 0) return -1;
        cfg->cache_size = (size_t)v;
        return 0;
    }
    if (strcmp(key, "tls_insecure_skip_verify") == 0) {
        return parse_bool(val, &cfg->tls_insecure_skip_verify);
    }
    return -1; /* unknown top-level field */
}

typedef enum {
    SEC_NONE = 0,
    SEC_API_KEY,
    SEC_UPSTREAM,
    SEC_MODEL,
    SEC_GUARDRAIL
} section_kind_t;

static section_kind_t g_section = SEC_NONE;
static api_key_cfg_t      *g_cur_key = NULL;
static upstream_cfg_t     *g_cur_up = NULL;
static model_cfg_t        *g_cur_model = NULL;
static guardrail_rule_cfg_t *g_cur_rule = NULL;

static void commit_section(gateway_cfg_t *cfg) {
    switch (g_section) {
    case SEC_API_KEY:
        if (g_cur_key != NULL && g_cur_key->key[0] != '\0') {
            cfg->key_count++;
        }
        break;
    case SEC_UPSTREAM:
        if (g_cur_up != NULL && g_cur_up->host[0] != '\0') {
            if (g_cur_up->port == 0) {
                g_cur_up->port = g_cur_up->use_ssl ? 443 : 80;
            }
            cfg->upstream_count++;
        }
        break;
    case SEC_MODEL:
        if (g_cur_model != NULL && g_cur_model->name[0] != '\0') {
            cfg->model_count++;
        }
        break;
    case SEC_GUARDRAIL:
        if (g_cur_rule != NULL && g_cur_rule->pattern[0] != '\0') {
            cfg->guardrail_count++;
        }
        break;
    default:
        break;
    }
    g_section = SEC_NONE;
    g_cur_key = NULL;
    g_cur_up = NULL;
    g_cur_model = NULL;
    g_cur_rule = NULL;
}

static int begin_section(gateway_cfg_t *cfg, section_kind_t kind) {
    commit_section(cfg);
    switch (kind) {
    case SEC_API_KEY:
        if (cfg->key_count >= MAX_API_KEYS) return -1;
        g_cur_key = &cfg->keys[cfg->key_count];
        memset(g_cur_key, 0, sizeof(*g_cur_key));
        break;
    case SEC_UPSTREAM:
        if (cfg->upstream_count >= MAX_UPSTREAMS) return -1;
        g_cur_up = &cfg->upstreams[cfg->upstream_count];
        memset(g_cur_up, 0, sizeof(*g_cur_up));
        g_cur_up->weight = 1.0;
        break;
    case SEC_MODEL:
        if (cfg->model_count >= MAX_MODELS) return -1;
        g_cur_model = &cfg->models[cfg->model_count];
        memset(g_cur_model, 0, sizeof(*g_cur_model));
        break;
    case SEC_GUARDRAIL:
        if (cfg->guardrail_count >= MAX_GUARDRAIL_RULES) return -1;
        g_cur_rule = &cfg->guardrails[cfg->guardrail_count];
        memset(g_cur_rule, 0, sizeof(*g_cur_rule));
        g_cur_rule->action = GUARD_ACTION_BLOCK;
        break;
    default:
        return -1;
    }
    g_section = kind;
    return 0;
}

static int handle_section_field(const char *key, const char *val) {
    if (g_section == SEC_API_KEY && g_cur_key != NULL) {
        if (strcmp(key, "key") == 0) {
            strncpy(g_cur_key->key, val, KEY_LEN - 1);
            g_cur_key->key[KEY_LEN - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "rate_per_min") == 0) {
            return parse_u64(val, &g_cur_key->rate_per_min);
        }
        if (strcmp(key, "burst") == 0) {
            return parse_u64(val, &g_cur_key->burst);
        }
        if (strcmp(key, "budget_micro_usd") == 0) {
            return parse_u64(val, &g_cur_key->budget_micro_usd);
        }
        return -1;
    }
    if (g_section == SEC_UPSTREAM && g_cur_up != NULL) {
        if (strcmp(key, "url") == 0) {
            return parse_upstream_url(val, g_cur_up);
        }
        if (strcmp(key, "host") == 0) {
            if (strncmp(val, "http://", 7) == 0 ||
                strncmp(val, "https://", 8) == 0) {
                return parse_upstream_url(val, g_cur_up);
            }
            strncpy(g_cur_up->host, val, sizeof(g_cur_up->host) - 1);
            g_cur_up->host[sizeof(g_cur_up->host) - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "port") == 0) {
            return parse_u16(val, &g_cur_up->port);
        }
        if (strcmp(key, "use_ssl") == 0) {
            return parse_bool(val, &g_cur_up->use_ssl);
        }
        if (strcmp(key, "weight") == 0) {
            return parse_double(val, &g_cur_up->weight);
        }
        if (strcmp(key, "path_prefix") == 0) {
            strncpy(g_cur_up->path_prefix, val,
                    sizeof(g_cur_up->path_prefix) - 1);
            g_cur_up->path_prefix[sizeof(g_cur_up->path_prefix) - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "authorization") == 0) {
            strncpy(g_cur_up->auth_header, val,
                    sizeof(g_cur_up->auth_header) - 1);
            g_cur_up->auth_header[sizeof(g_cur_up->auth_header) - 1] = '\0';
            return 0;
        }
        return -1;
    }
    if (g_section == SEC_MODEL && g_cur_model != NULL) {
        if (strcmp(key, "name") == 0) {
            strncpy(g_cur_model->name, val, MODEL_NAME_LEN - 1);
            g_cur_model->name[MODEL_NAME_LEN - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "input_cost_per_1m") == 0) {
            return parse_u64(val, &g_cur_model->input_cost_per_1m);
        }
        if (strcmp(key, "output_cost_per_1m") == 0) {
            return parse_u64(val, &g_cur_model->output_cost_per_1m);
        }
        return -1;
    }
    if (g_section == SEC_GUARDRAIL && g_cur_rule != NULL) {
        if (strcmp(key, "pattern") == 0) {
            strncpy(g_cur_rule->pattern, val,
                    GUARDRAIL_PATTERN_LEN - 1);
            g_cur_rule->pattern[GUARDRAIL_PATTERN_LEN - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "rule") == 0) {
            strncpy(g_cur_rule->rule, val, GUARDRAIL_RULE_LEN - 1);
            g_cur_rule->rule[GUARDRAIL_RULE_LEN - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "action") == 0) {
            return parse_action(val, &g_cur_rule->action);
        }
        return -1;
    }
    return -1;
}

int config_load(const char *path, gateway_cfg_t *cfg) {
    if (path == NULL || cfg == NULL) {
        return -1;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->listen_port = 8080;
    cfg->cache_size = CACHE_SIZE_DEFAULT;

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        /* Config file optional: use defaults. */
        return 0;
    }

    char line[1024];
    g_section = SEC_NONE;
    g_cur_key = NULL;
    g_cur_up = NULL;
    g_cur_model = NULL;
    g_cur_rule = NULL;

    while (fgets(line, sizeof(line), f) != NULL) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }

        if (strcmp(line, "[[api_key]]") == 0) {
            if (begin_section(cfg, SEC_API_KEY) != 0) {
                fclose(f);
                return -1;
            }
            continue;
        }
        if (strcmp(line, "[[upstream]]") == 0) {
            if (begin_section(cfg, SEC_UPSTREAM) != 0) {
                fclose(f);
                return -1;
            }
            continue;
        }
        if (strcmp(line, "[[model]]") == 0) {
            if (begin_section(cfg, SEC_MODEL) != 0) {
                fclose(f);
                return -1;
            }
            continue;
        }
        if (strcmp(line, "[[guardrail]]") == 0) {
            if (begin_section(cfg, SEC_GUARDRAIL) != 0) {
                fclose(f);
                return -1;
            }
            continue;
        }

        char *eq = strchr(line, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim(k);
        trim(v);
        strip_quotes(v);
        char expanded[2048];
        if (expand_env(v, expanded, sizeof(expanded)) != 0) {
            fclose(f);
            return -1;
        }
        v = expanded;

        int rc;
        if (g_section != SEC_NONE) {
            rc = handle_section_field(k, v);
        } else {
            rc = set_field(cfg, k, v);
        }
        if (rc != 0) {
            fclose(f);
            return -1;
        }
    }

    commit_section(cfg);
    fclose(f);
    return 0;
}

int config_apply(gateway_cfg_t *cfg) {
    if (cfg == NULL) return -1;
    if (cfg->listen_port == 0) cfg->listen_port = 8080;
    if (cfg->cache_size == 0) cfg->cache_size = CACHE_SIZE_DEFAULT;
    return 0;
}

static gateway_cfg_t g_cfg;
static int g_cfg_loaded = 0;

gateway_cfg_t *config_get(void) {
    if (!g_cfg_loaded) {
        if (config_load(CONF_PATH, &g_cfg) != 0) {
            return NULL;
        }
        config_apply(&g_cfg);
        g_cfg_loaded = 1;
    }
    return &g_cfg;
}
