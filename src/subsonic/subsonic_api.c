#include "subsonic_api.h"
#include <curl/curl.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t write_mem_cb(void *contents, size_t size, size_t nmemb, void *userp)
{
        size_t total = size * nmemb;
        GByteArray *buf = userp;
        g_byte_array_append(buf, contents, total);
        return total;
}

static size_t write_file_cb(void *contents, size_t size, size_t nmemb, void *userp)
{
        return fwrite(contents, size, nmemb, (FILE *)userp);
}

char *subsonic_auth_params(const SubsonicConfig *cfg)
{
        // salt = 8 random alnum chars
        char salt[16];
        const char *abc = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        GRand *r = g_rand_new();
        for (int i = 0; i < 8; i++)
                salt[i] = abc[g_rand_int_range(r, 0, 62)];
        salt[8] = '\0';
        g_rand_free(r);

        char *pw_salt = g_strconcat(cfg->password, salt, NULL);
        char *token = g_compute_checksum_for_string(G_CHECKSUM_MD5, pw_salt, -1);
        g_free(pw_salt);

        char *enc_user = g_uri_escape_string(cfg->username, NULL, FALSE);
        char *out = g_strdup_printf("u=%s&t=%s&s=%s&v=1.16.1&c=%s&f=json",
                                    enc_user, token, salt, cfg->client_name);
        g_free(enc_user);
        g_free(token);
        return out; // free with g_free
}

static char *build_url(const SubsonicConfig *cfg, const char *endpoint, const char *extra)
{
        char *auth = subsonic_auth_params(cfg);
        // strip trailing slash from server
        char server[SUBSONIC_CONFIG_MAX_URL];
        g_strlcpy(server, cfg->server, sizeof(server));
        size_t n = strlen(server);
        while (n > 0 && server[n - 1] == '/')
                server[--n] = '\0';
        char *url = g_strdup_printf("%s/rest/%s?%s%s%s", server, endpoint, auth,
                                    (extra && extra[0]) ? "&" : "", extra ? extra : "");
        g_free(auth);
        return url;
}

char *subsonic_get_json(const SubsonicConfig *cfg, const char *endpoint, const char *extra_query)
{
        char *url = build_url(cfg, endpoint, extra_query);
        CURL *h = curl_easy_init();
        if (!h) {
                g_free(url);
                return NULL;
        }
        GByteArray *buf = g_byte_array_new();
        curl_easy_setopt(h, CURLOPT_URL, url);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_mem_cb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, buf);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        CURLcode rc = curl_easy_perform(h);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(h);
        g_free(url);
        if (rc != CURLE_OK || code < 200 || code >= 300) {
                g_byte_array_free(buf, TRUE);
                return NULL;
        }
        g_byte_array_append(buf, (const guint8 *)"\0", 1);
        return (char *)g_byte_array_free(buf, FALSE); // caller g_free
}

static const char *ext_for_format(const SubsonicConfig *cfg)
{
        if (g_strcmp0(cfg->format, "raw") == 0)
                return "flac"; // navidrome raw keeps source container; flac covers our library
        if (g_strcmp0(cfg->format, "mp3") == 0)
                return "mp3";
        return "opus";
}

int subsonic_download_track(const SubsonicConfig *cfg, const char *song_id, const char *dest_path)
{
        char *enc_id = g_uri_escape_string(song_id, NULL, FALSE);
        char extra[256];
        if (g_strcmp0(cfg->format, "raw") == 0)
                snprintf(extra, sizeof(extra), "id=%s&format=raw", enc_id);
        else
                snprintf(extra, sizeof(extra), "id=%s&format=%s&maxBitRate=%d", enc_id,
                         cfg->format, cfg->max_bitrate > 0 ? cfg->max_bitrate : 96);
        g_free(enc_id);

        char *url = build_url(cfg, "stream", extra);
        CURL *h = curl_easy_init();
        if (!h) {
                g_free(url);
                return -1;
        }
        FILE *f = fopen(dest_path, "wb");
        if (!f) {
                curl_easy_cleanup(h);
                g_free(url);
                return -1;
        }
        curl_easy_setopt(h, CURLOPT_URL, url);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_file_cb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 0L); // large files (1GB surahs)
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        CURLcode rc = curl_easy_perform(h);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(h);
        fclose(f);
        g_free(url);
        if (rc != CURLE_OK || code < 200 || code >= 300) {
                remove(dest_path);
                return -1;
        }
        return 0;
}

int subsonic_ping(const SubsonicConfig *cfg, char **errmsg)
{
        if (errmsg)
                *errmsg = NULL;
        char *body = subsonic_get_json(cfg, "ping", NULL);
        if (!body) {
                if (errmsg)
                        *errmsg = g_strdup("no response (network error or bad server URL)");
                return -1;
        }
        // minimal parse: look for "status":"ok"
        bool ok = (strstr(body, "\"status\":\"ok\"") != NULL ||
                   strstr(body, "\"status\": \"ok\"") != NULL);
        if (!ok && errmsg) {
                // try to extract error message
                char *p = strstr(body, "\"message\"");
                if (p) {
                        char msg[256] = {0};
                        if (sscanf(p, "\"message\":\"%255[^\"]\"", msg) == 1)
                                *errmsg = g_strdup_printf("server error: %s", msg);
                        else
                                *errmsg = g_strdup("server returned non-ok status");
                } else {
                        *errmsg = g_strdup_printf("server returned non-ok status (%.120s)", body);
                }
        }
        g_free(body);
        return ok ? 0 : -1;
}

int subsonic_download_cover(const SubsonicConfig *cfg, const char *cover_id, const char *dest_path)
{
        if (!cover_id || !cover_id[0])
                return -1;
        char *enc_id = g_uri_escape_string(cover_id, NULL, FALSE);
        char extra[160];
        snprintf(extra, sizeof(extra), "id=%s&size=600", enc_id);
        g_free(enc_id);
        char *url = build_url(cfg, "getCoverArt", extra);
        CURL *h = curl_easy_init();
        if (!h) {
                g_free(url);
                return -1;
        }
        FILE *f = fopen(dest_path, "wb");
        if (!f) {
                curl_easy_cleanup(h);
                g_free(url);
                return -1;
        }
        curl_easy_setopt(h, CURLOPT_URL, url);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, write_file_cb);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(h, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        CURLcode rc = curl_easy_perform(h);
        long code = 0;
        curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(h);
        fclose(f);
        g_free(url);
        if (rc != CURLE_OK || code < 200 || code >= 300) {
                remove(dest_path);
                return -1;
        }
        return 0;
}
