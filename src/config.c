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
    return -1; /* unknown top-level field */
}

static int in_api_key = 0;
static int in_upstream = 0;

/* These are module-scoped so the section handlers can fill the active slot. */
static api_key_cfg_t *cur_key = NULL;
static upstream_cfg_t *cur_up = NULL;

static int handle_section_field(gateway_cfg_t *cfg, const char *key,
                                const char *val) {
    (void)cfg;
    if (in_api_key && cur_key) {
        if (strcmp(key, "key") == 0) {
            strip_quotes((char *)val);
            strncpy(cur_key->key, val, KEY_LEN - 1);
            cur_key->key[KEY_LEN - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "rate_per_min") == 0) {
            return parse_u64(val, &cur_key->rate_per_min);
        }
        if (strcmp(key, "burst") == 0) {
            return parse_u64(val, &cur_key->burst);
        }
        return -1;
    }
    if (in_upstream && cur_up) {
        if (strcmp(key, "host") == 0) {
            strip_quotes((char *)val);
            strncpy(cur_up->host, val, sizeof(cur_up->host) - 1);
            cur_up->host[sizeof(cur_up->host) - 1] = '\0';
            return 0;
        }
        if (strcmp(key, "port") == 0) {
            return parse_u16(val, &cur_up->port);
        }
        if (strcmp(key, "use_ssl") == 0) {
            cur_up->use_ssl = (strcmp(val, "1") == 0 ||
                               strcmp(val, "true") == 0 ||
                               strcmp(val, "yes") == 0);
            return 0;
        }
        if (strcmp(key, "weight") == 0) {
            return parse_double(val, &cur_up->weight);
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
    in_api_key = 0;
    in_upstream = 0;
    cur_key = NULL;
    cur_up = NULL;

    while (fgets(line, sizeof(line), f) != NULL) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }

        if (strcmp(line, "[[api_key]]") == 0) {
            /* commit previous upstream entry */
            if (in_upstream && cur_up && cur_up->host[0] != '\0' &&
                cur_up->port > 0) {
                cfg->upstream_count++;
            }
            /* commit previous api_key entry */
            if (in_api_key && cur_key && cur_key->key[0] != '\0') {
                cfg->key_count++;
            }
            if (cfg->key_count >= MAX_API_KEYS) {
                fclose(f);
                return -1;
            }
            in_api_key = 1;
            in_upstream = 0;
            cur_key = &cfg->keys[cfg->key_count];
            cur_key->rate_per_min = 0;
            cur_key->burst = 0;
            cur_key->key[0] = '\0';
            continue;
        }
        if (strcmp(line, "[[upstream]]") == 0) {
            /* commit previous api_key entry */
            if (in_api_key && cur_key && cur_key->key[0] != '\0') {
                cfg->key_count++;
            }
            /* commit previous upstream entry */
            if (in_upstream && cur_up && cur_up->host[0] != '\0' &&
                cur_up->port > 0) {
                cfg->upstream_count++;
            }
            if (cfg->upstream_count >= MAX_UPSTREAMS) {
                fclose(f);
                return -1;
            }
            in_api_key = 0;
            in_upstream = 1;
            cur_up = &cfg->upstreams[cfg->upstream_count];
            cur_up->port = 0;
            cur_up->use_ssl = 0;
            cur_up->weight = 1.0;
            cur_up->host[0] = '\0';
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

        if (in_api_key || in_upstream) {
            if (handle_section_field(cfg, k, v) != 0) {
                fclose(f);
                return -1;
            }
        } else {
            if (set_field(cfg, k, v) != 0) {
                fclose(f);
                return -1;
            }
        }
    }

    /* commit final entry */
    if (in_api_key && cur_key && cur_key->key[0] != '\0') {
        cfg->key_count++;
    }
    if (in_upstream && cur_up && cur_up->host[0] != '\0' &&
        cur_up->port > 0) {
        cfg->upstream_count++;
    }

    fclose(f);
    return 0;
}

int config_apply(gateway_cfg_t *cfg) {
    if (cfg == NULL) return -1;
    if (cfg->listen_port == 0) cfg->listen_port = 8080;
    if (cfg->cache_size == 0) cfg->cache_size = CACHE_SIZE_DEFAULT;
    if (cfg->upstream_count == 0) cfg->upstream_count = 0;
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
