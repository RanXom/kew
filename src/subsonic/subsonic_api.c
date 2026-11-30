#include "subsonic_api.h"
#include <curl/curl.h>
#include <glib.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *fetch_json_cached(const SubsonicConfig *cfg, const char *endpoint,
                               const char *extra_query, const char *name);

static const char *obj_str(JsonObject *o, const char *key)
{
        return (o && json_object_has_member(o, key)) ? json_object_get_string_member(o, key) : "";
}

static int obj_int(JsonObject *o, const char *key)
{
        return (o && json_object_has_member(o, key)) ? (int)json_object_get_int_member(o, key) : 0;
}

static JsonObject *response_obj(const char *body, JsonParser **out_parser, char **errmsg)
{
        JsonParser *p = json_parser_new();
        GError *err = NULL;
        if (!json_parser_load_from_data(p, body, -1, &err)) {
                if (errmsg)
                        *errmsg = g_strdup_printf("bad json: %s", err ? err->message : "parse error");
                g_clear_error(&err);
                g_object_unref(p);
                return NULL;
        }
        JsonNode *root = json_parser_get_root(p);
        if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
                if (errmsg)
                        *errmsg = g_strdup("bad json: no object");
                g_object_unref(p);
                return NULL;
        }
        JsonObject *top = json_node_get_object(root);
        if (!json_object_has_member(top, "subsonic-response")) {
                if (errmsg)
                        *errmsg = g_strdup("bad response: no subsonic-response");
                g_object_unref(p);
                return NULL;
        }
        JsonObject *resp = json_object_get_object_member(top, "subsonic-response");
        if (g_strcmp0(obj_str(resp, "status"), "ok") != 0) {
                if (errmsg) {
                        if (json_object_has_member(resp, "error")) {
                                JsonObject *e = json_object_get_object_member(resp, "error");
                                *errmsg = g_strdup_printf("server error %d: %s", obj_int(e, "code"),
                                                         obj_str(e, "message"));
                        } else {
                                *errmsg = g_strdup("server returned non-ok status");
                        }
                }
                g_object_unref(p);
                return NULL;
        }
        *out_parser = p; // caller unrefs; resp points into it
        return resp;
}

void subsonic_free_artists(void *array)
{
        GPtrArray *a = array;
        if (!a)
                return;
        g_ptr_array_free(a, TRUE); // elements are plain structs, free func set at creation
}

void subsonic_free_albums(void *array)
{
        GPtrArray *a = array;
        if (!a)
                return;
        g_ptr_array_free(a, TRUE);
}

void subsonic_free_songs(void *array)
{
        GPtrArray *a = array;
        if (!a)
                return;
        g_ptr_array_free(a, TRUE);
}

void *subsonic_get_artists(const SubsonicConfig *cfg, char **errmsg)
{
        if (errmsg)
                *errmsg = NULL;
        char *body = fetch_json_cached(cfg, "getArtists", NULL, "artists.json");
        if (!body) {
                if (errmsg)
                        *errmsg = g_strdup("no response (network error)");
                return NULL;
        }
        JsonParser *p = NULL;
        JsonObject *resp = response_obj(body, &p, errmsg);
        g_free(body);
        if (!resp)
                return NULL;
        GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
        if (json_object_has_member(resp, "artists")) {
                JsonObject *artists = json_object_get_object_member(resp, "artists");
                if (json_object_has_member(artists, "index")) {
                        JsonArray *idx = json_object_get_array_member(artists, "index");
                        for (guint i = 0; i < json_array_get_length(idx); i++) {
                                JsonObject *e = json_array_get_object_element(idx, i);
                                if (!json_object_has_member(e, "artist"))
                                        continue;
                                JsonArray *al = json_object_get_array_member(e, "artist");
                                for (guint j = 0; j < json_array_get_length(al); j++) {
                                        JsonObject *a = json_array_get_object_element(al, j);
                                        SubsonicArtist *s = g_new0(SubsonicArtist, 1);
                                        g_strlcpy(s->id, obj_str(a, "id"), sizeof(s->id));
                                        g_strlcpy(s->name, obj_str(a, "name"), sizeof(s->name));
                                        if (s->id[0])
                                                g_ptr_array_add(out, s);
                                        else
                                                g_free(s);
                                }
                        }
                }
        }
        g_object_unref(p);
        return out;
}

void *subsonic_get_albums(const SubsonicConfig *cfg, const char *artist_id, char **errmsg)
{
        if (errmsg)
                *errmsg = NULL;
        char *body = NULL;
        if (artist_id && artist_id[0]) {
                char *enc = g_uri_escape_string(artist_id, NULL, FALSE);
                char *q = g_strdup_printf("id=%s", enc);
                g_free(enc);
                char name[160];
                snprintf(name, sizeof(name), "albums-%s.json", artist_id);
                body = fetch_json_cached(cfg, "getArtist", q, name);
                g_free(q);
        } else {
                body = fetch_json_cached(cfg, "getAlbumList2",
                                         "type=alphabeticalByName&size=100", "albums-all.json");
        }
        if (!body) {
                if (errmsg)
                        *errmsg = g_strdup("no response (network error)");
                return NULL;
        }
        JsonParser *p = NULL;
        JsonObject *resp = response_obj(body, &p, errmsg);
        g_free(body);
        if (!resp)
                return NULL;
        GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
        const char *wrap = (artist_id && artist_id[0]) ? NULL : "albumList2";
        JsonArray *arr = NULL;
        if (wrap) {
                if (json_object_has_member(resp, wrap)) {
                        JsonObject *w = json_object_get_object_member(resp, wrap);
                        if (json_object_has_member(w, "album"))
                                arr = json_object_get_array_member(w, "album");
                }
        } else if (json_object_has_member(resp, "artist") &&
                   json_object_has_member(json_object_get_object_member(resp, "artist"), "album")) {
                arr = json_object_get_array_member(json_object_get_object_member(resp, "artist"), "album");
        }
        if (arr) {
                for (guint i = 0; i < json_array_get_length(arr); i++) {
                        JsonObject *a = json_array_get_object_element(arr, i);
                        SubsonicAlbum *s = g_new0(SubsonicAlbum, 1);
                        g_strlcpy(s->id, obj_str(a, "id"), sizeof(s->id));
                        g_strlcpy(s->name, obj_str(a, "name"), sizeof(s->name));
                        if (!s->name[0])
                                g_strlcpy(s->name, obj_str(a, "title"), sizeof(s->name));
                        g_strlcpy(s->artist, obj_str(a, "artist"), sizeof(s->artist));
                        s->song_count = obj_int(a, "songCount");
                        if (s->id[0])
                                g_ptr_array_add(out, s);
                        else
                                g_free(s);
                }
        }
        g_object_unref(p);
        return out;
}

SubsonicSong *subsonic_get_song(const SubsonicConfig *cfg, const char *song_id, char **errmsg)
{
        if (errmsg)
                *errmsg = NULL;
        if (!song_id || !song_id[0]) {
                if (errmsg)
                        *errmsg = g_strdup("song id required");
                return NULL;
        }
        char *enc = g_uri_escape_string(song_id, NULL, FALSE);
        char *q = g_strdup_printf("id=%s", enc);
        g_free(enc);
        char *body = subsonic_get_json(cfg, "getSong", q);
        g_free(q);
        if (!body) {
                if (errmsg)
                        *errmsg = g_strdup("no response (network error)");
                return NULL;
        }
        JsonParser *p = NULL;
        JsonObject *resp = response_obj(body, &p, errmsg);
        g_free(body);
        if (!resp)
                return NULL;
        SubsonicSong *s = NULL;
        if (json_object_has_member(resp, "song")) {
                JsonObject *e = json_object_get_object_member(resp, "song");
                s = g_new0(SubsonicSong, 1);
                g_strlcpy(s->id, obj_str(e, "id"), sizeof(s->id));
                g_strlcpy(s->title, obj_str(e, "title"), sizeof(s->title));
                g_strlcpy(s->artist, obj_str(e, "artist"), sizeof(s->artist));
                g_strlcpy(s->album, obj_str(e, "album"), sizeof(s->album));
                s->track_number = obj_int(e, "track");
                s->duration_secs = obj_int(e, "duration");
                g_strlcpy(s->cover_id, obj_str(e, "coverArt"), sizeof(s->cover_id));
        } else if (errmsg) {
                *errmsg = g_strdup("no song in response");
        }
        g_object_unref(p);
        return s;
}

void *subsonic_get_songs(const SubsonicConfig *cfg, const char *album_id, char **errmsg)
{
        if (errmsg)
                *errmsg = NULL;
        if (!album_id || !album_id[0]) {
                if (errmsg)
                        *errmsg = g_strdup("album id required");
                return NULL;
        }
        char *enc = g_uri_escape_string(album_id, NULL, FALSE);
        char *q = g_strdup_printf("id=%s", enc);
        g_free(enc);
        char cname[160];
        snprintf(cname, sizeof(cname), "songs-%s.json", album_id);
        char *body = fetch_json_cached(cfg, "getAlbum", q, cname);
        g_free(q);
        if (!body) {
                if (errmsg)
                        *errmsg = g_strdup("no response (network error)");
                return NULL;
        }
        JsonParser *p = NULL;
        JsonObject *resp = response_obj(body, &p, errmsg);
        g_free(body);
        if (!resp)
                return NULL;
        GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
        if (json_object_has_member(resp, "album")) {
                JsonObject *al = json_object_get_object_member(resp, "album");
                if (json_object_has_member(al, "song")) {
                        JsonArray *arr = json_object_get_array_member(al, "song");
                        for (guint i = 0; i < json_array_get_length(arr); i++) {
                                JsonObject *e = json_array_get_object_element(arr, i);
                                SubsonicSong *s = g_new0(SubsonicSong, 1);
                                g_strlcpy(s->id, obj_str(e, "id"), sizeof(s->id));
                                g_strlcpy(s->title, obj_str(e, "title"), sizeof(s->title));
                                g_strlcpy(s->artist, obj_str(e, "artist"), sizeof(s->artist));
                                g_strlcpy(s->album, obj_str(e, "album"), sizeof(s->album));
                                s->track_number = obj_int(e, "track");
                                s->duration_secs = obj_int(e, "duration");
                                g_strlcpy(s->cover_id, obj_str(e, "coverArt"), sizeof(s->cover_id));
                                if (s->id[0])
                                        g_ptr_array_add(out, s);
                                else
                                        g_free(s);
                        }
                }
        }
        g_object_unref(p);
        return out;
}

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

// ---- metadata cache implementation -------------------------------------

static void meta_path(const SubsonicConfig *cfg, const char *name, char *out, size_t n)
{
        snprintf(out, n, "%s/meta/%s", cfg->cache_dir, name);
}

static void ensure_meta_dir(const SubsonicConfig *cfg)
{
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s/meta", cfg->cache_dir);
        char *cmd = g_strdup_printf("mkdir -p '%s'", dir);
        (void)system(cmd);
        g_free(cmd);
}

static char *read_file_all(const char *path)
{
        FILE *f = fopen(path, "rb");
        if (!f)
                return NULL;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0) {
                fclose(f);
                return NULL;
        }
        char *buf = g_malloc((gsize)sz + 1);
        size_t got = fread(buf, 1, (size_t)sz, f);
        fclose(f);
        buf[got] = '\0';
        return buf;
}

char *subsonic_meta_get_cached(const SubsonicConfig *cfg, const char *name)
{
        char path[1024];
        meta_path(cfg, name, path, sizeof(path));
        return read_file_all(path);
}

void subsonic_meta_put(const SubsonicConfig *cfg, const char *name, const char *body)
{
        if (!body || !body[0])
                return;
        ensure_meta_dir(cfg);
        char path[1024];
        meta_path(cfg, name, path, sizeof(path));
        FILE *f = fopen(path, "wb");
        if (!f)
                return;
        fwrite(body, 1, strlen(body), f);
        fclose(f);
}

void subsonic_meta_invalidate(const SubsonicConfig *cfg)
{
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s/meta", cfg->cache_dir);
        char *cmd = g_strdup_printf(
            "find '%s' -maxdepth 1 -type f ! -name lastscan -delete 2>/dev/null", dir);
        (void)system(cmd);
        g_free(cmd);
}

char *subsonic_get_scan_token(const SubsonicConfig *cfg)
{
        char *body = subsonic_get_json(cfg, "getScanStatus", NULL);
        if (!body)
                return NULL;
        char *p = strstr(body, "\"lastScan\"");
        char *token = NULL;
        if (p) {
                p = strchr(p, ':');
                if (p) {
                        p++;
                        while (*p == ' ' || *p == '"')
                                p++;
                        char *end = p;
                        while (*end && *end != '"' && *end != '}' && *end != ',')
                                end++;
                        if (end > p)
                                token = g_strndup(p, (gsize)(end - p));
                }
        }
        g_free(body);
        return token;
}

char *subsonic_meta_get_stored_scan(const SubsonicConfig *cfg)
{
        char path[1024];
        meta_path(cfg, "lastscan", path, sizeof(path));
        return read_file_all(path);
}

void subsonic_meta_set_stored_scan(const SubsonicConfig *cfg, const char *token)
{
        if (!token)
                return;
        ensure_meta_dir(cfg);
        char path[1024];
        meta_path(cfg, "lastscan", path, sizeof(path));
        FILE *f = fopen(path, "wb");
        if (!f)
                return;
        fputs(token, f);
        fclose(f);
}

// Fetch a browse endpoint through the cache. name is the cache file name.
static char *fetch_json_cached(const SubsonicConfig *cfg, const char *endpoint,
                               const char *extra_query, const char *name)
{
        char *cached = subsonic_meta_get_cached(cfg, name);
        if (cached)
                return cached;
        char *body = subsonic_get_json(cfg, endpoint, extra_query);
        if (body)
                subsonic_meta_put(cfg, name, body);
        return body;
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
