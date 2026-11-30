/**
 * @file subsonic_config.h
 * @brief Subsonic server configuration (kewrc [subsonic] section).
 */
#ifndef SUBSONIC_CONFIG_H
#define SUBSONIC_CONFIG_H

#include <stdbool.h>

#define SUBSONIC_CONFIG_MAX_URL 512
#define SUBSONIC_CONFIG_MAX_USER 128
#define SUBSONIC_CONFIG_MAX_PASS 256

typedef struct {
        char server[SUBSONIC_CONFIG_MAX_URL];   // e.g. https://music.shizain.me
        char username[SUBSONIC_CONFIG_MAX_USER];
        char password[SUBSONIC_CONFIG_MAX_PASS]; // plaintext in kewrc; used only to mint token+salt per request
        char client_name[64];                    // sent as c=, default "kew"
        char format[16];                         // preferred transcode: "opus", "mp3", "raw"
        int max_bitrate;                         // kbps, 0 = server default
        int cache_size_mb;                       // LRU budget, default 2048
        char cache_dir[512];                     // default ~/.cache/kew/subsonic
        char view[16];                          // both | subsonic | local (library filter default)
        bool stream;                            // chunked streaming (experimental, default off)
        bool enabled;
} SubsonicConfig;

void subsonic_config_init_defaults(SubsonicConfig *cfg);
bool subsonic_config_is_complete(const SubsonicConfig *cfg);
// 0 = both, 1 = subsonic only, 2 = local only.
int subsonic_default_view_mode(void);
// Parses [subsonic] from the kewrc file. Returns 0 on success (file may
// simply not contain the section -> enabled stays false).
int subsonic_config_load(SubsonicConfig *cfg);

#endif
