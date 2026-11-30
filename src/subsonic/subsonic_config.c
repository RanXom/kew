#include "subsonic_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
}

bool subsonic_config_is_complete(const SubsonicConfig *cfg)
{
        return cfg->enabled && cfg->server[0] && cfg->username[0] && cfg->password[0];
}
