/**
 * @file subsonic_download.h
 * @brief Asynchronous, cancellable track download with progress reporting.
 *
 * Fetching a multi-hundred-MB surah on the UI thread blocked rendering, so the
 * transfer runs here instead: load_song() starts it and returns immediately,
 * the tick loop polls for completion, and the status line renders the progress.
 */
#ifndef SUBSONIC_DOWNLOAD_H
#define SUBSONIC_DOWNLOAD_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
        bool active;     // transfer in flight
        bool finished;   // transfer ended (success or failure) and unread
        bool failed;
        char id[64];
        char title[256];
        double fraction; // 0.0..1.0, or -1 when the size is unknown
        long long downloaded;
        long long total;
        char dest[1024]; // resolved cache path once finished
} SubsonicDownloadStatus;

// Start downloading a subsonic:// song URL. No-op if that track is already in
// flight. Returns 0 if a transfer is running (new or existing), -1 otherwise.
int subsonic_download_begin(const char *subsonic_path, const char *title,
                            double duration_secs, int bitrate_kbps);

// Snapshot for the UI. Cheap; safe to call every tick.
SubsonicDownloadStatus subsonic_download_status(void);

// Consume the finished transfer. Returns true once; writes the resolved cache
// path on success.
bool subsonic_download_take(char *out_path, size_t out_len, bool *failed);

#endif
