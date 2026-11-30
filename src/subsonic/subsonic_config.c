#include "subsonic_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void subsonic_config_init_defaults(SubsonicConfig *cfg)
{
        memset(cfg, 0, sizeof(*cfg));
        snprintf(cfg->client_name, sizeof(cfg->client_name), "kew");
        snprintf(cfg->format, sizeof(cfg->format), "opus");
        cfg->max_bitrate = 96;
        cfg->cache_size_mb = 2048;
        cfg->enabled = false;
        const char *home = getenv("HOME");
        if (home)
                snprintf(cfg->cache_dir, sizeof(cfg->cache_dir), "%s/.cache/kew/subsonic", home);
        snprintf(cfg->view, sizeof(cfg->view), "both");
        cfg->stream = false; // experimental: see README note in subsonic_stream.c
}

int subsonic_default_view_mode(void)
{
        SubsonicConfig cfg;
        subsonic_config_init_defaults(&cfg);
        subsonic_config_load(&cfg);
        if (strcasecmp(cfg.view, "subsonic") == 0 || strcasecmp(cfg.view, "remote") == 0)
                return 1;
        if (strcasecmp(cfg.view, "local") == 0)
                return 2;
        return 0;
}

bool subsonic_config_is_complete(const SubsonicConfig *cfg)
{
        return cfg->enabled && cfg->server[0] && cfg->username[0] && cfg->password[0];
}

static void trim(char *s)
{
        while (*s == ' ' || *s == '\t')
                memmove(s, s + 1, strlen(s));
        size_t n = strlen(s);
        while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
                s[--n] = '\0';
}

int subsonic_config_load(SubsonicConfig *cfg)
{
        const char *config_home = getenv("XDG_CONFIG_HOME");
        char path[1024];
        if (config_home && config_home[0])
                snprintf(path, sizeof(path), "%s/kew/kewrc", config_home);
        else {
                const char *home = getenv("HOME");
                if (!home)
                        return -1;
                snprintf(path, sizeof(path), "%s/.config/kew/kewrc", home);
        }
        FILE *f = fopen(path, "r");
        if (!f)
                return -1;
        char line[1024];
        bool in_section = false;
        while (fgets(line, sizeof(line), f)) {
                char *hash = strchr(line, '#');
                if (hash)
                        *hash = '\0';
                // trim leading
                char *s = line;
                while (*s == ' ' || *s == '\t')
                        s++;
                if (*s == '\0' || *s == '\n' || *s == '\r')
                        continue;
                if (*s == '[') {
                        char *end = strchr(s, ']');
                        if (!end)
                                continue;
                        *end = '\0';
                        char name[64];
                        snprintf(name, sizeof(name), "%s", s + 1);
                        trim(name);
                        in_section = (strcasecmp(name, "subsonic") == 0);
                        continue;
                }
                if (!in_section)
                        continue;
                char *eq = strchr(s, '=');
                if (!eq)
                        continue;
                *eq = '\0';
                char *key = s, *val = eq + 1;
                trim(key);
                trim(val);
                // strip surrounding quotes
                size_t vl = strlen(val);
                if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') ||
                                 (val[0] == '\'' && val[vl - 1] == '\''))) {
                        val[vl - 1] = '\0';
                        val++;
                }
                if (strcasecmp(key, "server") == 0)
                        snprintf(cfg->server, sizeof(cfg->server), "%s", val);
                else if (strcasecmp(key, "username") == 0)
                        snprintf(cfg->username, sizeof(cfg->username), "%s", val);
                else if (strcasecmp(key, "password") == 0)
                        snprintf(cfg->password, sizeof(cfg->password), "%s", val);
                else if (strcasecmp(key, "format") == 0)
                        snprintf(cfg->format, sizeof(cfg->format), "%s", val);
                else if (strcasecmp(key, "maxBitRate") == 0 || strcasecmp(key, "maxbitrate") == 0)
                        cfg->max_bitrate = atoi(val);
                else if (strcasecmp(key, "cacheSizeMb") == 0)
                        cfg->cache_size_mb = atoi(val);
                else if (strcasecmp(key, "cacheDir") == 0)
                        snprintf(cfg->cache_dir, sizeof(cfg->cache_dir), "%s", val);
                else if (strcasecmp(key, "stream") == 0)
                        cfg->stream = (strcasecmp(val, "1") == 0 || strcasecmp(val, "true") == 0 ||
                                       strcasecmp(val, "yes") == 0);
                else if (strcasecmp(key, "view") == 0)
                        snprintf(cfg->view, sizeof(cfg->view), "%s", val);
                else if (strcasecmp(key, "enabled") == 0)
                        cfg->enabled = (strcasecmp(val, "1") == 0 || strcasecmp(val, "true") == 0 ||
                                        strcasecmp(val, "yes") == 0);
        }
        fclose(f);
        return 0;
}
