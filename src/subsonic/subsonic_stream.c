#include "subsonic_stream.h"
#include "subsonic_api.h"
#include "subsonic_cache.h"

#include <curl/curl.h>
#include <glib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Bytes of audio kept ahead of the read cursor (96 kbps ≈ 12 KB/s, so 20 s ≈
// 240 KB). Bounded on purpose: this is streaming, not downloading.
#define STREAM_AHEAD_BYTES (256 * 1024)
// Start playback after this much has arrived.
#define STREAM_START_BYTES (16 * 1024)

struct SubsonicStream {
        SubsonicConfig cfg;
        char song_id[64];

        uint8_t *buf;
        size_t len;      // bytes buffered
        size_t cap;      // allocated
        size_t pos;      // read cursor
        atomic_bool complete;
        atomic_bool abort;
        char error[192];
        long time_offset; // seconds, for seek restarts

        CURL *curl;
        pthread_t thread;
        bool thread_started;
        pthread_mutex_t mtx;
        pthread_cond_t cond;
};

static void set_error(SubsonicStream *s, const char *msg)
{
        pthread_mutex_lock(&s->mtx);
        g_strlcpy(s->error, msg ? msg : "stream error", sizeof(s->error));
        pthread_mutex_unlock(&s->mtx);
        pthread_cond_broadcast(&s->cond);
}

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userp)
{
        SubsonicStream *s = userp;
        size_t total = size * nmemb;
        fprintf(stderr, "STREAM: write %zu bytes\n", total);

        pthread_mutex_lock(&s->mtx);
        if (atomic_load(&s->abort)) {
                pthread_mutex_unlock(&s->mtx);
                return 0; // aborts the transfer
        }
        // Flow control: block the downloader until the reader drains enough.
        while (!atomic_load(&s->abort) && s->len - s->pos >= STREAM_AHEAD_BYTES &&
               !atomic_load(&s->complete)) {
                pthread_cond_wait(&s->cond, &s->mtx);
        }
        if (atomic_load(&s->abort)) {
                pthread_mutex_unlock(&s->mtx);
                return 0;
        }
        if (s->len + total > s->cap) {
                size_t cap = s->cap ? s->cap : 64 * 1024;
                while (cap < s->len + total)
                        cap *= 2;
                uint8_t *nb = realloc(s->buf, cap);
                if (!nb) {
                        pthread_mutex_unlock(&s->mtx);
                        return 0;
                }
                s->buf = nb;
                s->cap = cap;
        }
        memcpy(s->buf + s->len, ptr, total);
        s->len += total;
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->mtx);
        return total;
}

// curl_easy_pause() does NOT abort a transfer, so a join() after close would
// block forever on an idle socket. The progress callback is the documented way
// to abort promptly.
static int progress_cb(void *user, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
        (void)dt; (void)dn; (void)ut; (void)un;
        SubsonicStream *s = user;
        return atomic_load(&s->abort) ? 1 : 0;
}

static char *stream_url(const SubsonicStream *s)
{
        char *auth = subsonic_auth_params(&s->cfg);
        char *enc = g_uri_escape_string(s->song_id, NULL, FALSE);
        char server[SUBSONIC_CONFIG_MAX_URL];
        g_strlcpy(server, s->cfg.server, sizeof(server));
        size_t n = strlen(server);
        while (n > 0 && server[n - 1] == '/')
                server[--n] = '\0';
        // NOTE: build the optional timeOffset separately. Appending an
        // unconditional "%ld" previously produced "maxBitRate=960" when the
        // offset was zero, and the server answered with a JSON error body.
        char offset[32] = "";
        if (s->time_offset > 0)
                g_snprintf(offset, sizeof(offset), "&timeOffset=%ld", s->time_offset);
        char *url = g_strdup_printf("%s/rest/stream?%s&id=%s&format=%s&maxBitRate=%d%s",
                                    server, auth, enc, s->cfg.format,
                                    s->cfg.max_bitrate > 0 ? s->cfg.max_bitrate : 96,
                                    offset);
        g_free(auth);
        g_free(enc);
        return url;
}

static void *download_thread(void *arg)
{
        SubsonicStream *s = arg;
        char *url = stream_url(s);

        CURL *h = curl_easy_init();
        if (!h) {
                set_error(s, "curl init failed");
                atomic_store(&s->complete, true);
                g_free(url);
                return NULL;
        }
        s->curl = h;
        curl_easy_setopt(h, CURLOPT_URL, url);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, s);
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, progress_cb);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, s);

        fprintf(stderr, "STREAM: GET %s\n", url);
        CURLcode rc = curl_easy_perform(h);
        long http_code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &http_code);
        fprintf(stderr, "STREAM: perform done rc=%d code=%ld\n", (int)rc, http_code);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);

        pthread_mutex_lock(&s->mtx);
        s->curl = NULL;
        if (!atomic_load(&s->abort)) {
                if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR)
                        g_strlcpy(s->error, curl_easy_strerror(rc), sizeof(s->error));
                else if (code >= 400)
                        g_snprintf(s->error, sizeof(s->error), "server returned HTTP %ld", code);
                atomic_store(&s->complete, true);
        }
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->mtx);

        curl_easy_cleanup(h);
        g_free(url);
        return NULL;
}

SubsonicStream *subsonic_stream_open(const SubsonicConfig *cfg, const char *song_id)
{
        if (!cfg || !song_id)
                return NULL;
        setvbuf(stderr, NULL, _IONBF, 0); // debug visibility
        SubsonicStream *s = calloc(1, sizeof(*s));
        if (!s)
                return NULL;
        s->cfg = *cfg;
        g_strlcpy(s->song_id, song_id, sizeof(s->song_id));
        pthread_mutex_init(&s->mtx, NULL);
        pthread_cond_init(&s->cond, NULL);
        atomic_init(&s->complete, false);
        atomic_init(&s->abort, false);
        s->time_offset = 0;

        if (pthread_create(&s->thread, NULL, download_thread, s) != 0) {
                pthread_mutex_destroy(&s->mtx);
                pthread_cond_destroy(&s->cond);
                free(s);
                return NULL;
        }
        s->thread_started = true;
        return s;
}

void subsonic_stream_close(SubsonicStream *s)
{
        if (!s)
                return;
        atomic_store(&s->abort, true);
        pthread_mutex_lock(&s->mtx);
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->mtx);
        if (s->thread_started)
                pthread_join(s->thread, NULL);
        pthread_mutex_destroy(&s->mtx);
        pthread_cond_destroy(&s->cond);

        // Completed in full? promote the buffer into the LRU cache.
        if (atomic_load(&s->complete) && !s->error[0] && s->len > 0 && s->time_offset == 0) {
                const char *ext = "opus";
                if (g_strcmp0(s->cfg.format, "mp3") == 0)
                        ext = "mp3";
                else if (g_strcmp0(s->cfg.format, "raw") == 0)
                        ext = "flac";
                char tmp[1024];
                g_snprintf(tmp, sizeof(tmp), "%s/.stream-%s.%s", s->cfg.cache_dir, s->song_id, ext);
                FILE *f = fopen(tmp, "wb");
                if (f) {
                        fwrite(s->buf, 1, s->len, f);
                        fclose(f);
                        subsonic_cache_store(&s->cfg, s->song_id, tmp, ext);
                }
        }
        free(s->buf);
        free(s);
}

size_t subsonic_stream_read(SubsonicStream *s, void *dst, size_t n)
{
        if (!s || !dst || n == 0)
                return 0;
        fprintf(stderr, "STREAM: read(%zu) start pos=%zu len=%zu\n", n, s->pos, s->len);
        pthread_mutex_lock(&s->mtx);
        // opusfile (and miniaudio) treat a short read as end-of-stream, so wait
        // for the FULL request unless the track genuinely finished or failed.
        while (!atomic_load(&s->complete) && !s->error[0] &&
               (s->len - s->pos) < n)
                pthread_cond_wait(&s->cond, &s->mtx);

        size_t avail = s->len - s->pos;
        size_t take = avail < n ? avail : n;
        if (take) {
                memcpy(dst, s->buf + s->pos, take);
                s->pos += take;
                pthread_cond_broadcast(&s->cond); // let the downloader continue
        }
        pthread_mutex_unlock(&s->mtx);
        return take;
}

int subsonic_stream_seek(SubsonicStream *s, int64_t offset)
{
        if (!s || offset < 0)
                return -1;
        pthread_mutex_lock(&s->mtx);
        if ((size_t)offset <= s->len) {
                s->pos = (size_t)offset; // within buffer: no network needed
                pthread_cond_broadcast(&s->cond);
                pthread_mutex_unlock(&s->mtx);
                return 0;
        }
        // Beyond what we have: no Range support on the server, so we must
        // restart the transfer at an estimated time offset.
        // 96 kbps ⇒ 12 KB/s; use the configured bitrate when available.
        int kbps = s->cfg.max_bitrate > 0 ? s->cfg.max_bitrate : 96;
        double secs = ((double)offset * 8.0) / (double)kbps;
        s->time_offset = (long)secs;
        s->pos = s->len = 0; // discard: new request starts at that offset
        atomic_store(&s->complete, false);
        pthread_mutex_unlock(&s->mtx);

        // Abort the running transfer and start a fresh one at the new offset.
        atomic_store(&s->abort, true);
        pthread_mutex_lock(&s->mtx);
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->mtx);
        if (s->thread_started)
                pthread_join(s->thread, NULL);

        atomic_store(&s->abort, false);
        s->error[0] = '\0';
        if (pthread_create(&s->thread, NULL, download_thread, s) != 0) {
                s->thread_started = false;
                return -1;
        }
        s->thread_started = true;
        return 0;
}

int64_t subsonic_stream_tell(SubsonicStream *s)
{
        if (!s)
                return -1;
        pthread_mutex_lock(&s->mtx);
        int64_t pos = (int64_t)s->pos;
        pthread_mutex_unlock(&s->mtx);
        return pos;
}

bool subsonic_stream_complete(SubsonicStream *s)
{
        return s ? atomic_load(&s->complete) : true;
}

bool subsonic_stream_ready(SubsonicStream *s, size_t min_bytes)
{
        if (!s)
                return false;
        pthread_mutex_lock(&s->mtx);
        bool ready = s->len >= min_bytes || atomic_load(&s->complete) || s->error[0];
        pthread_mutex_unlock(&s->mtx);
        return ready;
}

const char *subsonic_stream_error(SubsonicStream *s)
{
        return (s && s->error[0]) ? s->error : NULL;
}
