/**
 * @file subsonic_cache.h
 * @brief Persistent LRU file cache for streamed tracks + covers.
 * Layout: <cache_dir>/<song_id>.<ext> ; eviction by mtime, capped at cache_size_mb.
 * Covers: <cache_dir>/covers/<cover_id>.jpg
 */
#ifndef SUBSONIC_CACHE_H
#define SUBSONIC_CACHE_H

#include "subsonic_config.h"
#include <stdbool.h>
#include <stddef.h>

// Returns cached path in out_path (or false if miss). Hit refreshes mtime for LRU.
bool subsonic_cache_lookup(const SubsonicConfig *cfg, const char *song_id, char *out_path,
                           unsigned long out_len);
// Reserve + finalize a download, then enforce LRU budget.
int subsonic_cache_store(const SubsonicConfig *cfg, const char *song_id, const char *tmp_path,
                         const char *ext);
// Ensure a song is cached (download if missing). Writes the local path to
// out[] and returns 0 on success, -1 on failure.
int subsonic_ensure_cached(const SubsonicConfig *cfg, const char *song_id, char *out,
                           size_t out_len);
// Purge temporaries from interrupted downloads (call once at startup).
void subsonic_cache_purge_temp(const SubsonicConfig *cfg);
// Count cached audio files and their total size.
void subsonic_cache_stats(const SubsonicConfig *cfg, int *files, long long *bytes);
// Remove oldest files until under budget.
void subsonic_cache_enforce_budget(const SubsonicConfig *cfg);

#endif
