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
        printf("  kew subsonic album <album-id>   Download whole album, play as playlist\n");
        printf("  kew subsonic cover <song-id>    Fetch cover art to cache, print path\n");
        printf("  kew subsonic refresh           Drop cached metadata, refetch next use\n");
        printf("  kew subsonic cache             Show cache usage and budget\n");
        printf("  kew subsonic cache clear       Delete all cached audio/covers\n");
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

#define SUBSONIC_MAX_TRACKS 512
static char album_paths[SUBSONIC_MAX_TRACKS][1024];
static char *album_argv[SUBSONIC_MAX_TRACKS + 3];

static int track_cmp(const void *a, const void *b)
{
        const SubsonicSong *x = *(SubsonicSong *const *)a;
        const SubsonicSong *y = *(SubsonicSong *const *)b;
        return x->track_number - y->track_number;
}

// kew subsonic play <id>: ensure cached, rewrite argv to `play <path>`.
static int cmd_play(SubsonicConfig *cfg, int *argc, char ***argv, const char *song_id)
{
        char **av = *argv;
        static char cached[1024];
        if (subsonic_ensure_cached(cfg, song_id, cached, sizeof(cached)) != 0) {
                printf("subsonic: download failed\n");
                return 1;
        }
        printf("subsonic: cached %s\n", cached);
        // Rewrite argv so normal startup plays the file: kew play <cached>
        av[1] = (char *)"play";
        av[2] = (char *)cached;
        *argc = 3;
        return -1;
}

// kew subsonic album <album-id>: download all tracks, play as playlist.
static int cmd_album(SubsonicConfig *cfg, int *argc, char ***argv, const char *album_id)
{
        char *err = NULL;
        GPtrArray *songs = subsonic_get_songs(cfg, album_id, &err);
        if (!songs) {
                printf("subsonic album: FAILED: %s\n", err ? err : "?");
                g_free(err);
                return 1;
        }
        if (songs->len == 0) {
                printf("subsonic album: no tracks\n");
                subsonic_free_songs(songs);
                return 1;
        }
        if (songs->len > SUBSONIC_MAX_TRACKS) {
                printf("subsonic album: too many tracks (%u, max %d)\n", songs->len,
                       SUBSONIC_MAX_TRACKS);
                subsonic_free_songs(songs);
                return 1;
        }
        g_ptr_array_sort(songs, track_cmp);
        char **av = *argv;
        album_argv[0] = av[0];
        album_argv[1] = (char *)"play";
        unsigned n = 0;
        for (guint i = 0; i < songs->len; i++) {
                SubsonicSong *s = songs->pdata[i];
                printf("[%u/%u] %s ...\n", i + 1, songs->len, s->title);
                fflush(stdout);
                if (subsonic_ensure_cached(cfg, s->id, album_paths[n],
                                           sizeof(album_paths[n])) != 0) {
                        printf("subsonic album: download failed for %s (%s)\n", s->title, s->id);
                        subsonic_free_songs(songs);
                        return 1;
                }
                album_argv[2 + n] = album_paths[n];
                n++;
        }
        album_argv[2 + n] = NULL;
        subsonic_free_songs(songs);
        *argv = album_argv;
        *argc = (int)(2 + n);
        printf("subsonic album: %u tracks cached, playing\n", n);
        return -1;
}

// kew subsonic cover <song-id>: fetch cover art into cache/covers, print path.
static int cmd_cover(SubsonicConfig *cfg, const char *song_id)
{
        char *err = NULL;
        SubsonicSong *s = subsonic_get_song(cfg, song_id, &err);
        if (!s) {
                printf("subsonic cover: FAILED: %s\n", err ? err : "?");
                g_free(err);
                return 1;
        }
        if (!s->cover_id[0]) {
                printf("subsonic cover: no cover art for %s\n", s->title);
                g_free(s);
                return 1;
        }
        char dir[1024], dest[1024];
        snprintf(dir, sizeof(dir), "%s/covers", cfg->cache_dir);
        char *mk = g_strdup_printf("mkdir -p '%s'", dir);
        (void)system(mk);
        g_free(mk);
        char safe[128];
        size_t j = 0;
        for (size_t i = 0; s->cover_id[i] && j + 1 < sizeof(safe); i++) {
                char c = s->cover_id[i];
                if (g_ascii_isalnum(c) || c == '-' || c == '_')
                        safe[j++] = c;
        }
        safe[j] = '\0';
        // Navidrome serves PNG bytes regardless of endpoint; sniff magic.
        char dest_png[1024], dest_jpg[1024];
        snprintf(dest_png, sizeof(dest_png), "%s/%s.png", dir, safe[0] ? safe : "cover");
        snprintf(dest_jpg, sizeof(dest_jpg), "%s/%s.jpg", dir, safe[0] ? safe : "cover");
        if (g_file_test(dest_png, G_FILE_TEST_IS_REGULAR)) {
                printf("%s\n", dest_png);
        } else if (g_file_test(dest_jpg, G_FILE_TEST_IS_REGULAR)) {
                printf("%s\n", dest_jpg);
        } else {
                char tmp[1024];
                snprintf(tmp, sizeof(tmp), "%s/tmp-cover.part", dir);
                if (subsonic_download_cover(cfg, s->cover_id, tmp) != 0) {
                        printf("subsonic cover: download failed\n");
                        g_free(s);
                        return 1;
                }
                FILE *f = fopen(tmp, "rb");
                unsigned char magic[8] = {0};
                if (f) {
                        (void)fread(magic, 1, sizeof(magic), f);
                        fclose(f);
                }
                bool is_png = (memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0);
                snprintf(dest, sizeof(dest), "%s", is_png ? dest_png : dest_jpg);
                if (rename(tmp, dest) != 0) {
                        printf("subsonic cover: store failed\n");
                        g_free(s);
                        return 1;
                }
                printf("%s\n", dest);
        }
        g_free(s);
        return 0;
}

int subsonic_cli_main(int *argcp, char ***argvp)
{
        char **argv = *argvp;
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
                return cmd_play(&cfg, argcp, argvp, argv[3]);
        }

        if (strcmp(cmd, "album") == 0) {
                if (argc < 4) {
                        printf("usage: kew subsonic album <album-id>\n");
                        return 1;
                }
                return cmd_album(&cfg, argcp, argvp, argv[3]);
        }

        if (strcmp(cmd, "cache") == 0) {
                int files = 0;
                long long bytes = 0;
                subsonic_cache_stats(&cfg, &files, &bytes);
                printf("cache dir : %s\n", cfg.cache_dir);
                printf("audio     : %d file(s), %.1f MB\n", files, bytes / (1024.0 * 1024.0));
                printf("budget    : %d MB (LRU, oldest evicted on every new download)\n",
                       cfg.cache_size_mb);
                if (argc >= 4 && strcmp(argv[3], "clear") == 0) {
                        char *rm = g_strdup_printf("rm -rf '%s'/*", cfg.cache_dir);
                        (void)system(rm);
                        g_free(rm);
                        printf("cleared.\n");
                }
                return 0;
        }

        if (strcmp(cmd, "refresh") == 0) {
                subsonic_meta_invalidate(&cfg);
                char *s = subsonic_get_scan_token(&cfg);
                if (s)
                        subsonic_meta_set_stored_scan(&cfg, s);
                printf("subsonic: metadata cache cleared%s\n",
                       s ? " (scan token updated)" : "");
                g_free(s);
                return 0;
        }

        if (strcmp(cmd, "cover") == 0) {
                if (argc < 4) {
                        printf("usage: kew subsonic cover <song-id>\n");
                        return 1;
                }
                return cmd_cover(&cfg, argv[3]);
        }

        print_usage();
        return 1;
}
