#include "subsonic_cache.h"
#include "subsonic_api.h"
#include <dirent.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

static void ensure_dir(const char *path)
{
        char tmp[1024];
        g_strlcpy(tmp, path, sizeof(tmp));
        for (char *p = tmp + 1; *p; p++) {
                if (*p == '/') {
                        *p = '\0';
                        g_mkdir_with_parents(tmp, 0755);
                        *p = '/';
                }
        }
        g_mkdir_with_parents(tmp, 0755);
}

bool subsonic_cache_lookup(const SubsonicConfig *cfg, const char *song_id, char *out_path,
                           unsigned long out_len)
{
        // sanitize id -> filename (alnum, dash, underscore)
        char safe[128];
        size_t j = 0;
        for (size_t i = 0; song_id[i] && j + 1 < sizeof(safe); i++) {
                char c = song_id[i];
                if (g_ascii_isalnum(c) || c == '-' || c == '_')
                        safe[j++] = c;
        }
        safe[j] = '\0';
        if (!safe[0])
                return false;

        const char *exts[] = {"opus", "mp3", "flac", "ogg", "m4a", NULL};
        for (int i = 0; exts[i]; i++) {
                char cand[1024];
                snprintf(cand, sizeof(cand), "%s/%s.%s", cfg->cache_dir, safe, exts[i]);
                if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                        // refresh mtime for LRU
                        utime(cand, NULL);
                        g_strlcpy(out_path, cand, out_len);
                        return true;
                }
        }
        return false;
}

int subsonic_cache_store(const SubsonicConfig *cfg, const char *song_id, const char *tmp_path,
                         const char *ext)
{
        char safe[128];
        size_t j = 0;
        for (size_t i = 0; song_id[i] && j + 1 < sizeof(safe); i++) {
                char c = song_id[i];
                if (g_ascii_isalnum(c) || c == '-' || c == '_')
                        safe[j++] = c;
        }
        safe[j] = '\0';
        if (!safe[0])
                return -1;

        ensure_dir(cfg->cache_dir);
        char dest[1024];
        snprintf(dest, sizeof(dest), "%s/%s.%s", cfg->cache_dir, safe, ext);
        if (rename(tmp_path, dest) != 0)
                return -1;
        subsonic_cache_enforce_budget(cfg);
        return 0;
}

static const char *cache_ext(const SubsonicConfig *cfg)
{
        if (g_strcmp0(cfg->format, "mp3") == 0)
                return "mp3";
        if (g_strcmp0(cfg->format, "raw") == 0)
                return "flac";
        return "opus";
}

int subsonic_ensure_cached(const SubsonicConfig *cfg, const char *song_id, char *out,
                           size_t out_len)
{
        if (!cfg || !song_id || !song_id[0] || !out || out_len == 0)
                return -1;
        if (subsonic_cache_lookup(cfg, song_id, out, out_len))
                return 0;
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s/tmp-%s.part", cfg->cache_dir, song_id);
        ensure_dir(cfg->cache_dir);
        if (subsonic_download_track(cfg, song_id, tmp) != 0)
                return -1;
        if (subsonic_cache_store(cfg, song_id, tmp, cache_ext(cfg)) != 0)
                return -1;
        return subsonic_cache_lookup(cfg, song_id, out, out_len) ? 0 : -1;
}

typedef struct {
        char *path;
        time_t mtime;
        off_t size;
} CacheEntry;

static int cmp_mtime(const void *a, const void *b)
{
        const CacheEntry *x = a, *y = b;
        return (x->mtime < y->mtime) ? -1 : (x->mtime > y->mtime);
}

// Remove temporaries left behind by interrupted downloads. Called at startup:
// nothing can be in flight yet, so anything matching is garbage.
void subsonic_cache_purge_temp(const SubsonicConfig *cfg)
{
        DIR *d = opendir(cfg->cache_dir);
        if (!d)
                return;
        struct dirent *de;
        char victim[1024];
        int removed = 0;
        while ((de = readdir(d)) != NULL) {
                bool is_temp = strncmp(de->d_name, "tmp-", 4) == 0 ||
                               strncmp(de->d_name, ".stream-", 8) == 0;
                if (!is_temp)
                        continue;
                snprintf(victim, sizeof(victim), "%s/%s", cfg->cache_dir, de->d_name);
                if (remove(victim) == 0)
                        removed++;
        }
        closedir(d);
        if (removed)
                g_message("subsonic: removed %d abandoned temporary file(s)", removed);
}

// Cache statistics for `kew subsonic cache`.
void subsonic_cache_stats(const SubsonicConfig *cfg, int *files, long long *bytes)
{
        *files = 0;
        *bytes = 0;
        DIR *d = opendir(cfg->cache_dir);
        if (!d)
                return;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.')
                        continue;
                char full[1024];
                snprintf(full, sizeof(full), "%s/%s", cfg->cache_dir, de->d_name);
                struct stat st;
                if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
                        continue;
                (*files)++;
                *bytes += st.st_size;
        }
        closedir(d);
}

void subsonic_cache_enforce_budget(const SubsonicConfig *cfg)
{
        if (cfg->cache_size_mb <= 0)
                return;
        long long budget = (long long)cfg->cache_size_mb * 1024 * 1024;

        DIR *d = opendir(cfg->cache_dir);
        if (!d)
                return;
        CacheEntry *entries = NULL;
        size_t n = 0, cap = 0;
        long long total = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
                // Skip only "." and "..". Dot-prefixed temporaries (.stream-*)
                // used to be skipped here, which made them immortal: not counted
                // toward the budget and never evicted.
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                        continue;
                char full[1024];
                snprintf(full, sizeof(full), "%s/%s", cfg->cache_dir, de->d_name);
                struct stat st;
                if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
                        continue;
                if (n == cap) {
                        cap = cap ? cap * 2 : 64;
                        entries = realloc(entries, cap * sizeof(*entries));
                }
                entries[n].path = strdup(full);
                entries[n].mtime = st.st_mtime;
                entries[n].size = st.st_size;
                total += st.st_size;
                n++;
        }
        closedir(d);

        if (total <= budget) {
                for (size_t i = 0; i < n; i++)
                        free(entries[i].path);
                free(entries);
                return;
        }
        qsort(entries, n, sizeof(*entries), cmp_mtime); // oldest first
        for (size_t i = 0; i < n && total > budget; i++) {
                if (remove(entries[i].path) == 0)
                        total -= entries[i].size;
        }
        for (size_t i = 0; i < n; i++)
                free(entries[i].path);
        free(entries);
}
