#include "psn_config.h"
#include "net_log.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static pthread_mutex_t g_cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static psn_config_t g_cfg;
static int g_cfg_init = 0;
#ifdef PLNK_EMBEDDED
// Keep the embedded account scoped to the title. Never import external credentials.
#ifndef PLNK_STORE
#define PLNK_STORE "/download0"
#endif
#define CFG_DIR PLNK_STORE "/partylink"
#define CFG_FILE CFG_DIR "/config.json"
void plnk_event(const char *,int);
#define EVENT(k,v) plnk_event(k,v)
#else
#define EVENT(k,v) ((void)0)
#define CFG_DIR PSN_CONFIG_DIR
#define CFG_FILE PSN_CONFIG_PATH
#endif

static void set_defaults(psn_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->volume_pct = 85;
    cfg->mic_gain_pct = 100;
    cfg->muted = 0;
    cfg->deafened = 0;
    cfg->audio_mode = 0;
    cfg->web_port = 8095;
}

void psn_config_generate_duid(char out[160]) {
    static const char tmpl[] =
        "00000007000801a80000000000000000000000000000003a2020202020486f6e"
        "6f723a20204f58462d414e303000000000000000000000000000000000";
    static const char hex[] = "0123456789abcdef";
    uint8_t raw[8];
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t got = 0;
    if (fd >= 0) {
        got = read(fd, raw, sizeof(raw));
        close(fd);
    }
    if (got != (ssize_t)sizeof(raw)) {
        uint64_t seed = ((uint64_t)time(NULL) << 20) ^ (uint64_t)getpid() ^ 0x9e3779b97f4a7c15ULL;
        for (size_t i = 0; i < sizeof(raw); ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            raw[i] = (uint8_t)(seed & 0xffu);
        }
    }
    memcpy(out, tmpl, sizeof(tmpl)); /* incluye '\0' en [122] */
    for (size_t i = 0; i < sizeof(raw); ++i) {
        out[30u + i * 2u + 0u] = hex[(raw[i] >> 4) & 0x0fu];
        out[30u + i * 2u + 1u] = hex[raw[i] & 0x0fu];
    }
}

static const char *find_json_key(const char *json, const char *key) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + strlen(pat);
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q == ':') {
            q++;
            while (*q && isspace((unsigned char)*q)) q++;
            return q;
        }
        p += strlen(pat);
    }
    return NULL;
}

static void parse_json_str(const char *json, const char *key, char *dst, size_t cap) {
    const char *v = find_json_key(json, key);
    if (!v || *v != '"') return;
    v++;
    size_t i = 0;
    while (*v && *v != '"' && i + 1 < cap) {
        if (*v == '\\' && v[1] != '\0') {
            v++;
        }
        dst[i++] = *v++;
    }
    dst[i] = '\0';
}

static void parse_json_int(const char *json, const char *key, int *dst) {
    const char *v = find_json_key(json, key);
    if (!v) return;
    if (strncmp(v, "true", 4) == 0) {
        *dst = 1;
        return;
    }
    if (strncmp(v, "false", 5) == 0) {
        *dst = 0;
        return;
    }
    char *end = NULL;
    long val = strtol(v, &end, 10);
    if (end != v) {
        *dst = (int)val;
    }
}

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void sanitize_cfg(psn_config_t *cfg) {
    cfg->volume_pct = clamp_int(cfg->volume_pct, 0, 200);
    cfg->mic_gain_pct = clamp_int(cfg->mic_gain_pct, 20, 200);
    cfg->muted = cfg->muted ? 1 : 0;
    cfg->deafened = cfg->deafened ? 1 : 0;
    cfg->audio_mode = clamp_int(cfg->audio_mode, 0, 2);
    if (cfg->web_port == 0) {
        cfg->web_port = 8095;
    }
}

static void write_escaped_str(FILE *f, const char *s) {
    fputc('"', f);
    for (const char *p = s; *p; ++p) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
        }
        if ((unsigned char)*p >= 0x20u) {
            fputc(*p, f);
        }
    }
    fputc('"', f);
}

static int save_locked(const psn_config_t *cfg) {
#ifndef PLNK_EMBEDDED
    (void)mkdir("/data", 0755);
#endif
    if (mkdir(CFG_DIR, 0700) != 0 && errno != EEXIST) {
        net_log_printf("[config] mkdir(%s) error: %s", PSN_CONFIG_DIR, strerror(errno));
        return -1;
    }

    char tmp_path[128];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", CFG_FILE);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        net_log_printf("[config] open(%s) error: %s", tmp_path, strerror(errno));
        return -1;
    }

    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        return -1;
    }

    fprintf(f, "{\n");
    fprintf(f, "  \"npsso\": ");
    write_escaped_str(f, cfg->npsso);
    fprintf(f, ",\n  \"duid\": ");
    write_escaped_str(f, cfg->duid);
    fprintf(f, ",\n  \"refresh_token\": ");
    write_escaped_str(f, cfg->refresh_token);
    fprintf(f, ",\n  \"account_id\": ");
    write_escaped_str(f, cfg->account_id);
    fprintf(f, ",\n  \"online_id\": ");
    write_escaped_str(f, cfg->online_id);
    fprintf(f, ",\n  \"volume_pct\": %d", cfg->volume_pct);
    fprintf(f, ",\n  \"mic_gain_pct\": %d", cfg->mic_gain_pct);
    fprintf(f, ",\n  \"muted\": %d", cfg->muted);
    fprintf(f, ",\n  \"deafened\": %d", cfg->deafened);
    fprintf(f, ",\n  \"audio_mode\": %d", cfg->audio_mode);
    fprintf(f, ",\n  \"preferences_imported\": %d", cfg->preferences_imported);
    fprintf(f, ",\n  \"web_port\": %u\n}\n", (unsigned)cfg->web_port);

    int failed = fflush(f) || ferror(f) || fsync(fileno(f));
    if (fclose(f) || failed) { unlink(tmp_path); return -1; }

    if (rename(tmp_path, CFG_FILE) != 0) {
        net_log_printf("[config] rename error: %s", strerror(errno));
        (void)unlink(tmp_path);
        return -1;
    }
    return 0;
}

int psn_config_load(psn_config_t *out) {
    pthread_mutex_lock(&g_cfg_lock);
    set_defaults(&g_cfg);

    FILE *f = fopen(CFG_FILE, "rb");
    int need_save = 0;
#ifdef PLNK_EMBEDDED
    EVENT("private_config",f?0:errno);
    if(!f && errno!=ENOENT){pthread_mutex_unlock(&g_cfg_lock);return -1;}
#else
    if (!f) {
        /* Migrate existing BigApp session seamlessly so users never have to re-login */
        f = fopen("/mnt/sandbox/PPSA99501_000/download0/partylink/config.json", "rb");
        if (!f) f = fopen("/mnt/sandbox/PPSA99500_000/download0/partylink/config.json", "rb");
        need_save = 1;
    }
#endif
    if (f) {
        char buf[4096];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        int bad = ferror(f) || n==sizeof(buf)-1;
        fclose(f);
        while(n && isspace((unsigned char)buf[n-1])) --n;
        if(bad || n<2 || buf[0]!='{' || buf[n-1]!='}'){
            EVENT("invalid_config",1);
            pthread_mutex_unlock(&g_cfg_lock);return -1;
        }
        buf[n] = '\0';

#ifndef PLNK_EMBEDDED
        parse_json_str(buf, "npsso", g_cfg.npsso, sizeof(g_cfg.npsso));
#endif
        parse_json_str(buf, "duid", g_cfg.duid, sizeof(g_cfg.duid));
        parse_json_str(buf, "refresh_token", g_cfg.refresh_token, sizeof(g_cfg.refresh_token));
        parse_json_str(buf, "account_id", g_cfg.account_id, sizeof(g_cfg.account_id));
        parse_json_str(buf, "online_id", g_cfg.online_id, sizeof(g_cfg.online_id));
        parse_json_int(buf, "volume_pct", &g_cfg.volume_pct);
        parse_json_int(buf, "mic_gain_pct", &g_cfg.mic_gain_pct);
        parse_json_int(buf, "muted", &g_cfg.muted);
        parse_json_int(buf, "deafened", &g_cfg.deafened);
        parse_json_int(buf, "audio_mode", &g_cfg.audio_mode);
        parse_json_int(buf, "preferences_imported", &g_cfg.preferences_imported);
        int port_i = (int)g_cfg.web_port;
        parse_json_int(buf, "web_port", &port_i);
        if (port_i > 0 && port_i <= 65535) {
            g_cfg.web_port = (uint16_t)port_i;
        }
    } else {
        need_save = 1;
    }

    if (strlen(g_cfg.duid) != PSN_DUID_HEX_LEN) {
        psn_config_generate_duid(g_cfg.duid);
        need_save = 1;
    }

    sanitize_cfg(&g_cfg);
    if (need_save) {
        int result=save_locked(&g_cfg);
        EVENT("initial_save",result?errno:0);
        (void)result;
    }

    g_cfg_init = 1;
    if (out) {
        *out = g_cfg;
    }
    net_log_printf("[config] cargado: npsso_set=%d refresh_set=%d duid_len=%zu vol=%d%% mode=%d port=%u",
                   g_cfg.npsso[0] != '\0' ? 1 : 0,
                   g_cfg.refresh_token[0] != '\0' ? 1 : 0,
                   strlen(g_cfg.duid),
                   g_cfg.volume_pct,
                   g_cfg.audio_mode,
                   (unsigned)g_cfg.web_port);
    pthread_mutex_unlock(&g_cfg_lock);
    return 0;
}

int psn_config_save(const psn_config_t *cfg) {
    if (!cfg) return -1;
    pthread_mutex_lock(&g_cfg_lock);
    g_cfg = *cfg;
    sanitize_cfg(&g_cfg);
    int rc = save_locked(&g_cfg);
    g_cfg_init = 1;
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

void psn_config_snapshot(psn_config_t *out) {
    if (!out) return;
    pthread_mutex_lock(&g_cfg_lock);
    if (!g_cfg_init) {
        set_defaults(&g_cfg);
    }
    *out = g_cfg;
    pthread_mutex_unlock(&g_cfg_lock);
}

int psn_config_set_audio(int audio_mode, int volume_pct, int muted, int deafened) {
    pthread_mutex_lock(&g_cfg_lock);
    if (!g_cfg_init) set_defaults(&g_cfg);
    if (audio_mode >= 0) g_cfg.audio_mode = audio_mode;
    if (volume_pct >= 0) g_cfg.volume_pct = volume_pct;
    if (muted >= 0) g_cfg.muted = muted ? 1 : 0;
    if (deafened >= 0) g_cfg.deafened = deafened ? 1 : 0;
    sanitize_cfg(&g_cfg);
    int rc = save_locked(&g_cfg);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

int psn_config_set_mic_gain(int mic_gain_pct) {
    pthread_mutex_lock(&g_cfg_lock);
    if (!g_cfg_init) set_defaults(&g_cfg);
    g_cfg.mic_gain_pct = mic_gain_pct;
    sanitize_cfg(&g_cfg);
    int rc = save_locked(&g_cfg);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

int psn_config_set_npsso(const char *npsso) {
    if (!npsso) return -1;
    pthread_mutex_lock(&g_cfg_lock);
    if (!g_cfg_init) set_defaults(&g_cfg);
    snprintf(g_cfg.npsso, sizeof(g_cfg.npsso), "%s", npsso);
    int rc = save_locked(&g_cfg);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

int psn_config_set_session(const char *refresh_token, const char *account_id, const char *online_id) {
    pthread_mutex_lock(&g_cfg_lock);
    if (!g_cfg_init) set_defaults(&g_cfg);
    if (refresh_token) {
        snprintf(g_cfg.refresh_token, sizeof(g_cfg.refresh_token), "%s", refresh_token);
    }
    if (account_id) {
        snprintf(g_cfg.account_id, sizeof(g_cfg.account_id), "%s", account_id);
    }
    if (online_id) {
        snprintf(g_cfg.online_id, sizeof(g_cfg.online_id), "%s", online_id);
    }
    int rc = save_locked(&g_cfg);
    EVENT("session_saved",rc?errno:0);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

#ifdef PLNK_EMBEDDED
#define PSN_FAV_PATH CFG_DIR "/favorites.json"
#define FAV_TMP PSN_FAV_PATH ".tmp"
#else
#define PSN_FAV_PATH "/data/partylink/favorites.json"
#define FAV_TMP PSN_FAV_PATH ".tmp"
#endif

int psn_favorites_get_json(char *out, size_t cap) {
    if (!out || cap < 32u) return -1;
    pthread_mutex_lock(&g_cfg_lock);
    FILE *f = fopen(PSN_FAV_PATH, "rb");
    if (f) {
        size_t n = fread(out, 1, cap - 1, f);
        fclose(f);
        out[n] = '\0';
        pthread_mutex_unlock(&g_cfg_lock);
        return (int)n;
    }
    pthread_mutex_unlock(&g_cfg_lock);
    return snprintf(out, cap, "{\"friends\":[],\"groups\":[]}");
}

int psn_favorites_save_json(const char *json, size_t len) {
    if (!json || len == 0 || len > 16384u) return -1;
    pthread_mutex_lock(&g_cfg_lock);
#ifndef PLNK_EMBEDDED
    (void)mkdir("/data", 0755);
#endif
    (void)mkdir(CFG_DIR, 0700);
    int fd = open(FAV_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        pthread_mutex_unlock(&g_cfg_lock);
        return -1;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, json + off, len - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    int failed = off != len || fsync(fd);
    if (close(fd)) failed=1;
    int rc = failed ? -1 : rename(FAV_TMP, PSN_FAV_PATH);
    if(rc) unlink(FAV_TMP);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}

#ifdef PLNK_EMBEDDED
#define PSN_PEER_PREFS_PATH CFG_DIR "/peer_prefs.json"
#define PEER_PREFS_TMP PSN_PEER_PREFS_PATH ".tmp"
#else
#define PSN_PEER_PREFS_PATH "/data/partylink/peer_prefs.json"
#define PEER_PREFS_TMP PSN_PEER_PREFS_PATH ".tmp"
#endif

int psn_peer_prefs_get_json(char *out, size_t cap) {
    if (!out || cap < 16u) return -1;
    pthread_mutex_lock(&g_cfg_lock);
    FILE *f = fopen(PSN_PEER_PREFS_PATH, "rb");
    if (f) {
        size_t n = fread(out, 1, cap - 1, f);
        fclose(f);
        out[n] = '\0';
        pthread_mutex_unlock(&g_cfg_lock);
        return (int)n;
    }
    pthread_mutex_unlock(&g_cfg_lock);
    return snprintf(out, cap, "{\"peers\":[]}");
}

int psn_peer_prefs_save_json(const char *json, size_t len) {
    if (!json || len == 0 || len > 8192u) return -1;
    pthread_mutex_lock(&g_cfg_lock);
#ifndef PLNK_EMBEDDED
    (void)mkdir("/data", 0755);
#endif
    (void)mkdir(CFG_DIR, 0700);
    int fd = open(PEER_PREFS_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        pthread_mutex_unlock(&g_cfg_lock);
        return -1;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, json + off, len - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    int failed = off != len || fsync(fd);
    if (close(fd)) failed = 1;
    int rc = failed ? -1 : rename(PEER_PREFS_TMP, PSN_PEER_PREFS_PATH);
    if (rc) unlink(PEER_PREFS_TMP);
    pthread_mutex_unlock(&g_cfg_lock);
    return rc;
}
