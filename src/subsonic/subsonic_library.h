/**
 * @file subsonic_library.h
 * @brief Virtual Subsonic node in kew's library tree.
 *
 * A "Subsonic" root directory is grafted onto the local library tree at
 * startup/rescan. Artists load eagerly (one call); albums load when an
 * artist is expanded; songs load when an album is expanded. Song leaves
 * carry subsonic:// URLs that are resolved to LRU cache paths on enqueue,
 * so all downstream code (playlist, search, dequeue) works unchanged.
 */
#ifndef SUBSONIC_LIBRARY_H
#define SUBSONIC_LIBRARY_H

#include <stdbool.h>
#include <stddef.h>

struct SubsonicStream;

typedef struct FileSystemEntry FileSystemEntry;

// True when [subsonic] is configured and enabled.
bool subsonic_library_enabled(void);

// Build the virtual subtree (root "Subsonic" + artist dirs, songs lazy).
// Returns NULL when disabled or the server is unreachable.
struct FileSystemEntry *subsonic_build_tree(void);

// Append/remove the virtual subtree to/from the library root. Graft is a
// no-op when already present (e.g. after a rescan that regrafted itself).
void subsonic_graft_library(struct FileSystemEntry *library);
// Detach the virtual subtree without freeing it; returns the detached root
// (NULL if absent) for reattachment.
struct FileSystemEntry *subsonic_detach_library(struct FileSystemEntry *library);
void subsonic_reattach_library(struct FileSystemEntry *library, struct FileSystemEntry *sub);

// Scheme helpers.
bool subsonic_is_virtual(const struct FileSystemEntry *e);
bool subsonic_is_unloaded_dir(const struct FileSystemEntry *e);
// True when e is the Subsonic library root itself ("Aether").
bool subsonic_is_root(const struct FileSystemEntry *e);

// Fetch children for an unloaded virtual dir (albums or songs). 0 ok, -1 fail.
int subsonic_load_dir_children(struct FileSystemEntry *dir);

// Resolve e->full_path to a playable local path. For scheme URLs this
// downloads into the LRU cache first. Always writes out[] on success.
int subsonic_resolve_track(struct FileSystemEntry *e, char *out, size_t out_len);

// True when path is a streamable subsonic:// song URL.
bool subsonic_path_is_streamable(const char *path);
// Extract the song id from a subsonic:// song URL. 0 on success.
int subsonic_path_song_id(const char *path, char *out, size_t n);
// Duration in seconds for a song id (0 when unknown). Populated at tree build.
int subsonic_song_duration(const char *id);
// True when [subsonic] stream=true (experimental chunked streaming).
bool subsonic_streaming_enabled(void);
// Resolve a subsonic:// URL to a cached local file, downloading if needed.
int subsonic_resolve_path(const char *path, char *out, size_t n);
// Open a chunked stream for a subsonic:// song URL (NULL on failure).
struct SubsonicStream *subsonic_open_stream_for_path(const char *path);

#endif
