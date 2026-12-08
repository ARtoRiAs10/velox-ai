// SPDX-License-Identifier: AGPL-3.0-only OR LicenseRef-VeloxAI-Commercial
// Copyright (c) 2026 Velox-AI Contributors. See LICENSE and COMMERCIAL_LICENSE.md.
#include "config.h"
#include "ratelimit.h"
#include "cache.h"
#include "upstream.h"
#include "worker.h"
#include "slab.h"
#include "metrics.h"
#include "budget.h"
#include "guardrail.h"
#include "tls.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void handle_term(int sig) {
    (void)sig;
    g_running = 0;
    worker_stop();
}

/* Hot-reload state, updated in place from the worker event loop on SIGHUP. */
static const char    *g_conf_path = CONF_PATH;
static gateway_cfg_t *g_cfg = NULL;
static ratelimit_t   *g_rl = NULL;
static cache_t       *g_cache = NULL;
static upstream_pool_t *g_pool = NULL;

static void reload_config(void) {
    gateway_cfg_t new_cfg;
    if (config_load(g_conf_path, &new_cfg) != 0) {
        fprintf(stderr, "reload failed, keeping old config\n");
        return;
    }
    config_apply(&new_cfg);
    if (velox_tls_init(new_cfg.tls_insecure_skip_verify) != 0) {
        fprintf(stderr, "reload: TLS context reinit failed\n");
    }
    ratelimit_reload(g_rl, &new_cfg);
    budget_cleanup(&g_budget);
    if (budget_init(&g_budget, &new_cfg) != 0) {
        fprintf(stderr, "reload: budget reinit failed\n");
    }
    guardrail_cleanup(&g_guardrail);
    if (guardrail_init(&g_guardrail, &new_cfg) != 0) {
        fprintf(stderr, "reload: guardrail reinit failed\n");
    }
    upstream_pool_init(g_pool, &new_cfg);
    if (new_cfg.cache_size != g_cfg->cache_size) {
        size_t old_size = g_cfg->cache_size;
        cache_cleanup(g_cache);
        if (cache_init(g_cache, new_cfg.cache_size) != 0 &&
            cache_init(g_cache, old_size) != 0) {
            fprintf(stderr, "reload: cache reinit failed\n");
        }
    }
    *g_cfg = new_cfg;
    worker_set_reload_cb(reload_config);
    fprintf(stderr, "reloaded config (%zu keys, %zu upstreams)\n",
            new_cfg.key_count, new_cfg.upstream_count);
}

int main(int argc, char **argv) {
    const char *conf_path = CONF_PATH;
    if (argc > 1) conf_path = argv[1];

    gateway_cfg_t cfg;
    if (config_load(conf_path, &cfg) != 0) {
        fprintf(stderr, "failed to load config: %s\n", conf_path);
        return 1;
    }
    config_apply(&cfg);
    metrics_init();
    if (velox_tls_init(cfg.tls_insecure_skip_verify) != 0) {
        fprintf(stderr, "failed to initialize TLS client context\n");
        return 1;
    }

    ratelimit_t rl;
    if (ratelimit_init(&rl, &cfg) != 0) {
        fprintf(stderr, "failed to init rate limiter\n");
        return 1;
    }

    cache_t cache;
    if (cache_init(&cache, cfg.cache_size) != 0) {
        fprintf(stderr, "failed to init cache\n");
        return 1;
    }

    upstream_pool_t pool;
    if (upstream_pool_init(&pool, &cfg) != 0) {
        fprintf(stderr, "failed to init upstream pool\n");
        return 1;
    }

    if (budget_init(&g_budget, &cfg) != 0) {
        fprintf(stderr, "failed to init budget table\n");
        return 1;
    }
    if (guardrail_init(&g_guardrail, &cfg) != 0) {
        fprintf(stderr, "failed to init guardrail\n");
        return 1;
    }

    conn_slab_t slab;
    if (conn_slab_init(&slab, MAX_CONNS) != 0) {
        fprintf(stderr, "failed to init conn slab\n");
        return 1;
    }

    signal(SIGINT, handle_term);
    signal(SIGTERM, handle_term);
    signal(SIGPIPE, SIG_IGN);

    g_conf_path = conf_path;
    g_cfg = &cfg;
    g_rl = &rl;
    g_cache = &cache;
    g_pool = &pool;
    worker_set_reload_cb(reload_config);

    printf("velox-ai listening on port %u (cache=%zu keys=%zu upstreams=%zu)\n",
           cfg.listen_port, cfg.cache_size, cfg.key_count, cfg.upstream_count);
    fflush(stdout);

    /* Primary run loop with hot-reload support. */
    while (g_running) {
        int rc = worker_run(cfg.listen_port, &rl, &cache, &pool, &slab);
        if (rc < 0) {
            fprintf(stderr, "worker failed to start (port %u in use?)\n",
                    cfg.listen_port);
            break;
        }
        if (!g_running) break;
    }

    guardrail_cleanup(&g_guardrail);
    budget_cleanup(&g_budget);
    conn_slab_cleanup(&slab);
    cache_cleanup(&cache);
    velox_tls_shutdown();
    return 0;
}
