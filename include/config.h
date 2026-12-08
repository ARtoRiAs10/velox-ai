#ifndef CONFIG_H
#define CONFIG_H

#include "velox.h"

#define MAX_API_KEYS   128
#define MAX_UPSTREAMS  16
#define KEY_LEN        128

typedef struct {
    char     key[KEY_LEN];
    uint64_t rate_per_min;   /* tokens per minute (token bucket refill rate) */
    uint64_t burst;          /* max burst tokens */
} api_key_cfg_t;

typedef struct {
    char     host[256];
    uint16_t port;
    int      use_ssl;        /* reserved: plaintext HTTP only in v1 */
    double   weight;
} upstream_cfg_t;

typedef struct {
    uint16_t listen_port;
    size_t   cache_size;
    api_key_cfg_t keys[MAX_API_KEYS];
    size_t   key_count;
    upstream_cfg_t upstreams[MAX_UPSTREAMS];
    size_t   upstream_count;
} gateway_cfg_t;

/* Parse config file into cfg. Returns 0 on success. */
int config_load(const char *path, gateway_cfg_t *cfg);

/* Apply a freshly loaded config (hot-reload safe). Returns 0 on success. */
int config_apply(gateway_cfg_t *cfg);

gateway_cfg_t *config_get(void);

#endif /* CONFIG_H */
