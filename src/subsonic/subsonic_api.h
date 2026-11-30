/**
 * @file subsonic_api.h
 * @brief Minimal Subsonic REST client (libcurl + json-glib).
 * Phase 1: ping, getArtists, getAlbum, stream-to-file, getCoverArt-to-file.
 * Auth uses token+salt per request: t=md5(password+salt), s=salt.
 */
#ifndef SUBSONIC_API_H
#define SUBSONIC_API_H

#include "subsonic_config.h"

typedef struct {
        char id[64];
        char name[256];
} SubsonicArtist;

typedef struct {
        char id[64];
        char name[256];
        char artist[256];
        int song_count;
} SubsonicAlbum;

typedef struct {
        char id[64];
        char title[256];
        char artist[256];
        char album[256];
        int track_number;
        int duration_secs;
        char cover_id[64];
} SubsonicSong;

// Frees a GPtrArray of SubsonicArtist*/Album*/Song* (with g_free on elements).
void subsonic_free_artists(void *array);
void subsonic_free_albums(void *array);
void subsonic_free_songs(void *array);

// Auth: builds u/t/s/v/c/f params. Caller must free returned string.
char *subsonic_auth_params(const SubsonicConfig *cfg);
// GET json endpoint, returns malloc'd body (caller frees) or NULL on error.
char *subsonic_get_json(const SubsonicConfig *cfg, const char *endpoint, const char *extra_query);
// Download stream?id= to dest_path. Returns 0 on success.
int subsonic_download_track(const SubsonicConfig *cfg, const char *song_id, const char *dest_path);
// Download cover art. Returns 0 on success (missing art is not fatal).
int subsonic_download_cover(const SubsonicConfig *cfg, const char *cover_id, const char *dest_path);
// ---- response metadata cache -------------------------------------------
// Browse responses (artists / albums / songs) are cached as raw JSON under
// <cacheDir>/meta so expansions are instant on later sessions. Validity is
// keyed on the server's scan counter (getScanStatus.lastScan): when it
// changes, the cache is discarded and levels refetch on demand.
char *subsonic_meta_get_cached(const SubsonicConfig *cfg, const char *name);
void subsonic_meta_put(const SubsonicConfig *cfg, const char *name, const char *body);
void subsonic_meta_invalidate(const SubsonicConfig *cfg);
// Server scan token (Navidrome returns an ISO-8601 string for lastScan, so it
// is treated as an opaque fingerprint, not a number). NULL when unavailable.
char *subsonic_get_scan_token(const SubsonicConfig *cfg);
char *subsonic_meta_get_stored_scan(const SubsonicConfig *cfg);
void subsonic_meta_set_stored_scan(const SubsonicConfig *cfg, const char *token);

// Ping the server. Returns 0 if status==ok, else -1. On failure and errmsg
// non-NULL, *errmsg is set to a malloc'd message (caller frees).
int subsonic_ping(const SubsonicConfig *cfg, char **errmsg);
// Browse helpers. Each returns a GPtrArray of heap structs (free with the
// matching subsonic_free_*), or NULL on error (errmsg set when non-NULL).
void *subsonic_get_artists(const SubsonicConfig *cfg, char **errmsg);
void *subsonic_get_albums(const SubsonicConfig *cfg, const char *artist_id, char **errmsg);
void *subsonic_get_songs(const SubsonicConfig *cfg, const char *album_id, char **errmsg);
// Fetch a single song (getSong). Returns heap SubsonicSong or NULL.
SubsonicSong *subsonic_get_song(const SubsonicConfig *cfg, const char *song_id, char **errmsg);

#endif
