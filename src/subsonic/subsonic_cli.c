#include "subsonic_cli.h"
#include "subsonic_api.h"
#include "subsonic_config.h"
#include <glib.h>
#include <stdio.h>
#include <string.h>

static void print_usage(void)
{
        printf("Usage:\n");
        printf("  kew subsonic ping     Check server connection (kewrc [subsonic])\n");
        printf("  kew subsonic config   Show current [subsonic] config (password redacted)\n");
}

static void print_config(const SubsonicConfig *cfg, const char *path)
{
        printf("kewrc: %s\n", path ? path : "(unknown)");
        printf("  enabled      = %s\n", cfg->enabled ? "true" : "false");
        printf("  server       = %s\n", cfg->server[0] ? cfg->server : "(unset)");
        printf("  username     = %s\n", cfg->username[0] ? cfg->username : "(unset)");
        printf("  password     = %s\n", cfg->password[0] ? "(set)" : "(unset)");
        printf("  format       = %s\n", cfg->format);
        printf("  maxBitRate   = %d\n", cfg->max_bitrate);
        printf("  cacheSizeMb  = %d\n", cfg->cache_size_mb);
        printf("  cacheDir     = %s\n", cfg->cache_dir);
}

static const char *kewrc_path(void)
{
        static char path[1024];
        const char *xh = getenv("XDG_CONFIG_HOME");
        if (xh && xh[0])
                snprintf(path, sizeof(path), "%s/kew/kewrc", xh);
        else
                snprintf(path, sizeof(path), "%s/.config/kew/kewrc", getenv("HOME") ? getenv("HOME") : "");
        return path;
}

int subsonic_cli_main(int argc, char *argv[])
{
        if (argc < 3 || strcmp(argv[1], "subsonic") != 0)
                return -1;

        const char *cmd = (argc >= 3) ? argv[2] : "";
        SubsonicConfig cfg;
        subsonic_config_init_defaults(&cfg);
        subsonic_config_load(&cfg);

        if (strcmp(cmd, "ping") == 0) {
                if (!subsonic_config_is_complete(&cfg)) {
                        printf("subsonic: incomplete config. Set in %s:\n\n", kewrc_path());
                        printf("[subsonic]\nserver=https://music.example.com\nusername=you\n"
                               "password=secret\nenabled=true\n");
                        return 1;
                }
                char *err = NULL;
                int rc = subsonic_ping(&cfg, &err);
                if (rc == 0) {
                        printf("subsonic: OK (%s as %s)\n", cfg.server, cfg.username);
                        return 0;
                }
                printf("subsonic: FAILED (%s as %s): %s\n", cfg.server, cfg.username,
                       err ? err : "unknown error");
                g_free(err);
                return 1;
        }

        if (strcmp(cmd, "config") == 0) {
                print_config(&cfg, kewrc_path());
                if (!subsonic_config_is_complete(&cfg)) {
                        printf("\nAdd to %s:\n[subsonic]\nserver=https://music.example.com\n"
                               "username=you\npassword=secret\nenabled=true\n",
                               kewrc_path());
                }
                return 0;
        }

        print_usage();
        return 1;
}
