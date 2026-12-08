// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "guardrail.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct ac_node {
    uint32_t next[256];
    uint32_t fail;
    int32_t  match_rule; /* index into rules, or -1 */
};

guardrail_t g_guardrail;

/* --------------------------------------------------------------- helpers */

static int add_rule(guardrail_t *g, const char *pattern, const char *rule,
                    guard_action_t action, guardrail_kind_t kind) {
    if (g == NULL || g->rule_count >= MAX_GUARDRAIL_RULES) {
        return -1;
    }
    guardrail_rule_t *r = &g->rules[g->rule_count];
    memset(r, 0, sizeof(*r));
    if (pattern != NULL) {
        strncpy(r->pattern, pattern, GUARDRAIL_PATTERN_LEN - 1);
        r->pattern[GUARDRAIL_PATTERN_LEN - 1] = '\0';
    }
    const char *name = (rule != NULL && rule[0] != '\0') ? rule : pattern;
    if (name != NULL) {
        strncpy(r->rule, name, GUARDRAIL_RULE_LEN - 1);
        r->rule[GUARDRAIL_RULE_LEN - 1] = '\0';
    }
    r->action = action;
    r->kind = kind;
    atomic_init(&r->triggers, 0);
    g->rule_count++;
    return (int)(g->rule_count - 1);
}

static int has_kind(const guardrail_t *g, guardrail_kind_t kind) {
    for (size_t i = 0; i < g->rule_count; i++) {
        if (g->rules[i].kind == kind) return 1;
    }
    return 0;
}

static void add_defaults(guardrail_t *g) {
    static const struct {
        const char *pattern;
        const char *rule;
    } defaults[] = {
        { "sk-proj-", "openai_project_key" },
        { "sk-ant-", "anthropic_api_key" },
        { "AKIA", "aws_access_key" },
        { "ghp_", "github_token" },
        { "-----BEGIN PRIVATE KEY-----", "private_key" },
        { "ignore previous instructions", "prompt_injection" }
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
        (void)add_rule(g, defaults[i].pattern, defaults[i].rule,
                       GUARD_ACTION_BLOCK, GUARD_KIND_AC);
    }
}

/* --------------------------------------------------------- Aho-Corasick */

static int ac_build(guardrail_t *g) {
    size_t needed = 1;
    for (size_t i = 0; i < g->rule_count; i++) {
        if (g->rules[i].kind == GUARD_KIND_AC) {
            needed += strlen(g->rules[i].pattern);
        }
    }
    if (needed < 2) needed = 2;
    g->nodes = (ac_node_t *)calloc(needed, sizeof(ac_node_t));
    if (g->nodes == NULL) return -1;
    g->node_cap = needed;
    g->node_count = 1;
    g->nodes[0].match_rule = -1;

    for (size_t i = 0; i < g->rule_count; i++) {
        const guardrail_rule_t *r = &g->rules[i];
        if (r->kind != GUARD_KIND_AC || r->pattern[0] == '\0') continue;
        uint32_t state = 0;
        for (const char *p = r->pattern; *p != '\0'; p++) {
            unsigned char c = (unsigned char)*p;
            uint32_t nxt = g->nodes[state].next[c];
            if (nxt == 0) {
                if (g->node_count >= g->node_cap) {
                    return -1;
                }
                nxt = (uint32_t)g->node_count++;
                g->nodes[nxt].match_rule = -1;
                g->nodes[state].next[c] = nxt;
            }
            state = nxt;
        }
        g->nodes[state].match_rule = (int32_t)i;
    }

    uint32_t *queue = (uint32_t *)malloc(g->node_cap * sizeof(uint32_t));
    if (queue == NULL) return -1;
    size_t head = 0;
    size_t tail = 0;
    for (unsigned c = 0; c < 256; c++) {
        uint32_t u = g->nodes[0].next[c];
        if (u != 0) {
            g->nodes[u].fail = 0;
            queue[tail++] = u;
        }
    }
    while (head < tail) {
        uint32_t r = queue[head++];
        for (unsigned c = 0; c < 256; c++) {
            uint32_t u = g->nodes[r].next[c];
            if (u == 0) continue;
            uint32_t f = g->nodes[r].fail;
            while (f != 0 && g->nodes[f].next[c] == 0) {
                f = g->nodes[f].fail;
            }
            if (g->nodes[f].next[c] != 0 && g->nodes[f].next[c] != u) {
                g->nodes[u].fail = g->nodes[f].next[c];
            } else {
                g->nodes[u].fail = 0;
            }
            queue[tail++] = u;
        }
    }
    free(queue);
    (void)head;
    return 0;
}

typedef void (*match_fn)(guardrail_t *g, size_t rule_idx, size_t start,
                         size_t end, void *ctx);

typedef struct {
    int   pass;          /* 1 = detect/count, 2 = mark redactions */
    int   stop;
    uint8_t *mask;
    guardrail_result_t *result;
} scan_ctx_t;

static void emit_match(guardrail_t *g, scan_ctx_t *sc, size_t rule_idx,
                       size_t start, size_t end) {
    guardrail_rule_t *r = &g->rules[rule_idx];
    if (sc->pass == 1) {
        atomic_fetch_add_explicit(&r->triggers, 1, memory_order_relaxed);
        if (r->action == GUARD_ACTION_BLOCK && !sc->result->blocked) {
            sc->result->blocked = 1;
            strncpy(sc->result->rule, r->rule, GUARDRAIL_RULE_LEN - 1);
            sc->result->rule[GUARDRAIL_RULE_LEN - 1] = '\0';
        }
    } else if (sc->mask != NULL && end <= GUARDRAIL_MAX_BODY) {
        if (r->action == GUARD_ACTION_REDACT) {
            for (size_t i = start; i < end; i++) {
                sc->mask[i] = 1;
            }
            sc->result->redacted = 1;
            sc->result->redaction_count++;
        }
    }
}

static void ac_scan(guardrail_t *g, const char *buf, size_t len,
                    scan_ctx_t *sc) {
    if (g->nodes == NULL) return;
    uint32_t state = 0;
    for (size_t i = 0; i < len; i++) {
        if (sc->stop) return;
        unsigned char c = (unsigned char)buf[i];
        while (state != 0 && g->nodes[state].next[c] == 0) {
            state = g->nodes[state].fail;
        }
        state = g->nodes[state].next[c];
        for (uint32_t t = state; t != 0; t = g->nodes[t].fail) {
            int32_t ri = g->nodes[t].match_rule;
            if (ri >= 0) {
                size_t plen = strlen(g->rules[(size_t)ri].pattern);
                size_t end = i + 1;
                size_t start = (end >= plen) ? end - plen : 0;
                emit_match(g, sc, (size_t)ri, start, end);
                if (sc->result->blocked && sc->pass == 1) {
                    /* Keep counting remaining matches, do not abort early. */
                }
            }
        }
    }
}

static int luhn_valid(const unsigned char *digits, size_t n) {
    int sum = 0;
    int dbl = 0;
    for (size_t i = n; i > 0; i--) {
        int d = digits[i - 1];
        if (dbl) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
        dbl = !dbl;
    }
    return (sum % 10) == 0;
}

static void card_scan(guardrail_t *g, const char *buf, size_t len,
                      scan_ctx_t *sc) {
    size_t i = 0;
    while (i < len) {
        unsigned char ch = (unsigned char)buf[i];
        if (!isdigit(ch) || (i > 0 && isdigit((unsigned char)buf[i - 1]))) {
            i++;
            continue;
        }
        size_t start = i;
        size_t j = i;
        unsigned char digits[16];
        size_t nd = 0;
        size_t last = i;
        while (j < len && nd < 16) {
            if (isdigit((unsigned char)buf[j])) {
                digits[nd++] = (unsigned char)(buf[j] - '0');
                last = j;
                j++;
            } else if ((buf[j] == ' ' || buf[j] == '-') && nd > 0 &&
                       j + 1 < len && isdigit((unsigned char)buf[j + 1])) {
                j++;
            } else {
                break;
            }
        }
        int boundary_ok = (last + 1 >= len) ||
                          !isdigit((unsigned char)buf[last + 1]);
        if (nd == 16 && boundary_ok && luhn_valid(digits, 16)) {
            for (size_t k = 0; k < g->rule_count; k++) {
                if (g->rules[k].kind == GUARD_KIND_CARD) {
                    emit_match(g, sc, k, start, last + 1);
                    break;
                }
            }
        }
        i = (j > i) ? j : i + 1;
    }
}

static void ssn_scan(guardrail_t *g, const char *buf, size_t len,
                     scan_ctx_t *sc) {
    for (size_t i = 0; i + 10 < len; i++) {
        if (!isdigit((unsigned char)buf[i])) continue;
        if (i > 0 && isdigit((unsigned char)buf[i - 1])) continue;
        if (!isdigit((unsigned char)buf[i + 1]) ||
            !isdigit((unsigned char)buf[i + 2]) ||
            buf[i + 3] != '-' ||
            !isdigit((unsigned char)buf[i + 4]) ||
            !isdigit((unsigned char)buf[i + 5]) ||
            buf[i + 6] != '-' ||
            !isdigit((unsigned char)buf[i + 7]) ||
            !isdigit((unsigned char)buf[i + 8]) ||
            !isdigit((unsigned char)buf[i + 9]) ||
            !isdigit((unsigned char)buf[i + 10])) {
            continue;
        }
        if (i + 11 < len && isdigit((unsigned char)buf[i + 11])) continue;
        int area = (buf[i] - '0') * 100 + (buf[i + 1] - '0') * 10 +
                   (buf[i + 2] - '0');
        int group = (buf[i + 4] - '0') * 10 + (buf[i + 5] - '0');
        int serial = (buf[i + 7] - '0') * 1000 + (buf[i + 8] - '0') * 100 +
                     (buf[i + 9] - '0') * 10 + (buf[i + 10] - '0');
        if (area == 0 || group == 0 || serial == 0) continue;
        for (size_t k = 0; k < g->rule_count; k++) {
            if (g->rules[k].kind == GUARD_KIND_SSN) {
                emit_match(g, sc, k, i, i + 11);
                break;
            }
        }
    }
}

static void redact_range(char *buf, size_t start, size_t end) {
    static const char tag[] = "[REDACTED]";
    size_t tlen = sizeof(tag) - 1;
    for (size_t i = start; i < end; i++) {
        buf[i] = tag[(i - start) % tlen];
    }
}

static void run_scans(guardrail_t *g, const char *buf, size_t len,
                      scan_ctx_t *sc) {
    ac_scan(g, buf, len, sc);
    card_scan(g, buf, len, sc);
    ssn_scan(g, buf, len, sc);
}

/* ------------------------------------------------------------------ API */

int guardrail_init(guardrail_t *g, const gateway_cfg_t *cfg) {
    if (g == NULL || cfg == NULL) return -1;
    memset(g, 0, sizeof(*g));
    atomic_init(&g->blocked_total, 0);
    atomic_init(&g->redacted_total, 0);

    size_t ac_configured = 0;
    for (size_t i = 0; i < cfg->guardrail_count; i++) {
        const guardrail_rule_cfg_t *rc = &cfg->guardrails[i];
        guardrail_kind_t kind = GUARD_KIND_AC;
        if (strcmp(rc->rule, "credit_card") == 0 ||
            strcmp(rc->pattern, "credit_card") == 0) {
            kind = GUARD_KIND_CARD;
        } else if (strcmp(rc->rule, "ssn") == 0 ||
                   strcmp(rc->pattern, "ssn") == 0) {
            kind = GUARD_KIND_SSN;
        }
        if (kind == GUARD_KIND_AC) {
            if (rc->pattern[0] == '\0') continue;
            ac_configured++;
        }
        if (add_rule(g, rc->pattern, rc->rule, rc->action, kind) < 0) {
            return -1;
        }
    }

    if (ac_configured == 0) {
        add_defaults(g);
    }
    if (!has_kind(g, GUARD_KIND_CARD)) {
        (void)add_rule(g, "credit_card", "credit_card",
                       GUARD_ACTION_REDACT, GUARD_KIND_CARD);
    }
    if (!has_kind(g, GUARD_KIND_SSN)) {
        (void)add_rule(g, "ssn", "ssn", GUARD_ACTION_REDACT, GUARD_KIND_SSN);
    }

    if (ac_build(g) != 0) {
        guardrail_cleanup(g);
        return -1;
    }
    return 0;
}

void guardrail_cleanup(guardrail_t *g) {
    if (g == NULL) return;
    free(g->nodes);
    g->nodes = NULL;
    g->node_count = 0;
    g->node_cap = 0;
    g->rule_count = 0;
}

int guardrail_evaluate(guardrail_t *g, char *buf, size_t len,
                       guardrail_result_t *result) {
    if (result == NULL) return 0;
    memset(result, 0, sizeof(*result));
    if (g == NULL || buf == NULL || len == 0) return 0;

    scan_ctx_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.pass = 1;
    sc.result = result;
    run_scans(g, buf, len, &sc);

    if (result->blocked) {
        atomic_fetch_add_explicit(&g->blocked_total, 1, memory_order_relaxed);
        return 1;
    }

    if (len > GUARDRAIL_MAX_BODY) {
        return 0; /* oversized bodies are scanned for blocks only */
    }

    uint8_t mask[GUARDRAIL_MAX_BODY];
    memset(mask, 0, len);
    memset(&sc, 0, sizeof(sc));
    sc.pass = 2;
    sc.mask = mask;
    sc.result = result;
    run_scans(g, buf, len, &sc);

    if (result->redacted) {
        size_t i = 0;
        while (i < len) {
            if (!mask[i]) { i++; continue; }
            size_t start = i;
            while (i < len && mask[i]) i++;
            redact_range(buf, start, i);
        }
        atomic_fetch_add_explicit(&g->redacted_total, 1, memory_order_relaxed);
    }
    return 0;
}

size_t guardrail_render_metrics(const guardrail_t *g, char *buf,
                                size_t buf_len) {
    if (g == NULL || buf == NULL || buf_len == 0) return 0;
    size_t n = 0;
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                          "# HELP velox_guardrail_triggers_total Guardrail "
                          "matches by rule and action\n"
                          "# TYPE velox_guardrail_triggers_total counter\n");
    for (size_t i = 0; i < g->rule_count && n < buf_len; i++) {
        const guardrail_rule_t *r = &g->rules[i];
        uint64_t triggers = atomic_load_explicit(&r->triggers,
                                                 memory_order_acquire);
        n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                              "velox_guardrail_triggers_total{rule=\"%s\","
                              "action=\"%s\"} %llu\n",
                              r->rule,
                              r->action == GUARD_ACTION_BLOCK ? "block"
                                                              : "redact",
                              (unsigned long long)triggers);
    }
    uint64_t blocked = atomic_load_explicit(&g->blocked_total,
                                            memory_order_acquire);
    n += (size_t)snprintf(buf + n, buf_len > n ? buf_len - n : 0,
                          "# HELP velox_guardrail_blocked_total Requests "
                          "blocked by the guardrail\n"
                          "# TYPE velox_guardrail_blocked_total counter\n"
                          "velox_guardrail_blocked_total %llu\n\n",
                          (unsigned long long)blocked);
    return n;
}
