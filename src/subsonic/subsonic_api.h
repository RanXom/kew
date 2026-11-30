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
        char title[256];
        char artist[256];
        char album[256];
        int track_number;
        int duration_secs;
        char cover_id[64];
} SubsonicSong;

// Auth: builds u/t/s/v/c/f params. Caller must free returned string.
char *subsonic_auth_params(const SubsonicConfig *cfg);
// GET json endpoint, returns malloc'd body (caller frees) or NULL on error.
char *subsonic_get_json(const SubsonicConfig *cfg, const char *endpoint, const char *extra_query);
// Download stream?id= to dest_path. Returns 0 on success.
int subsonic_download_track(const SubsonicConfig *cfg, const char *song_id, const char *dest_path);
// Download cover art. Returns 0 on success (missing art is not fatal).
int subsonic_download_cover(const SubsonicConfig *cfg, const char *cover_id, const char *dest_path);
// Ping the server. Returns 0 if status==ok, else -1. On failure and errmsg
// non-NULL, *errmsg is set to a malloc'd message (caller frees).
int subsonic_ping(const SubsonicConfig *cfg, char **errmsg);

#endif
