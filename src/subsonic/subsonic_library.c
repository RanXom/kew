#include "subsonic_library.h"
#include "subsonic_api.h"
#include "subsonic_cache.h"
#include "subsonic_stream.h"
#include "subsonic_config.h"
#include "../data/directorytree.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SUBSONIC_ROOT_PATH "subsonic://"
#define SUBSONIC_ARTISTS_PREFIX "subsonic://artists/"
#define SUBSONIC_ALBUMS_PREFIX "subsonic://albums/"
#define SUBSONIC_SONGS_PREFIX "subsonic://songs/"

static SubsonicConfig g_cfg;
static bool g_cfg_loaded = false;
// song id -> duration in seconds, captured when the tree is built. Used to
// estimate download size (the stream endpoint sends no Content-Length).
static GHashTable *g_durations = NULL;

int subsonic_song_duration(const char *id)
{
        if (!g_durations || !id)
                return 0;
        return GPOINTER_TO_INT(g_hash_table_lookup(g_durations, id));
}
static int g_virtual_id = -1;

static void ensure_cfg(void)
{
        if (!g_cfg_loaded) {
                subsonic_config_init_defaults(&g_cfg);
                subsonic_config_load(&g_cfg);
                g_cfg_loaded = true;
        }
}

bool subsonic_library_enabled(void)
{
        ensure_cfg();
        return subsonic_config_is_complete(&g_cfg);
}

bool subsonic_is_virtual(const struct FileSystemEntry *e)
{
        return e && e->full_path &&
               strncmp(e->full_path, SUBSONIC_ROOT_PATH, sizeof(SUBSONIC_ROOT_PATH) - 1) == 0;
}

bool subsonic_is_root(const struct FileSystemEntry *e)
{
        return e && e->full_path && strcmp(e->full_path, SUBSONIC_ROOT_PATH) == 0;
}

bool subsonic_is_unloaded_dir(const struct FileSystemEntry *e)
{
        if (!e || !e->is_directory || e->children)
                return false;
        if (!subsonic_is_virtual(e))
                return false;
        // The root itself is always built eagerly; only artist/album dirs lazy-load.
        return strncmp(e->full_path, SUBSONIC_ARTISTS_PREFIX, sizeof(SUBSONIC_ARTISTS_PREFIX) - 1) == 0 ||
               strncmp(e->full_path, SUBSONIC_ALBUMS_PREFIX, sizeof(SUBSONIC_ALBUMS_PREFIX) - 1) == 0;
}

static FileSystemEntry *new_entry(const char *name, int is_dir, FileSystemEntry *parent)
{
        FileSystemEntry *e = calloc(1, sizeof(*e));
        if (!e)
                return NULL;
        e->name = strdup(name);
        if (!e->name) {
                free(e);
                return NULL;
        }
        e->is_directory = is_dir;
        e->is_enqueued = 0;
        e->mtime = 0;
        e->parent = parent;
        e->children = NULL;
        e->next = NULL;
        e->lastChild = NULL;
        e->track_number = 0;
        e->disc_number = 0;
        e->id = g_virtual_id--;
        e->parent_id = parent ? parent->id : -1;
        e->full_path = NULL;
        return e;
}

static void set_path(FileSystemEntry *e, const char *path)
{
        free(e->full_path);
        e->full_path = strdup(path);
}

// A terminal can only place one codepoint per cell, so Arabic (or any RTL /
// shaping script) renders as disconnected glyph boxes — and terminals without
// Arabic fallback fonts drop them entirely, leaving blank brackets. Titles like
// "Al-Faatiha (سُورَةُ ٱلۡفَاتِحَةِ)" are therefore reduced to the Latin part:
// drop any parenthesised group that contains no Latin/digit content.
static void strip_nonlatin_parens(char *s)
{
        char *p = s;
        while ((p = strchr(p, '(')) != NULL) {
                char *close = strchr(p, ')');
                if (!close)
                        break;
                bool has_latin = false;
                for (char *q = p + 1; q < close; q++) {
                        unsigned char c = (unsigned char)*q;
                        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9')) {
                                has_latin = true;
                                break;
                        }
                }
                if (has_latin) { // keep e.g. "(Live)", "(Part 2)"
                        p = close + 1;
                        continue;
                }
                // Drop the group plus any space padding before it.
                char *end = close + 1;
                char *cut = p;
                while (cut > s && cut[-1] == ' ')
                        cut--;
                memmove(cut, end, strlen(end) + 1);
                p = cut;
        }
}

// Sanitize a display name: no '/' (tree separator), no newlines.
static void sanitize(char *dst, size_t n, const char *src)
{
        size_t j = 0;
        for (size_t i = 0; src[i] && j + 1 < n; i++) {
                char c = src[i];
                if (c == '/')
                        c = '-';
                if (c == '\n' || c == '\r')
                        c = ' ';
                dst[j++] = c;
        }
        dst[j] = '\0';
}

static const char *audio_ext(void)
{
        ensure_cfg();
        if (g_strcmp0(g_cfg.format, "mp3") == 0)
                return "mp3";
        if (g_strcmp0(g_cfg.format, "raw") == 0)
                return "flac";
        return "opus";
}

// Runs once per process: compares the server's scan counter with the one
// stored alongside the metadata cache. A change means the library moved on,
// so the cached browse responses are dropped and levels refetch on demand.
// Deliberately off the main thread: it costs one HTTP round trip.
static void *validate_cache_thread(void *arg)
{
        (void)arg;
        char *server = subsonic_get_scan_token(&g_cfg);
        if (!server)
                return NULL;
        char *stored = subsonic_meta_get_stored_scan(&g_cfg);
        if (stored && g_strcmp0(server, stored) != 0)
                subsonic_meta_invalidate(&g_cfg); // stale: levels refetch lazily
        subsonic_meta_set_stored_scan(&g_cfg, server);
        g_free(stored);
        g_free(server);
        return NULL;
}

static void start_cache_validation(void)
{
        static bool started = false;
        if (started)
                return;
        started = true;
        pthread_t t;
        if (pthread_create(&t, NULL, validate_cache_thread, NULL) == 0)
                pthread_detach(t);
}

struct FileSystemEntry *subsonic_build_tree(void)
{
        ensure_cfg();
        if (!subsonic_config_is_complete(&g_cfg))
                return NULL;
        subsonic_cache_purge_temp(&g_cfg); // abandoned .part/.stream files
        start_cache_validation();

        char *err = NULL;
        GPtrArray *artists = subsonic_get_artists(&g_cfg, &err);
        if (!artists) {
                g_free(err);
                return NULL;
        }

        FileSystemEntry *root = new_entry("Aether", 1, NULL);
        if (!root) {
                subsonic_free_artists(artists);
                return NULL;
        }
        set_path(root, SUBSONIC_ROOT_PATH);

        // Prepend insertion reverses order; iterate backwards to keep server order.
        for (gint i = (gint)artists->len - 1; i >= 0; i--) {
                SubsonicArtist *a = artists->pdata[i];
                char name[256];
                sanitize(name, sizeof(name), a->name);
                FileSystemEntry *dir = new_entry(name[0] ? name : "Unknown Artist", 1, root);
                if (!dir)
                        continue;
                char path[160];
                snprintf(path, sizeof(path), "%s%s", SUBSONIC_ARTISTS_PREFIX, a->id);
                set_path(dir, path);
                dir->next = root->children;
                root->children = dir;
        }
        subsonic_free_artists(artists);
        return root;
}

void subsonic_graft_library(struct FileSystemEntry *library)
{
        if (!library || !subsonic_library_enabled())
                return;
        // Already grafted?
        for (FileSystemEntry *c = library->children; c; c = c->next) {
                if (c->full_path && strcmp(c->full_path, SUBSONIC_ROOT_PATH) == 0)
                        return;
        }
        FileSystemEntry *vt = subsonic_build_tree();
        if (!vt)
                return;
        vt->parent = library;
        vt->parent_id = library->id;
        vt->next = library->children;
        library->children = vt;
}

struct FileSystemEntry *subsonic_detach_library(struct FileSystemEntry *library)
{
        if (!library)
                return NULL;
        FileSystemEntry *prev = NULL;
        for (FileSystemEntry *c = library->children; c; c = c->next) {
                if (c->full_path && strcmp(c->full_path, SUBSONIC_ROOT_PATH) == 0) {
                        if (prev)
                                prev->next = c->next;
                        else
                                library->children = c->next;
                        c->next = NULL;
                        c->parent = NULL;
                        return c; // caller owns it (reattach, no free)
                }
                prev = c;
        }
        return NULL;
}

void subsonic_reattach_library(struct FileSystemEntry *library, struct FileSystemEntry *sub)
{
        if (!library || !sub)
                return;
        // Never double-graft: bail if a root is already present.
        for (FileSystemEntry *c = library->children; c; c = c->next) {
                if (c->full_path && strcmp(c->full_path, SUBSONIC_ROOT_PATH) == 0)
                        return;
        }
        sub->parent = library;
        sub->parent_id = library->id;
        sub->next = library->children;
        library->children = sub;
}

int subsonic_load_dir_children(struct FileSystemEntry *dir)
{
        if (!dir || !subsonic_is_unloaded_dir(dir))
                return -1;
        ensure_cfg();

        char *err = NULL;
        if (strncmp(dir->full_path, SUBSONIC_ARTISTS_PREFIX, sizeof(SUBSONIC_ARTISTS_PREFIX) - 1) == 0) {
                const char *aid = dir->full_path + sizeof(SUBSONIC_ARTISTS_PREFIX) - 1;
                GPtrArray *albums = subsonic_get_albums(&g_cfg, aid, &err);
                if (!albums) {
                        g_free(err);
                        return -1;
                }
                for (gint i = (gint)albums->len - 1; i >= 0; i--) {
                        SubsonicAlbum *a = albums->pdata[i];
                        char name[256];
                        sanitize(name, sizeof(name), a->name);
                        FileSystemEntry *d = new_entry(name[0] ? name : "Unknown Album", 1, dir);
                        if (!d)
                                continue;
                        char path[160];
                        snprintf(path, sizeof(path), "%s%s", SUBSONIC_ALBUMS_PREFIX, a->id);
                        set_path(d, path);
                        d->next = dir->children;
                        dir->children = d;
                }
                subsonic_free_albums(albums);
                return 0;
        }

        const char *lid = dir->full_path + sizeof(SUBSONIC_ALBUMS_PREFIX) - 1;
        GPtrArray *songs = subsonic_get_songs(&g_cfg, lid, &err);
        if (!songs) {
                g_free(err);
                return -1;
        }
        const char *ext = audio_ext();
        for (gint i = (gint)songs->len - 1; i >= 0; i--) {
                SubsonicSong *s = songs->pdata[i];
                char title[220];
                sanitize(title, sizeof(title), s->title);
                strip_nonlatin_parens(title);
                char name[256];
                if (s->track_number > 0)
                        snprintf(name, sizeof(name), "%02d - %s.%s", s->track_number,
                                 title[0] ? title : "Unknown", ext);
                else
                        snprintf(name, sizeof(name), "%s.%s", title[0] ? title : "Unknown", ext);
                FileSystemEntry *f = new_entry(name, 0, dir);
                if (!f)
                        continue;
                char path[160];
                // The ".opus" suffix is load-bearing: kew selects the decoder
                // from the file extension, so streamed entries must look like
                // the container we actually receive.
                snprintf(path, sizeof(path), "%s%s.%s", SUBSONIC_SONGS_PREFIX, s->id, ext);
                set_path(f, path);
                f->track_number = s->track_number > 0 ? s->track_number : 0;
                if (!g_durations)
                        g_durations = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
                g_hash_table_replace(g_durations, g_strdup(s->id),
                                     GINT_TO_POINTER(s->duration_secs > 0 ? s->duration_secs : 0));
                f->disc_number = 1;
                f->next = dir->children;
                dir->children = f;
        }
        subsonic_free_songs(songs);
        return 0;
}

// Fetch cover art next to the cached track so the loader's sidecar check
// finds it. Best effort: art never blocks playback.
static void fetch_cover_sidecar(const char *song_id, const char *cached_path)
{
        char *err = NULL;
        SubsonicSong *s = subsonic_get_song(&g_cfg, song_id, &err);
        g_free(err);
        if (!s || !s->cover_id[0]) {
                g_free(s);
                return;
        }
        // Sidecar path: same basename as the audio file, image extension.
        char base[1024];
        g_strlcpy(base, cached_path, sizeof(base));
        char *dot = strrchr(base, '.');
        char *slash = strrchr(base, '/');
        if (!dot || (slash && dot < slash)) {
                g_free(s);
                return;
        }
        static const char *exts[] = {"jpg", "png"};
        for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
                snprintf(dot, sizeof(base) - (size_t)(dot - base), ".%s", exts[i]);
                if (g_file_test(base, G_FILE_TEST_IS_REGULAR)) {
                        g_free(s);
                        return; // already have art
                }
        }
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s/tmp-cover.part", g_cfg.cache_dir);
        if (subsonic_download_cover(&g_cfg, s->cover_id, tmp) == 0) {
                FILE *f = fopen(tmp, "rb");
                unsigned char magic[8] = {0};
                if (f) {
                        (void)fread(magic, 1, sizeof(magic), f);
                        fclose(f);
                }
                bool is_png = (memcmp(magic, "\x89PNG\r\n\x1a\n", 8) == 0);
                snprintf(dot, sizeof(base) - (size_t)(dot - base), "%s", is_png ? ".png" : ".jpg");
                rename(tmp, base);
        }
        g_free(s);
}

bool subsonic_streaming_enabled(void)
{
        ensure_cfg();
        return g_cfg.stream && subsonic_config_is_complete(&g_cfg);
}

bool subsonic_path_is_streamable(const char *path)
{
        return path && strncmp(path, SUBSONIC_SONGS_PREFIX, sizeof(SUBSONIC_SONGS_PREFIX) - 1) == 0;
}

int subsonic_path_song_id(const char *path, char *out, size_t n)
{
        if (!subsonic_path_is_streamable(path))
                return -1;
        const char *id = path + sizeof(SUBSONIC_SONGS_PREFIX) - 1;
        size_t i = 0;
        while (id[i] && id[i] != '.' && i + 1 < n) { // tolerate a ".opus" suffix
                out[i] = id[i];
                i++;
        }
        out[i] = '\0';
        return out[0] ? 0 : -1;
}

struct SubsonicStream *subsonic_open_stream_for_path(const char *path)
{
        char id[64];
        if (subsonic_path_song_id(path, id, sizeof(id)) != 0)
                return NULL;
        ensure_cfg();
        if (!subsonic_config_is_complete(&g_cfg))
                return NULL;
        return subsonic_stream_open(&g_cfg, id);
}

int subsonic_resolve_path(const char *path, char *out, size_t n)
{
        if (!path || !out || n == 0)
                return -1;
        if (!subsonic_path_is_streamable(path))
                return -1;
        ensure_cfg();
        char sid[64];
        if (subsonic_path_song_id(path, sid, sizeof(sid)) != 0)
                return -1;
        if (subsonic_ensure_cached(&g_cfg, sid, out, n) != 0)
                return -1;
        fetch_cover_sidecar(sid, out);
        return 0;
}

int subsonic_resolve_track(struct FileSystemEntry *e, char *out, size_t out_len)
{
        if (!e || !e->full_path || !out || out_len == 0)
                return -1;
        if (!subsonic_is_virtual(e)) {
                g_strlcpy(out, e->full_path, out_len);
                return 0;
        }
        if (strncmp(e->full_path, SUBSONIC_SONGS_PREFIX, sizeof(SUBSONIC_SONGS_PREFIX) - 1) != 0)
                return -1;
        ensure_cfg();
        const char *sid = e->full_path + sizeof(SUBSONIC_SONGS_PREFIX) - 1;
        if (subsonic_ensure_cached(&g_cfg, sid, out, out_len) != 0)
                return -1;
        fetch_cover_sidecar(sid, out);
        // Rewrite the entry in place so dequeue, search and playlist matching
        // all see the same local path from here on.
        free(e->full_path);
        e->full_path = strdup(out);
        return e->full_path ? 0 : -1;
}
