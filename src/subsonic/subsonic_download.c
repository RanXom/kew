#include "subsonic_download.h"
#include "subsonic_api.h"
#include "subsonic_cache.h"
#include "subsonic_config.h"
#include "subsonic_library.h"

#include <curl/curl.h>
#include <glib.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
        SubsonicConfig cfg;
        char id[64];
        char path[256];
        char tmp[1024];
        char dest[1024];
        long long estimate; // bytes, when the server sends no Content-Length
} Job;

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static SubsonicDownloadStatus status; // guarded by mtx
static Job job;                       // guarded by mtx while started
static pthread_t worker;
static bool worker_running;

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userp)
{
        (void)userp;
        return fwrite(ptr, size, nmemb, (FILE *)userp) == nmemb ? size * nmemb : 0;
}

static int progress_cb(void *user, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal,
                       curl_off_t ulnow)
{
        (void)user;
        (void)ultotal;
        (void)ulnow;
        pthread_mutex_lock(&mtx);
        if (status.active) {
                long long total = (long long)dltotal;
                if (total <= 0)
                        total = job.estimate;
                status.downloaded = (long long)dlnow;
                status.total = total;
                status.fraction = total > 0 ? ((double)dlnow / (double)total) : -1.0;
                if (status.fraction > 1.0)
                        status.fraction = 1.0;
        }
        pthread_mutex_unlock(&mtx);
        return 0;
}

static char *stream_url(const SubsonicConfig *cfg, const char *id)
{
        char *auth = subsonic_auth_params(cfg);
        char *enc = g_uri_escape_string(id, NULL, FALSE);
        char server[SUBSONIC_CONFIG_MAX_URL];
        g_strlcpy(server, cfg->server, sizeof(server));
        size_t n = strlen(server);
        while (n > 0 && server[n - 1] == '/')
                server[--n] = '\0';
        char *url = g_strdup_printf("%s/rest/stream?%s&id=%s&format=%s&maxBitRate=%d",
                                    server, auth, enc, cfg->format,
                                    cfg->max_bitrate > 0 ? cfg->max_bitrate : 96);
        g_free(auth);
        g_free(enc);
        return url;
}

static void *worker_fn(void *arg)
{
        (void)arg;
        Job j;
        pthread_mutex_lock(&mtx);
        j = job;
        pthread_mutex_unlock(&mtx);

        char *url = stream_url(&j.cfg, j.id);
        bool ok = false;
        FILE *f = fopen(j.tmp, "wb");
        if (f) {
                CURL *h = curl_easy_init();
                if (h) {
                        curl_easy_setopt(h, CURLOPT_URL, url);
                        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_cb);
                        curl_easy_setopt(h, CURLOPT_WRITEDATA, f);
                        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
                        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
                        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
                        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, progress_cb);
                        CURLcode rc = curl_easy_perform(h);
                        long code = 0;
                        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
                        ok = (rc == CURLE_OK && code >= 200 && code < 300);
                        curl_easy_cleanup(h);
                }
                fclose(f);
        }
        g_free(url);

        pthread_mutex_lock(&mtx);
        if (ok) {
                const char *ext = "opus";
                if (g_strcmp0(j.cfg.format, "mp3") == 0)
                        ext = "mp3";
                else if (g_strcmp0(j.cfg.format, "raw") == 0)
                        ext = "flac";
                ok = subsonic_cache_store(&j.cfg, j.id, j.tmp, ext) == 0;
                if (ok)
                        subsonic_cache_lookup(&j.cfg, j.id, status.dest, sizeof(status.dest));
        }
        if (!ok)
                remove(j.tmp);
        status.failed = !ok;
        status.active = false;
        status.finished = true;
        status.fraction = ok ? 1.0 : status.fraction;
        worker_running = false;
        pthread_mutex_unlock(&mtx);
        return NULL;
}

int subsonic_download_begin(const char *subsonic_path, const char *title,
                            double duration_secs, int bitrate_kbps)
{
        char id[64];
        if (subsonic_path_song_id(subsonic_path, id, sizeof(id)) != 0)
                return -1;

        pthread_mutex_lock(&mtx);
        if (status.active && strcmp(status.id, id) == 0) {
                pthread_mutex_unlock(&mtx);
                return 0; // already fetching this track
        }
        if (status.active) { // different track in flight: ignore, caller retries
                pthread_mutex_unlock(&mtx);
                return -1;
        }

        subsonic_config_init_defaults(&job.cfg);
        subsonic_config_load(&job.cfg);
        g_strlcpy(job.id, id, sizeof(job.id));
        snprintf(job.tmp, sizeof(job.tmp), "%s/tmp-%s.part", job.cfg.cache_dir, id);
        {
                char *mk = g_strdup_printf("mkdir -p '%s'", job.cfg.cache_dir);
                (void)system(mk);
                g_free(mk);
        }
        int kbps = bitrate_kbps > 0 ? bitrate_kbps : (job.cfg.max_bitrate > 0 ? job.cfg.max_bitrate : 96);
        job.estimate = duration_secs > 0 ? (long long)(duration_secs * kbps * 1000.0 / 8.0) : 0;

        memset(&status, 0, sizeof(status));
        status.active = true;
        status.fraction = 0.0;
        g_strlcpy(status.id, id, sizeof(status.id));
        g_strlcpy(status.title, title ? title : id, sizeof(status.title));

        if (pthread_create(&worker, NULL, worker_fn, NULL) != 0) {
                status.active = false;
                status.finished = true;
                status.failed = true;
                pthread_mutex_unlock(&mtx);
                return -1;
        }
        worker_running = true;
        pthread_mutex_unlock(&mtx);
        return 0;
}

SubsonicDownloadStatus subsonic_download_status(void)
{
        pthread_mutex_lock(&mtx);
        SubsonicDownloadStatus copy = status;
        pthread_mutex_unlock(&mtx);
        return copy;
}

bool subsonic_download_take(char *out_path, size_t out_len, bool *failed)
{
        bool took = false;
        pthread_mutex_lock(&mtx);
        if (status.finished) {
                took = true;
                if (failed)
                        *failed = status.failed;
                if (out_path && out_len)
                        g_strlcpy(out_path, status.dest, out_len);
                if (worker_running)
                        pthread_join(worker, NULL); // reap before reuse
                status.finished = false;
                memset(&status, 0, sizeof(status));
        }
        pthread_mutex_unlock(&mtx);
        return took;
}
