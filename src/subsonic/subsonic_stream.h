/**
 * @file subsonic_stream.h
 * @brief Sequential chunked streaming with bounded read-ahead (no mass download).
 *
 * Navidrome's /rest/stream is sequential only (no Range/206), so the design is:
 *   - one long-lived HTTP connection per track, appending to a growable buffer
 *   - the downloader pauses once it is `ahead_bytes` beyond the read cursor
 *   - readers block until bytes arrive (condition variable), so the decoder
 *     never sees a false EOF while data is still coming
 *   - a forward seek beyond the buffered window aborts the connection and
 *     re-requests with Subsonic's `timeOffset` (seconds), then continues
 *   - when the download completes, the buffer is promoted to the LRU cache so
 *     replays are local
 */
#ifndef SUBSONIC_STREAM_H
#define SUBSONIC_STREAM_H

#include "subsonic_config.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct SubsonicStream SubsonicStream;

// Start (or join) a stream for song_id. Returns NULL on immediate failure.
SubsonicStream *subsonic_stream_open(const SubsonicConfig *cfg, const char *song_id);
// Release the handle (stops the thread). Safe with NULL.
void subsonic_stream_close(SubsonicStream *s);

// Blocking read. Returns bytes read; 0 only at true end of track.
size_t subsonic_stream_read(SubsonicStream *s, void *dst, size_t n);
// Blocking seek. Absolute byte offset. Returns 0 on success.
int subsonic_stream_seek(SubsonicStream *s, int64_t offset);
int64_t subsonic_stream_tell(SubsonicStream *s);
// True once the whole track has been received.
bool subsonic_stream_complete(SubsonicStream *s);
// True once the first chunk is buffered (used to start playback early).
bool subsonic_stream_ready(SubsonicStream *s, size_t min_bytes);
// Human-readable last error, or NULL.
const char *subsonic_stream_error(SubsonicStream *s);

#endif
