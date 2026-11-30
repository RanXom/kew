#include "subsonic_cli.h"
#include "subsonic_api.h"
#include "subsonic_cache.h"
#include "subsonic_config.h"
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(void)
{
        printf("Usage:\n");
        printf("  kew subsonic ping                Check server connection\n");
        printf("  kew subsonic config              Show [subsonic] config (password redacted)\n");
        printf("  kew subsonic artists             List artists\n");
        printf("  kew subsonic albums [artist-id]  List albums (all or by artist)\n");
        printf("  kew subsonic songs <album-id>   List tracks in an album\n");
        printf("  kew subsonic play <song-id>     Download (LRU cache) and play\n");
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

static void print_incomplete(void)
{
        printf("subsonic: incomplete config. Set in %s:\n\n", kewrc_path());
        printf("[subsonic]\nserver=https://music.example.com\nusername=you\n"
               "password=secret\nenabled=true\n");
}

static void print_config(const SubsonicConfig *cfg)
{
        printf("kewrc: %s\n", kewrc_path());
        printf("  enabled      = %s\n", cfg->enabled ? "true" : "false");
        printf("  server       = %s\n", cfg->server[0] ? cfg->server : "(unset)");
        printf("  username     = %s\n", cfg->username[0] ? cfg->username : "(unset)");
        printf("  password     = %s\n", cfg->password[0] ? "(set)" : "(unset)");
        printf("  format       = %s\n", cfg->format);
        printf("  maxBitRate   = %d\n", cfg->max_bitrate);
        printf("  cacheSizeMb  = %d\n", cfg->cache_size_mb);
        printf("  cacheDir     = %s\n", cfg->cache_dir);
}

static const char *ext_for(const SubsonicConfig *cfg)
{
        if (g_strcmp0(cfg->format, "mp3") == 0)
                return "mp3";
        if (g_strcmp0(cfg->format, "raw") == 0)
                return "flac";
        return "opus";
}

// kew subsonic play <id>: ensure cached, rewrite argv to `play <path>`.
static int cmd_play(SubsonicConfig *cfg, int *argc, char *argv[], const char *song_id)
{
        static char cached[1024];
        if (subsonic_cache_lookup(cfg, song_id, cached, sizeof(cached))) {
                printf("subsonic: cache hit %s\n", cached);
        } else {
                char tmp[1024];
                snprintf(tmp, sizeof(tmp), "%s/tmp-%s.part", cfg->cache_dir, song_id);
                // ensure dir exists
                {
                        char dir[1024];
                        snprintf(dir, sizeof(dir), "%s", cfg->cache_dir);
                        char *cmd = g_strdup_printf("mkdir -p '%s'", dir);
                        (void)system(cmd);
                        g_free(cmd);
                }
                printf("subsonic: downloading %s ...\n", song_id);
                fflush(stdout);
                if (subsonic_download_track(cfg, song_id, tmp) != 0) {
                        printf("subsonic: download failed\n");
                        return 1;
                }
                if (subsonic_cache_store(cfg, song_id, tmp, ext_for(cfg)) != 0) {
                        printf("subsonic: cache store failed\n");
                        return 1;
                }
                if (!subsonic_cache_lookup(cfg, song_id, cached, sizeof(cached))) {
                        printf("subsonic: cache lookup failed after store\n");
                        return 1;
                }
                printf("subsonic: cached %s\n", cached);
        }
        // Rewrite argv so normal startup plays the file: kew play <cached>
        argv[1] = (char *)"play";
        argv[2] = cached;
        *argc = 3;
        return -1;
}

int subsonic_cli_main(int *argcp, char *argv[])
{
        int argc = *argcp;
        if (argc < 3 || strcmp(argv[1], "subsonic") != 0)
                return -1;

        const char *cmd = argv[2];
        SubsonicConfig cfg;
        subsonic_config_init_defaults(&cfg);
        subsonic_config_load(&cfg);

        if (strcmp(cmd, "ping") == 0) {
                if (!subsonic_config_is_complete(&cfg)) {
                        print_incomplete();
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
                print_config(&cfg);
                if (!subsonic_config_is_complete(&cfg))
                        printf("\nAdd to %s:\n[subsonic]\nserver=https://music.example.com\n"
                               "username=you\npassword=secret\nenabled=true\n",
                               kewrc_path());
                return 0;
        }

        if (!subsonic_config_is_complete(&cfg)) {
                print_incomplete();
                return 1;
        }

        if (strcmp(cmd, "artists") == 0) {
                char *err = NULL;
                GPtrArray *a = subsonic_get_artists(&cfg, &err);
                if (!a) {
                        printf("subsonic artists: FAILED: %s\n", err ? err : "?");
                        g_free(err);
                        return 1;
                }
                for (guint i = 0; i < a->len; i++) {
                        SubsonicArtist *s = a->pdata[i];
                        printf("%s\t%s\n", s->id, s->name);
                }
                printf("(%u artists)\n", a->len);
                subsonic_free_artists(a);
                return 0;
        }

        if (strcmp(cmd, "albums") == 0) {
                const char *artist = (argc >= 4) ? argv[3] : NULL;
                char *err = NULL;
                GPtrArray *a = subsonic_get_albums(&cfg, artist, &err);
                if (!a) {
                        printf("subsonic albums: FAILED: %s\n", err ? err : "?");
                        g_free(err);
                        return 1;
                }
                for (guint i = 0; i < a->len; i++) {
                        SubsonicAlbum *s = a->pdata[i];
                        printf("%s\t%s\t%s\t%d\n", s->id, s->artist, s->name, s->song_count);
                }
                printf("(%u albums)\n", a->len);
                subsonic_free_albums(a);
                return 0;
        }

        if (strcmp(cmd, "songs") == 0) {
                if (argc < 4) {
                        printf("usage: kew subsonic songs <album-id>\n");
                        return 1;
                }
                char *err = NULL;
                GPtrArray *a = subsonic_get_songs(&cfg, argv[3], &err);
                if (!a) {
                        printf("subsonic songs: FAILED: %s\n", err ? err : "?");
                        g_free(err);
                        return 1;
                }
                for (guint i = 0; i < a->len; i++) {
                        SubsonicSong *s = a->pdata[i];
                        printf("%s\t%02d\t%s\t%s\t%ds\n", s->id, s->track_number, s->title,
                               s->artist, s->duration_secs);
                }
                printf("(%u tracks)\n", a->len);
                subsonic_free_songs(a);
                return 0;
        }

        if (strcmp(cmd, "play") == 0) {
                if (argc < 4) {
                        printf("usage: kew subsonic play <song-id>\n");
                        return 1;
                }
                return cmd_play(&cfg, argcp, argv, argv[3]);
        }

        print_usage();
        return 1;
}
