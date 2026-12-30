#include "psn_api.h"
#ifdef PLNK_EMBEDDED
void plnk_event(const char *,int);
#define EVENT(k,v) plnk_event(k,v)
#else
#define EVENT(k,v) ((void)0)
#endif
#include "audio_cave_abi.h"
#include "net_log.h"
#include "ps5_audio.h"
#include "psn_voice_fx.h"
#include "psn_http.h"
#include "psn_share.h"
#include "psn_web.h"
#include "psn_webrtc.h"
#include "psn_ws.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PSN_CLIENT_ID     "09515159-7237-4370-9b40-3806e67c0891"
#define PSN_BASIC_AUTH    "MDk1MTUxNTktNzIzNy00MzcwLTliNDAtMzgwNmU2N2MwODkxOnVjUGprYTV0bnRCMktxc1A="
#define PSN_REDIRECT_URI  "com.scee.psxandroid.scecompcall://redirect"
#define PSN_SCOPE         "psn:mobile.v2.core psn:clientapp"
#define PSN_UA            "Dalvik/2.1.0 (Linux; U; Android 15; Pixel 8 Build/AP3A.241105.008)"
#define PSN_APP_HEADERS   "X-PSN-APP-TYPE: MOBILE_APP.PSAPP\r\nX-PSN-APP-VER: 26.9.2\r\n"
#define MOBILE_CD4        "WyIiLCIiLCIxIiwiMCIsIjYuMi4wIiwiMCIsIjAiLCIwIiwiIiwiIl0="

static pthread_mutex_t g_psn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_stat_lock = PTHREAD_MUTEX_INITIALIZER;
static psn_status_t g_stat_cache;
static time_t g_stat_expiry_snap = 0;
static int g_stat_cache_valid = 0;
static char g_access_token[4096];
static char g_refresh_token[1024];
static char g_account_id[32];
static char self_avatar_owner[32];
static char self_avatar_url[256];
static void extract_last_avatar_url(const char *json, char *out, size_t cap);
static char g_online_id[64];
static char g_duid[160];
static char g_member_duid[160];
static char g_last_error[192];
static time_t g_token_expiry = 0;

static char g_voice_party_id[96];
static char g_voice_bridge_id[96];
static char g_voice_bridge_token[256];
static char g_voice_peer_id[96];
static int g_voice_active = 0;
static pthread_t g_voice_poll_tid;
static int g_voice_poll_running = 0;
static volatile int g_voice_poll_stop = 0;
static pthread_mutex_t g_vm_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_voice_party_cache[16384];
static size_t g_voice_party_cache_len = 0;
static char g_all_parties_cache[65536];
static size_t g_all_parties_cache_len = 0;
static char g_friends_cache[65536];
static size_t g_friends_cache_len = 0;
static time_t g_friends_cache_ts = 0;
static char g_groups_cache[65536];
static size_t g_groups_cache_len = 0;
static time_t g_groups_cache_ts = 0;
static char g_left_party_sid[96];
static volatile int g_push_wakeup = 0;

int psn_url_encode(const char *src, char *dst, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    if (!src || !dst || cap == 0) return -1;
    size_t di = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; ++p) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            if (di + 2 > cap) return -1;
            dst[di++] = (char)c;
        } else {
            if (di + 4 > cap) return -1;
            dst[di++] = '%';
            dst[di++] = hex[(c >> 4) & 0x0fu];
            dst[di++] = hex[c & 0x0fu];
        }
    }
    dst[di] = '\0';
    return 0;
}

static int b64url_decode(const char *in, size_t in_len, uint8_t *out, size_t cap, size_t *out_len) {
    static const int8_t dec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,62,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,63,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    uint32_t acc = 0;
    int bits = 0;
    size_t di = 0;
    for (size_t i = 0; i < in_len; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '=') break;
        int8_t v = dec[c];
        if (v < 0) return -1;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (di + 1 >= cap) return -1;
            out[di++] = (uint8_t)((acc >> bits) & 0xffu);
        }
    }
    out[di] = '\0';
    *out_len = di;
    return 0;
}

static int json_get_str(const char *json, const char *key, char *dst, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return 0;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '"') return 0;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) {
        if (*p == '\\' && p[1] != '\0') {
            p++;
            if (*p == 'r') dst[i++] = '\r';
            else if (*p == 'n') dst[i++] = '\n';
            else if (*p == 't') dst[i++] = '\t';
            else dst[i++] = *p;
            p++;
        } else {
            dst[i++] = *p++;
        }
    }
    dst[i] = '\0';
    return 1;
}

static int json_get_int(const char *json, const char *key, long *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return 0;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return 0;
    *out = v;
    return 1;
}

int psn_jwt_extract_account_id(const char *jwt, char *out, size_t cap) {
    if (!jwt || !out || cap == 0) return -1;
    const char *dot1 = strchr(jwt, '.');
    if (!dot1) return -1;
    const char *dot2 = strchr(dot1 + 1, '.');
    if (!dot2) return -1;
    uint8_t buf[4096];
    size_t blen = 0;
    if (b64url_decode(dot1 + 1, (size_t)(dot2 - (dot1 + 1)), buf, sizeof(buf), &blen) != 0) {
        return -1;
    }
    if (!json_get_str((const char *)buf, "account_id", out, cap)) {
        return -1;
    }
    return 0;
}

static void generate_uuid(char out[40]) {
    uint8_t r[16];
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t g = 0;
    if (fd >= 0) {
        g = read(fd, r, sizeof(r));
        close(fd);
    }
    if (g != (ssize_t)sizeof(r)) {
        uint64_t s = ((uint64_t)time(NULL) << 16) ^ (uint64_t)getpid();
        for (size_t i = 0; i < sizeof(r); ++i) {
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            r[i] = (uint8_t)(s & 0xffu);
        }
    }
    r[6] = (uint8_t)((r[6] & 0x0fu) | 0x40u);
    r[8] = (uint8_t)((r[8] & 0x3fu) | 0x80u);
    snprintf(out, 40,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             r[0],r[1],r[2],r[3], r[4],r[5], r[6],r[7], r[8],r[9], r[10],r[11],r[12],r[13],r[14],r[15]);
}

static void append_json_escaped(char *dst, size_t cap, size_t *pos, const char *s) {
    if (*pos + 2 >= cap) return;
    dst[(*pos)++] = '"';
    for (const char *p = s; *p && *pos + 4 < cap; ++p) {
        if (*p == '"' || *p == '\\') {
            dst[(*pos)++] = '\\';
        }
        if ((unsigned char)*p >= 0x20u) {
            dst[(*pos)++] = *p;
        }
    }
    if (*pos + 2 <= cap) {
        dst[(*pos)++] = '"';
    }
    dst[*pos] = '\0';
}

static int post_token_locked(const char *form_body) {
    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs),
             "Authorization: Basic %s\r\n"
             "Content-Type: application/x-www-form-urlencoded\r\n"
             "Accept: application/json\r\n"
             "User-Agent: %s\r\n",
             PSN_BASIC_AUTH, PSN_UA);

    psn_http_response_t resp;
    if (psn_http_request("POST", "https://ca.account.sony.com/api/authz/v3/oauth/token",
                         hdrs, form_body, strlen(form_body), &resp) != 0) {
        EVENT("transport_failure",1);
        snprintf(g_last_error, sizeof(g_last_error), "token HTTP error: %.160s", resp.error);
        psn_http_free_response(&resp);
        return -1;
    }

    if (resp.status_code < 200 || resp.status_code >= 300 || !resp.body) {
        EVENT("session_http",resp.status_code);
        snprintf(g_last_error, sizeof(g_last_error), "token HTTP %d", resp.status_code);
        psn_http_free_response(&resp);
        return -1;
    }

    if (!json_get_str(resp.body, "access_token", g_access_token, sizeof(g_access_token))) {
        snprintf(g_last_error, sizeof(g_last_error), "access_token ausente");
        psn_http_free_response(&resp);
        return -1;
    }
    char rotated[sizeof(g_refresh_token)+1]={0};
    if(json_get_str(resp.body, "refresh_token", rotated, sizeof(rotated)) && rotated[0]) {
        if(strlen(rotated)>=sizeof(g_refresh_token)){
            EVENT("session_too_long",1);
            psn_http_free_response(&resp);return -1;
        }
        memcpy(g_refresh_token,rotated,strlen(rotated)+1);
    }else if(strstr(form_body,"grant_type=authorization_code")) {
        // Never reuse a previous account's renewal after a new interactive login.
        g_refresh_token[0]=0;
    }
    long exp_s = 3600;
    (void)json_get_int(resp.body, "expires_in", &exp_s);
    g_token_expiry = time(NULL) + exp_s - 60;
    psn_http_free_response(&resp);

    int jwt_rc = psn_jwt_extract_account_id(g_access_token, g_account_id, sizeof(g_account_id));
    net_log_printf("[psn] token_len=%zu exp=%ld jwt_rc=%d acc='%s'",
                   strlen(g_access_token), exp_s, jwt_rc, g_account_id);

    // Commit a rotated renewal before the optional profile request.
    (void)psn_config_set_session(g_refresh_token, g_account_id, g_online_id);
    if (g_account_id[0] != '\0') {
        char purl[256];
        char ahdr[4608];
        snprintf(purl, sizeof(purl),
                 "https://m.np.playstation.com/api/userProfile/v1/internal/users/profiles?accountIds=%s",
                 g_account_id);
        snprintf(ahdr, sizeof(ahdr),
                 "Authorization: Bearer %s\r\nAccept: application/json\r\nUser-Agent: %s\r\n",
                 g_access_token, PSN_UA);
        psn_http_response_t presp;
        if (psn_http_request("GET", purl, ahdr, NULL, 0, &presp) == 0 &&
            presp.status_code == 200 && presp.body) {
            (void)json_get_str(presp.body, "onlineId", g_online_id, sizeof(g_online_id));
            extract_last_avatar_url(presp.body, self_avatar_url, sizeof(self_avatar_url));
            if (self_avatar_url[0]) snprintf(self_avatar_owner, sizeof(self_avatar_owner), "%s", g_account_id);
        }
        psn_http_free_response(&presp);
    }

    (void)psn_config_set_session(g_refresh_token, g_account_id, g_online_id);
    g_last_error[0] = '\0';
    net_log_printf("[psn] Sesion iniciada: account_id=%s online_id=%s",
                   g_account_id, g_online_id[0] ? g_online_id : "?");
    return 0;
}

static int ensure_token_locked(void) {
    time_t now = time(NULL);
    if (g_access_token[0] != '\0' && now < g_token_expiry) {
        return 0;
    }
    if (g_refresh_token[0] != '\0') {
        char enc_rt[3072], enc_sc[128], body[3328];
        if (psn_url_encode(g_refresh_token, enc_rt, sizeof(enc_rt)) == 0 &&
            psn_url_encode(PSN_SCOPE, enc_sc, sizeof(enc_sc)) == 0) {
            snprintf(body, sizeof(body),
                     "refresh_token=%s&grant_type=refresh_token&token_format=jwt&scope=%s",
                     enc_rt, enc_sc);
            if (post_token_locked(body) == 0) return 0;
        }
    }
    snprintf(g_last_error, sizeof(g_last_error), "No hay sesion PSN activa");
    return -1;
}

void psn_api_init(const psn_config_t *cfg) {
    pthread_mutex_lock(&g_psn_lock);
    memset(g_access_token, 0, sizeof(g_access_token));
    memset(g_refresh_token, 0, sizeof(g_refresh_token));
    memset(g_account_id, 0, sizeof(g_account_id));
    memset(g_online_id, 0, sizeof(g_online_id));
    memset(g_duid, 0, sizeof(g_duid));
    g_last_error[0] = '\0';
    g_token_expiry = 0;

    if (cfg) {
        snprintf(g_duid, sizeof(g_duid), "%s", cfg->duid);
        snprintf(g_refresh_token, sizeof(g_refresh_token), "%s", cfg->refresh_token);
        snprintf(g_account_id, sizeof(g_account_id), "%s", cfg->account_id);
        snprintf(g_online_id, sizeof(g_online_id), "%s", cfg->online_id);
    }
    pthread_mutex_unlock(&g_psn_lock);
}

void psn_api_get_status(psn_status_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    psn_config_t cfg;
    psn_config_snapshot(&cfg);
    time_t now = time(NULL);

    if (pthread_mutex_trylock(&g_psn_lock) == 0) {
        out->logged_in = (g_access_token[0] != '\0' && now < g_token_expiry) ? 1 : 0;
        out->has_npsso = (cfg.npsso[0] != '\0') ? 1 : 0;
        out->has_refresh = (g_refresh_token[0] != '\0') ? 1 : 0;
        snprintf(out->account_id, sizeof(out->account_id), "%s", g_account_id);
        snprintf(out->online_id, sizeof(out->online_id), "%s", g_online_id);
        snprintf(out->duid_prefix, sizeof(out->duid_prefix), "%.8s", cfg.duid);
        out->duid_len = strlen(cfg.duid);
        out->expires_in_sec = (out->logged_in) ? (int64_t)(g_token_expiry - now) : 0;
        snprintf(out->last_error, sizeof(out->last_error), "%s", g_last_error);

        pthread_mutex_lock(&g_stat_lock);
        g_stat_cache = *out;
        g_stat_expiry_snap = g_token_expiry;
        g_stat_cache_valid = 1;
        pthread_mutex_unlock(&g_stat_lock);

        pthread_mutex_unlock(&g_psn_lock);
        return;
    }

    pthread_mutex_lock(&g_stat_lock);
    if (g_stat_cache_valid) {
        *out = g_stat_cache;
        out->logged_in = (out->logged_in && now < g_stat_expiry_snap) ? 1 : 0;
        out->expires_in_sec = (out->logged_in) ? (int64_t)(g_stat_expiry_snap - now) : 0;
    }
    pthread_mutex_unlock(&g_stat_lock);

    out->has_npsso = (cfg.npsso[0] != '\0') ? 1 : 0;
    snprintf(out->duid_prefix, sizeof(out->duid_prefix), "%.8s", cfg.duid);
    out->duid_len = strlen(cfg.duid);
}

int psn_api_login_npsso(const char *npsso_opt) {
    psn_config_t cfg;
#ifdef PLNK_EMBEDDED
    psn_config_snapshot(&cfg);
    if(!npsso_opt || !*npsso_opt) return psn_api_refresh();
    if(strlen(npsso_opt)>=sizeof(cfg.npsso) || strpbrk(npsso_opt,"\r\n"))return -1;
    snprintf(cfg.npsso,sizeof(cfg.npsso),"%s",npsso_opt);
#else
    if(npsso_opt && *npsso_opt)(void)psn_config_set_npsso(npsso_opt);
    psn_config_snapshot(&cfg);
#endif
    if (cfg.npsso[0] == '\0') {
        pthread_mutex_lock(&g_psn_lock);
        snprintf(g_last_error, sizeof(g_last_error), "Falta npsso");
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char enc_scope[128], enc_redir[256];
    (void)psn_url_encode(PSN_SCOPE, enc_scope, sizeof(enc_scope));
    (void)psn_url_encode(PSN_REDIRECT_URI, enc_redir, sizeof(enc_redir));

    char url[1024];
    snprintf(url, sizeof(url),
             "https://ca.account.sony.com/api/authz/v3/oauth/authorize?"
             "access_type=offline&client_id=%s&response_type=code&scope=%s"
             "&redirect_uri=%s&duid=%s&device_type=ANDROID_APP",
             PSN_CLIENT_ID, enc_scope, enc_redir, cfg.duid);

    char hdrs[512];
    snprintf(hdrs, sizeof(hdrs),
             "Cookie: npsso=%s\r\n"
             "User-Agent: %s\r\n",
             cfg.npsso, PSN_UA);

    pthread_mutex_lock(&g_psn_lock);
    snprintf(g_duid, sizeof(g_duid), "%s", cfg.duid);

    psn_http_response_t resp;
    if (psn_http_request("GET", url, hdrs, NULL, 0, &resp) != 0) {
        EVENT("authorize_transport",1);
        snprintf(g_last_error, sizeof(g_last_error), "authorize error: %.160s", resp.error);
        psn_http_free_response(&resp);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    if (resp.status_code != 302 && resp.status_code != 303) {
        EVENT("authorize_http",resp.status_code);
        snprintf(g_last_error, sizeof(g_last_error), "npsso invalido o caducado (HTTP %d)", resp.status_code);
        psn_http_free_response(&resp);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    const char *code_p = strstr(resp.location, "code=");
    if (!code_p || strstr(resp.location, "error=") != NULL) {
        snprintf(g_last_error, sizeof(g_last_error), "Autorizacion rechazada por Sony");
        psn_http_free_response(&resp);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    code_p += 5;
    char code[256];
    size_t ci = 0;
    while (*code_p && *code_p != '&' && ci + 1 < sizeof(code)) {
        code[ci++] = *code_p++;
    }
    code[ci] = '\0';
    psn_http_free_response(&resp);

    char enc_code[512], form[1024];
    (void)psn_url_encode(code, enc_code, sizeof(enc_code));
    snprintf(form, sizeof(form),
             "code=%s&redirect_uri=%s&grant_type=authorization_code&token_format=jwt",
             enc_code, enc_redir);

    int rc = post_token_locked(form);
    pthread_mutex_unlock(&g_psn_lock);
    return rc;
}

#ifdef PLNK_EMBEDDED
int plnk_sign_out(void) {
    pthread_mutex_lock(&g_psn_lock);
    int rc=psn_config_set_session("","","");
    if(!rc) {
        memset(g_access_token,0,sizeof(g_access_token));
        memset(g_refresh_token,0,sizeof(g_refresh_token));
        g_online_id[0]=g_account_id[0]=0;
        g_token_expiry=0;
        pthread_mutex_lock(&g_stat_lock);
        g_stat_cache_valid=0;
        pthread_mutex_unlock(&g_stat_lock);
    }
    pthread_mutex_unlock(&g_psn_lock);
    EVENT("sign_out",rc);
    return rc;
}
#endif
int psn_api_refresh(void) {
    pthread_mutex_lock(&g_psn_lock);
    g_token_expiry = 0;
    int rc = ensure_token_locked();
    pthread_mutex_unlock(&g_psn_lock);
    return rc;
}

static int psn_authed_req_accept(const char *method, const char *url,
                          const char *extra_hdrs, const char *body, const char *accept,
                          psn_http_response_t *resp) {
    // Callers always inspect and release the response, even on an expired session.
    memset(resp,0,sizeof(*resp));
    if (ensure_token_locked() != 0) return -1;
    char hdrs[4608];
    snprintf(hdrs, sizeof(hdrs),
             "Authorization: Bearer %s\r\n"
             "Accept: %s\r\n"
             "Accept-Language: es-ES\r\n"
             PSN_APP_HEADERS
             "User-Agent: %s\r\n"
             "%s%s",
             g_access_token, accept, PSN_UA,
             body ? "Content-Type: application/json\r\n" : "",
             extra_hdrs ? extra_hdrs : "");
    return psn_http_request(method, url, hdrs, body, body ? strlen(body) : 0, resp);
}

static int psn_authed_req(const char *method,const char *url,const char *extra_hdrs,
                          const char *body,psn_http_response_t *resp) {
    return psn_authed_req_accept(method,url,extra_hdrs,body,"application/json",resp);
}

// Only resolve media supplied by the current account's profile/UGC response.
// No arbitrary URL or authorization header is accepted from a local client.
static struct { char id[32],url[256]; } avatar_index[200];
static char avatar_owner[32];
static int media_cdn(const char *url) {
    static const char *allowed[]={
        "https://static-resource.np.community.playstation.net/",
        "http://static-resource.np.community.playstation.net/",
        "https://psn-rsc.prod.dl.playstation.net/",
        "http://psn-rsc.prod.dl.playstation.net/",
        "https://image.api.playstation.com/",
        "http://image.api.playstation.com/"
    };
    for(const char *c=url;*c;c++) if((unsigned char)*c<=32 || *c=='\\') return 0;
    for(size_t i=0;i<sizeof(allowed)/sizeof(*allowed);++i)
        if(!strncmp(url,allowed[i],strlen(allowed[i]))) return 1;
    return 0;
}
static int fetch_cdn(const char *url,int clip,uint8_t **data,size_t *len) {
    if(!media_cdn(url)) return -1;
    psn_http_response_t r={0};
    int ok=!psn_http_request("GET",url,NULL,NULL,0,&r) && r.status_code==200 && r.body && r.body_len>12;
    if(ok && clip) ok=!memcmp(r.body+4,"ftyp",4);
    if(ok && !clip) ok=r.body_len<=524288 && (!memcmp(r.body,"\x89PNG",4) || !memcmp(r.body,"\xff\xd8",2) || (r.body_len>=12 && !memcmp(r.body,"RIFF",4) && !memcmp(r.body+8,"WEBP",4)));
    if(ok) { *data=(uint8_t*)r.body; *len=r.body_len; r.body=NULL; }
    psn_http_free_response(&r);
    return ok?0:-1;
}
static void extract_last_avatar_url(const char *json, char *out, size_t cap) {
    if (!json || !out || cap < 2) return;
    out[0] = '\0';
    const char *p = strstr(json, "\"avatars\"");
    if (p) {
        const char *m = strstr(p, "\"m\"");
        const char *u = m ? strstr(m, "\"url\"") : strstr(p, "\"url\"");
        if (!u) u = strstr(p, "\"url\"");
        if (u) (void)json_get_str(u, "url", out, cap);
    }
    if (!out[0]) {
        const char *av = strstr(json, "\"avatarUrl\"");
        if (av) (void)json_get_str(av, "avatarUrl", out, cap);
    }
    if (strncmp(out, "http://", 7) == 0) {
        char tmp[256];
        snprintf(tmp, sizeof(tmp), "https://%s", out + 7);
        snprintf(out, cap, "%s", tmp);
    }
}
int psn_api_avatar(const char *id,uint8_t **data,size_t *len) {
    char url[256]={0};
    if(!id || !*id || !data || !len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    if(g_account_id[0] && g_access_token[0] && time(NULL)<g_token_expiry) {
        if(!strcmp(g_account_id,avatar_owner)) {
            for(int i=0;i<200;++i) if(!strcmp(id,avatar_index[i].id)) {
                memcpy(url,avatar_index[i].url,sizeof(url)); break;
            }
        }
        if(!url[0] && !strcmp(id,g_account_id)) {
            if(!strcmp(g_account_id,self_avatar_owner) && self_avatar_url[0]) {
                memcpy(url,self_avatar_url,sizeof(url));
            } else {
                char purl_batch[256], purl_id[256];
                snprintf(purl_batch,sizeof(purl_batch),"https://m.np.playstation.com/api/userProfile/v1/internal/users/profiles?accountIds=%s",g_account_id);
                snprintf(purl_id,sizeof(purl_id),"https://m.np.playstation.com/api/userProfile/v1/internal/users/%s/profiles",g_account_id);
                const char *purls[3]={
                    purl_batch,
                    "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/profiles",
                    purl_id
                };
                for(int pi=0;pi<3 && !self_avatar_url[0];++pi) {
                    psn_http_response_t pr;
                    if(!psn_authed_req("GET",purls[pi],NULL,NULL,&pr) && pr.status_code==200 && pr.body) {
                        extract_last_avatar_url(pr.body,self_avatar_url,sizeof(self_avatar_url));
                        if(self_avatar_url[0]) {
                            snprintf(self_avatar_owner,sizeof(self_avatar_owner),"%s",g_account_id);
                            memcpy(url,self_avatar_url,sizeof(url));
                        }
                    }
                    psn_http_free_response(&pr);
                }
            }
        }
        /* Fallback for any party member / friend not yet in avatar_index */
        if(!url[0]) {
            char purl[256];
            snprintf(purl,sizeof(purl),"https://m.np.playstation.com/api/userProfile/v1/internal/users/profiles?accountIds=%s",id);
            psn_http_response_t pr;
            if(!psn_authed_req("GET",purl,NULL,NULL,&pr) && pr.status_code==200 && pr.body) {
                extract_last_avatar_url(pr.body,url,sizeof(url));
                if(url[0]) {
                    if(strcmp(g_account_id,avatar_owner)) {
                        memset(avatar_index,0,sizeof(avatar_index));
                        snprintf(avatar_owner,sizeof(avatar_owner),"%s",g_account_id);
                    }
                    for(int i=0;i<200;++i) {
                        if(!avatar_index[i].id[0] || !strcmp(avatar_index[i].id,id)) {
                            snprintf(avatar_index[i].id,sizeof(avatar_index[i].id),"%s",id);
                            snprintf(avatar_index[i].url,sizeof(avatar_index[i].url),"%s",url);
                            break;
                        }
                    }
                }
            }
            psn_http_free_response(&pr);
        }
    }
    pthread_mutex_unlock(&g_psn_lock);
    return fetch_cdn(url,0,data,len);
}

int psn_api_sticker_image(const char *url,uint8_t **data,size_t *len) {
    if(!url || !*url || !data || !len) return -1;
    char clean[512]="";
    if(!strncmp(url,"http://psn-rsc.prod.dl.playstation.net/psn-rsc/sticker/",55)) {
        snprintf(clean,sizeof(clean),"https://%s",url+7);
    } else if(!strncmp(url,"https://psn-rsc.prod.dl.playstation.net/psn-rsc/sticker/",56)) {
        snprintf(clean,sizeof(clean),"%s",url);
    } else {
        return -1;
    }
    return fetch_cdn(clean,0,data,len);
}

static int clip_cdn(const char *url) {
    if (!url || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)) return 0;
    for (const char *c = url; *c; c++) if ((unsigned char)*c <= 32 || *c == '\\') return 0;
    const char *host = strstr(url, "://") + 3;
    const char *slash = strchr(host, '/');
    size_t hlen = slash ? (size_t)(slash - host) : strlen(host);
    if (hlen == 0 || hlen > 128) return 0;
    char h[129]; memcpy(h, host, hlen); h[hlen] = '\0';
    return (strstr(h, ".playstation.net") != NULL ||
            strstr(h, ".playstation.com") != NULL ||
            strstr(h, ".akamaized.net") != NULL ||
            strstr(h, ".cloudfront.net") != NULL ||
            strstr(h, ".amazonaws.com") != NULL ||
            strstr(h, ".llnwi.net") != NULL ||
            strstr(h, ".edgesuite.net") != NULL ||
            strstr(h, ".edgekey.net") != NULL);
}

static int fetch_hls_ts(const char *m3u8_url, uint8_t **data, size_t *len, int *out_http) {
    char cur[2048];
    if (strncmp(m3u8_url, "http://", 7) == 0) snprintf(cur, sizeof(cur), "https://%s", m3u8_url + 7);
    else snprintf(cur, sizeof(cur), "%s", m3u8_url);

    psn_http_response_t mr = {0};
    if (psn_http_request("GET", cur, NULL, NULL, 0, &mr) != 0) {
        psn_http_free_response(&mr);
        return 502;
    }
    if (out_http) *out_http = mr.status_code;
    if (mr.status_code != 200 || !mr.body || mr.body_len < 7 || strncmp(mr.body, "#EXTM3U", 7) != 0) {
        int st = (mr.status_code > 0 && mr.status_code != 200) ? mr.status_code : 415;
        psn_http_free_response(&mr);
        return st;
    }

    const char *qmark = strchr(cur, '?');
    const char *qs = qmark ? (qmark + 1) : "";
    size_t base_len = qmark ? (size_t)(qmark - cur) : strlen(cur);
    while (base_len > 0 && cur[base_len - 1] != '/') base_len--;
    char base_dir[1024];
    if (base_len >= sizeof(base_dir)) base_len = sizeof(base_dir) - 1;
    memcpy(base_dir, cur, base_len);
    base_dir[base_len] = '\0';

    /* If master playlist, pick a fast balanced variant (var3 360p30 for fast 4-6s loads, fallback last) */
    char sub_body_buf[16384];
    const char *seg_list = mr.body;
    if (strstr(mr.body, "#EXT-X-STREAM-INF") != NULL) {
        char vars[8][256];
        int nvars = 0;
        const char *p = mr.body;
        while (*p && nvars < 8) {
            const char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p) : strlen(p);
            while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
            if (ll > 0 && p[0] != '#' && ll < sizeof(vars[0])) {
                memcpy(vars[nvars], p, ll);
                vars[nvars][ll] = '\0';
                nvars++;
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (nvars == 0) { psn_http_free_response(&mr); return 415; }
        /* Pick lowest bitrate variant (var3 640x360 @ 1.2Mbps) so 15-60s clips download in 3-8s without timeouts */
        int pick = nvars - 1;
        char sub_url[2048];
        if (strncmp(vars[pick], "http", 4) == 0) {
            snprintf(sub_url, sizeof(sub_url), "%s", vars[pick]);
        } else if (qs[0] && !strchr(vars[pick], '?')) {
            snprintf(sub_url, sizeof(sub_url), "%s%s?%s", base_dir, vars[pick], qs);
        } else {
            snprintf(sub_url, sizeof(sub_url), "%s%s", base_dir, vars[pick]);
        }
        psn_http_response_t sr = {0};
        if (psn_http_request("GET", sub_url, NULL, NULL, 0, &sr) != 0 ||
            sr.status_code != 200 || !sr.body || strncmp(sr.body, "#EXTM3U", 7) != 0) {
            int st = (sr.status_code > 0 && sr.status_code != 200) ? sr.status_code : 502;
            psn_http_free_response(&sr);
            psn_http_free_response(&mr);
            return st;
        }
        size_t cl = sr.body_len < sizeof(sub_body_buf) - 1 ? sr.body_len : sizeof(sub_body_buf) - 1;
        memcpy(sub_body_buf, sr.body, cl);
        sub_body_buf[cl] = '\0';
        psn_http_free_response(&sr);
        seg_list = sub_body_buf;
    }

    /* Collect segment URLs and download over a SINGLE persistent TLS Keep-Alive connection! */
    const int kMaxSegs = 90;
    char **seg_urls = (char **)calloc((size_t)kMaxSegs, sizeof(char *));
    if (!seg_urls) { psn_http_free_response(&mr); return 502; }
    int segs = 0;
    const char *p = seg_list;
    while (*p && segs < kMaxSegs) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
        if (ll > 0 && p[0] != '#' && ll < 512) {
            char seg_name[512];
            memcpy(seg_name, p, ll);
            seg_name[ll] = '\0';
            char seg_url[2048];
            if (strncmp(seg_name, "http", 4) == 0) {
                snprintf(seg_url, sizeof(seg_url), "%s", seg_name);
            } else if (qs[0] && !strchr(seg_name, '?')) {
                snprintf(seg_url, sizeof(seg_url), "%s%s?%s", base_dir, seg_name, qs);
            } else {
                snprintf(seg_url, sizeof(seg_url), "%s%s", base_dir, seg_name);
            }
            seg_urls[segs] = strdup(seg_url);
            if (seg_urls[segs]) segs++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    psn_http_free_response(&mr);
    if (segs == 0) { free(seg_urls); return 415; }

    net_log_printf("[clip] HLS Keep-Alive descargando %d segmentos...", segs);
    int rc = psn_http_get_concat((const char *const *)seg_urls, segs, 15u * 1024u * 1024u, data, len, out_http);
    for (int i = 0; i < segs; ++i) free(seg_urls[i]);
    free(seg_urls);
    net_log_printf("[clip] HLS terminado rc=%d bytes=%zu", rc, *len);
    return rc;
}

static int fetch_clip_url(const char *start_url, uint8_t **data, size_t *len, int *out_http) {
    if (strstr(start_url, ".m3u8") != NULL) {
        return fetch_hls_ts(start_url, data, len, out_http);
    }
    char cur[2048];
    if (strncmp(start_url, "http://", 7) == 0) {
        snprintf(cur, sizeof(cur), "https://%s", start_url + 7);
    } else {
        snprintf(cur, sizeof(cur), "%s", start_url);
    }
    for (int hop = 0; hop < 3; ++hop) {
        if (!media_cdn(cur) && !clip_cdn(cur)) return 403;
        psn_http_response_t r = {0};
        if (psn_http_request("GET", cur, NULL, NULL, 0, &r) != 0) {
            psn_http_free_response(&r);
            return 502;
        }
        if (out_http) *out_http = r.status_code;
        if ((r.status_code == 301 || r.status_code == 302 || r.status_code == 307 || r.status_code == 308) &&
            r.location[0]) {
            snprintf(cur, sizeof(cur), "%s", r.location);
            psn_http_free_response(&r);
            continue;
        }
        if (r.status_code == 200 && r.body && r.body_len > 12 &&
            (!memcmp(r.body + 4, "ftyp", 4) || ((uint8_t)r.body[0] == 0x47u && r.body_len >= 188u))) {
            *data = (uint8_t *)r.body;
            *len = r.body_len;
            r.body = NULL;
            psn_http_free_response(&r);
            return 0;
        }
        int st = (r.status_code == 200) ? 415 : (r.status_code > 0 ? r.status_code : 502);
        psn_http_free_response(&r);
        return st;
    }
    return 502;
}

int psn_api_clip_thumb(const char *gid, const char *uid, uint8_t **data, size_t *len) {
    char *json = NULL;
    size_t n = 0;
    if (!data || !len || !gid || !*gid || !uid || !*uid) return 400;
    if (psn_api_get_ugc_json(gid, uid, &json, &n) || !json) {
        free(json);
        return 502;
    }
    if (strncmp(json, "{\"ok\":false", 11) == 0) {
        free(json);
        return 404;
    }
    const char *keys[2] = { "smallPreviewImage", "largePreviewImage" };
    int rc = 404;
    for (int k = 0; k < 2 && rc != 0; ++k) {
        char iurl[2048] = "";
        if (json_get_str(json, keys[k], iurl, sizeof(iurl)) && iurl[0] && (media_cdn(iurl) || clip_cdn(iurl))) {
            psn_http_response_t r = {0};
            if (psn_http_request("GET", iurl, NULL, NULL, 0, &r) == 0 &&
                r.status_code == 200 && r.body && r.body_len > 12 && r.body_len <= 1024u * 1024u) {
                *data = (uint8_t *)r.body;
                *len = r.body_len;
                r.body = NULL;
                rc = 0;
            }
            psn_http_free_response(&r);
        }
    }
    free(json);
    return rc;
}

int psn_api_get_sticker_packs_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    const char *urls[2] = {
        "https://m.np.playstation.com/api/sticker/v1/users/me/packages?limit=20",
        "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/stickerPackages?limit=20"
    };
    for (int i = 0; i < 2; ++i) {
        psn_http_response_t sr;
        if (psn_authed_req("GET", urls[i], NULL, NULL, &sr) == 0 && sr.status_code == 200 && sr.body && sr.body_len > 2) {
            *out_json = sr.body;
            *out_len = sr.body_len;
            sr.body = NULL;
            psn_http_free_response(&sr);
            pthread_mutex_unlock(&g_psn_lock);
            return 0;
        }
        psn_http_free_response(&sr);
    }
    pthread_mutex_unlock(&g_psn_lock);
    static const char fallback[] = "{\"ok\":true,\"packages\":[]}";
    *out_len = sizeof(fallback) - 1;
    *out_json = strdup(fallback);
    return (*out_json) ? 0 : -1;
}

int psn_api_clip(const char *gid,const char *uid,uint8_t **data,size_t *len) {
    char *json=NULL;size_t n=0;
    if(!data || !len || !gid || !*gid || !uid || !*uid) {
        pthread_mutex_lock(&g_psn_lock);
        snprintf(g_last_error,sizeof(g_last_error),"clip: parametros vacios");
        pthread_mutex_unlock(&g_psn_lock);
        return 400;
    }
    if(psn_api_get_ugc_json(gid,uid,&json,&n) || !json) {
        free(json);
        return 502;
    }
    if(strncmp(json,"{\"ok\":false",11)==0) {
        free(json);
        return 404;
    }
    int rc=404;
    int saw_cdn=0;
    int last_http=0;
    /* 1. Try videoUrl (HLS MPEG-TS, works for ALL friends' clips!) and downloadUrl (direct MP4 for own clips) */
    const char *pref_keys[3] = { "videoUrl", "downloadUrl", "streamingUrl" };
    for (int k = 0; k < 3 && rc != 0; ++k) {
        char vurl[2048] = "";
        if (json_get_str(json, pref_keys[k], vurl, sizeof(vurl)) && vurl[0]) {
            saw_cdn = 1;
            rc = fetch_clip_url(vurl, data, len, &last_http);
        }
    }
    /* 2. Fallback: scan any remaining CDN video URLs in JSON */
    for(const char *p=json;*p && rc!=0;++p) {
        if(*p!='"') continue;
        char value[2048]; size_t used=0;
        for(++p;*p && *p!='"';++p) {
            if(*p=='\\' && p[1]) ++p;
            if(used+1<sizeof(value)) value[used++]=*p;
        }
        if(!*p) break;
        value[used]=0;
        if(used+1<sizeof(value) && (media_cdn(value) || clip_cdn(value))) {
            if(strstr(value,".jpg") || strstr(value,".jpeg") || strstr(value,".png") || strstr(value,".webp")) continue;
            saw_cdn=1;
            rc = fetch_clip_url(value, data, len, &last_http);
        }
    }
    if(rc!=0) {
        pthread_mutex_lock(&g_psn_lock);
        snprintf(g_last_error,sizeof(g_last_error),"clip: cdn=%d http=%d rc=%d",saw_cdn,last_http,rc);
        pthread_mutex_unlock(&g_psn_lock);
    }
    free(json);
    return rc;
}

/* ---- Streaming HLS Clip Engine (HD 720p60 + real seek L2/R2 + starts in ~0.4s!) ---- */
#define CLIP_RING_CAP (4u * 1024u * 1024u)
static pthread_mutex_t g_cs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_cs_tid;
static int g_cs_running = 0;
static volatile int g_cs_stop = 0;
static uint8_t *g_cs_ring = NULL;
static uint64_t g_cs_write_pos = 0;
static uint64_t g_cs_read_pos = 0;
static int g_cs_eof = 0;
static int g_cs_err = 0;
static char **g_cs_urls = NULL;
static uint64_t *g_cs_seg_ms = NULL;
static uint64_t g_cs_duration_ms = 0;
static int g_cs_url_count = 0;
static int g_cs_start_seg = 0;

static int clip_stream_push_cb(const uint8_t *data, size_t len, void *ctx) {
    (void)ctx;
    size_t off = 0;
    while (off < len && !g_cs_stop) {
        pthread_mutex_lock(&g_cs_lock);
        uint64_t used = g_cs_write_pos - g_cs_read_pos;
        if (used >= CLIP_RING_CAP - 65536u) {
            pthread_mutex_unlock(&g_cs_lock);
            usleep(15000u);
            continue;
        }
        size_t space = (size_t)(CLIP_RING_CAP - used);
        size_t n = len - off;
        if (n > space) n = space;
        size_t pos = (size_t)(g_cs_write_pos % CLIP_RING_CAP);
        size_t first = CLIP_RING_CAP - pos;
        if (first > n) first = n;
        memcpy(g_cs_ring + pos, data + off, first);
        if (n > first) memcpy(g_cs_ring, data + off + first, n - first);
        g_cs_write_pos += n;
        pthread_mutex_unlock(&g_cs_lock);
        off += n;
    }
    return g_cs_stop ? -1 : 0;
}

static void *clip_stream_thread(void *arg) {
    (void)arg;
    int s0 = g_cs_start_seg;
    if (s0 < 0 || s0 >= g_cs_url_count) s0 = 0;
    net_log_printf("[clip_stream] Streaming HD desde seg %d/%d...", s0, g_cs_url_count);
    int rc = psn_http_stream_urls((const char *const *)(g_cs_urls + s0), g_cs_url_count - s0,
                                  clip_stream_push_cb, NULL, &g_cs_stop);
    pthread_mutex_lock(&g_cs_lock);
    g_cs_eof = 1;
    if (rc != 0 && !g_cs_stop) g_cs_err = 1;
    pthread_mutex_unlock(&g_cs_lock);
    net_log_printf("[clip_stream] Fin stream rc=%d bytes=%llu", rc, (unsigned long long)g_cs_write_pos);
    return NULL;
}

void psn_api_clip_stream_stop(void) {
    g_cs_stop = 1;
    if (g_cs_running) {
        pthread_join(g_cs_tid, NULL);
        g_cs_running = 0;
    }
    pthread_mutex_lock(&g_cs_lock);
    if (g_cs_urls) {
        for (int i = 0; i < g_cs_url_count; ++i) free(g_cs_urls[i]);
        free(g_cs_urls);
        g_cs_urls = NULL;
        g_cs_url_count = 0;
    }
    if (g_cs_seg_ms) { free(g_cs_seg_ms); g_cs_seg_ms = NULL; }
    if (g_cs_ring) { free(g_cs_ring); g_cs_ring = NULL; }
    g_cs_write_pos = g_cs_read_pos = 0;
    g_cs_duration_ms = 0;
    g_cs_start_seg = 0;
    g_cs_eof = 1;
    g_cs_err = 0;
    pthread_mutex_unlock(&g_cs_lock);
}

int psn_api_clip_stream_seek(uint64_t target_ms, uint64_t *out_actual_ms) {
    if (!g_cs_urls || g_cs_url_count <= 0 || !g_cs_seg_ms || !g_cs_ring) return -1;
    g_cs_stop = 1;
    if (g_cs_running) {
        pthread_join(g_cs_tid, NULL);
        g_cs_running = 0;
    }
    int pick = 0;
    for (int i = 0; i < g_cs_url_count; ++i) {
        if (g_cs_seg_ms[i] <= target_ms) pick = i;
        else break;
    }
    pthread_mutex_lock(&g_cs_lock);
    g_cs_start_seg = pick;
    g_cs_write_pos = 0;
    g_cs_read_pos = 0;
    g_cs_eof = 0;
    g_cs_err = 0;
    g_cs_stop = 0;
    uint64_t actual = g_cs_seg_ms[pick];
    pthread_mutex_unlock(&g_cs_lock);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
    int rc = pthread_create(&g_cs_tid, &attr, clip_stream_thread, NULL);
    pthread_attr_destroy(&attr);
    if (rc != 0) return -1;
    g_cs_running = 1;
    if (out_actual_ms) *out_actual_ms = actual;
    return 0;
}

int psn_api_clip_stream_start(const char *gid, const char *uid, uint64_t *out_duration_ms) {
    psn_api_clip_stream_stop();
    if (out_duration_ms) *out_duration_ms = 0;
    if (!gid || !*gid || !uid || !*uid) return -1;
    char *json = NULL; size_t jlen = 0;
    if (psn_api_get_ugc_json(gid, uid, &json, &jlen) != 0 || !json || strncmp(json, "{\"ok\":false", 11) == 0) {
        free(json);
        return -1;
    }
    char m3u8_url[2048] = "";
    const char *keys[2] = { "videoUrl", "streamingUrl" };
    for (int k = 0; k < 2 && !m3u8_url[0]; ++k) {
        char tmp[2048] = "";
        if (json_get_str(json, keys[k], tmp, sizeof(tmp)) && strstr(tmp, ".m3u8")) {
            snprintf(m3u8_url, sizeof(m3u8_url), "%s", tmp);
        }
    }
    free(json);
    if (!m3u8_url[0]) return -1;

    char cur[2048];
    if (strncmp(m3u8_url, "http://", 7) == 0) snprintf(cur, sizeof(cur), "https://%s", m3u8_url + 7);
    else snprintf(cur, sizeof(cur), "%s", m3u8_url);

    psn_http_response_t mr = {0};
    if (psn_http_request("GET", cur, NULL, NULL, 0, &mr) != 0 ||
        mr.status_code != 200 || !mr.body || strncmp(mr.body, "#EXTM3U", 7) != 0) {
        psn_http_free_response(&mr);
        return -1;
    }
    const char *qmark = strchr(cur, '?');
    const char *qs = qmark ? (qmark + 1) : "";
    size_t base_len = qmark ? (size_t)(qmark - cur) : strlen(cur);
    while (base_len > 0 && cur[base_len - 1] != '/') base_len--;
    char base_dir[1024];
    if (base_len >= sizeof(base_dir)) base_len = sizeof(base_dir) - 1;
    memcpy(base_dir, cur, base_len); base_dir[base_len] = '\0';

    char sub_body[16384];
    const char *seg_list = mr.body;
    if (strstr(mr.body, "#EXT-X-STREAM-INF") != NULL) {
        char vars[8][256]; int nvars = 0;
        const char *p = mr.body;
        while (*p && nvars < 8) {
            const char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p) : strlen(p);
            while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
            if (ll > 0 && p[0] != '#' && ll < sizeof(vars[0])) {
                memcpy(vars[nvars], p, ll); vars[nvars][ll] = '\0'; nvars++;
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (nvars == 0) { psn_http_free_response(&mr); return -1; }
        /* Pick 540p60 (var2, 4 Mbps) for crisp TV quality + smooth 60fps within PS5 BigApp heap */
        int pick = (nvars >= 3) ? 2 : (nvars - 1);
        net_log_printf("[clip_stream] master nvars=%d pick=%d (%s)", nvars, pick, vars[pick]);
        char sub_url[2048];
        if (strncmp(vars[pick], "http", 4) == 0) snprintf(sub_url, sizeof(sub_url), "%s", vars[pick]);
        else if (qs[0] && !strchr(vars[pick], '?')) snprintf(sub_url, sizeof(sub_url), "%s%s?%s", base_dir, vars[pick], qs);
        else snprintf(sub_url, sizeof(sub_url), "%s%s", base_dir, vars[pick]);
        psn_http_response_t sr = {0};
        if (psn_http_request("GET", sub_url, NULL, NULL, 0, &sr) != 0 ||
            sr.status_code != 200 || !sr.body || strncmp(sr.body, "#EXTM3U", 7) != 0) {
            psn_http_free_response(&sr); psn_http_free_response(&mr); return -1;
        }
        size_t cl = sr.body_len < sizeof(sub_body) - 1 ? sr.body_len : sizeof(sub_body) - 1;
        memcpy(sub_body, sr.body, cl); sub_body[cl] = '\0';
        psn_http_free_response(&sr);
        seg_list = sub_body;
    }

    const int kMaxSegs = 240;
    char **urls = (char **)calloc((size_t)kMaxSegs, sizeof(char *));
    uint64_t *seg_ms = (uint64_t *)calloc((size_t)kMaxSegs, sizeof(uint64_t));
    if (!urls || !seg_ms) { free(urls); free(seg_ms); psn_http_free_response(&mr); return -1; }
    int nsegs = 0;
    uint64_t cum_ms = 0;
    uint64_t next_dur_ms = 2000ULL;
    const char *p = seg_list;
    while (*p && nsegs < kMaxSegs) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
        if (ll > 8 && strncmp(p, "#EXTINF:", 8) == 0) {
            double dsec = strtod(p + 8, NULL);
            if (dsec > 0.05 && dsec < 60.0) next_dur_ms = (uint64_t)(dsec * 1000.0 + 0.5);
        } else if (ll > 0 && p[0] != '#' && ll < 512) {
            char sn[512], su[2048];
            memcpy(sn, p, ll); sn[ll] = '\0';
            if (strncmp(sn, "http", 4) == 0) snprintf(su, sizeof(su), "%s", sn);
            else if (qs[0] && !strchr(sn, '?')) snprintf(su, sizeof(su), "%s%s?%s", base_dir, sn, qs);
            else snprintf(su, sizeof(su), "%s%s", base_dir, sn);
            urls[nsegs] = strdup(su);
            if (urls[nsegs]) {
                seg_ms[nsegs] = cum_ms;
                cum_ms += next_dur_ms;
                nsegs++;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    psn_http_free_response(&mr);
    if (nsegs == 0) { free(urls); free(seg_ms); return -1; }

    uint8_t *ring = (uint8_t *)malloc(CLIP_RING_CAP);
    if (!ring) {
        for (int i = 0; i < nsegs; ++i) free(urls[i]);
        free(urls); free(seg_ms);
        return -1;
    }

    pthread_mutex_lock(&g_cs_lock);
    g_cs_ring = ring;
    g_cs_urls = urls;
    g_cs_seg_ms = seg_ms;
    g_cs_duration_ms = cum_ms;
    g_cs_url_count = nsegs;
    g_cs_start_seg = 0;
    g_cs_write_pos = 0;
    g_cs_read_pos = 0;
    g_cs_eof = 0;
    g_cs_err = 0;
    g_cs_stop = 0;
    pthread_mutex_unlock(&g_cs_lock);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
    if (pthread_create(&g_cs_tid, &attr, clip_stream_thread, NULL) == 0) {
        g_cs_running = 1;
        pthread_attr_destroy(&attr);
        if (out_duration_ms) *out_duration_ms = cum_ms;
        return 0;
    }
    pthread_attr_destroy(&attr);
    psn_api_clip_stream_stop();
    return -1;
}

size_t psn_api_clip_stream_read(uint8_t *out, size_t max_len, uint64_t *io_cursor, int *out_flags) {
    if (out_flags) *out_flags = 0;
    if (!out || !max_len || !io_cursor) return 0;
    pthread_mutex_lock(&g_cs_lock);
    if (!g_cs_ring) {
        if (out_flags) *out_flags = 1;
        pthread_mutex_unlock(&g_cs_lock);
        return 0;
    }
    uint64_t cur = *io_cursor;
    if (cur < g_cs_read_pos) cur = g_cs_read_pos;
    /* Only release ring bytes strictly BEFORE the caller's confirmed cursor so a retried HTTP read never loses bytes! */
    if (cur > g_cs_read_pos && cur <= g_cs_write_pos) g_cs_read_pos = cur;
    uint64_t avail = (g_cs_write_pos > cur) ? (g_cs_write_pos - cur) : 0ULL;
    size_t n = (avail < (uint64_t)max_len) ? (size_t)avail : max_len;
    /* Keep chunks aligned to 188-byte MPEG-TS packet boundary unless EOF */
    if (!g_cs_eof && n >= 188u) n -= (n % 188u);
    if (n > 0) {
        size_t pos = (size_t)(cur % CLIP_RING_CAP);
        size_t first = CLIP_RING_CAP - pos;
        if (first > n) first = n;
        memcpy(out, g_cs_ring + pos, first);
        if (n > first) memcpy(out + first, g_cs_ring, n - first);
        cur += n;
        *io_cursor = cur;
    }
    int flags = 0;
    if (g_cs_eof && cur >= g_cs_write_pos) {
        flags |= 1;
        g_cs_read_pos = g_cs_write_pos;
    }
    if (g_cs_err) flags |= 2;
    if (out_flags) *out_flags = flags;
    pthread_mutex_unlock(&g_cs_lock);
    return n;
}

int psn_api_get_friends_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);

    psn_http_response_t fr;
    if (psn_authed_req("GET",
                       "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends?limit=200",
                       NULL, NULL, &fr) != 0 || fr.status_code != 200 || !fr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "friends HTTP %d %s", fr.status_code, fr.error);
        net_log_printf("[psn] friends err %d: %.180s", fr.status_code, fr.body ? fr.body : "");
        psn_http_free_response(&fr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char (*ids)[32] = calloc(200, sizeof(*ids));
    if (!ids) {
        psn_http_free_response(&fr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    int total_ids = 0;
    const char *arr = strstr(fr.body, "\"friends\"");
    if (arr) {
        const char *p = strchr(arr, '[');
        while (p && *p && *p != ']' && total_ids < 200) {
            if (*p == '"') {
                p++;
                size_t k = 0;
                while (*p && *p != '"' && k + 1 < sizeof(ids[0])) ids[total_ids][k++] = *p++;
                ids[total_ids][k] = '\0';
                if (k > 0) total_ids++;
            }
            if (*p) p++;
        }
    }
    psn_http_free_response(&fr);
    net_log_printf("[psn] friends total_ids=%d", total_ids);

    size_t cap = 65536u;
    char *json = (char *)malloc(cap);
    char (*online_ids)[64] = calloc(50, sizeof(*online_ids));
    char (*avatar_urls)[256] = calloc(50, sizeof(*avatar_urls));
    char (*st_list)[32] = calloc(50, sizeof(*st_list));
    char (*plat_list)[32] = calloc(50, sizeof(*plat_list));
    char (*game_list)[128] = calloc(50, sizeof(*game_list));
    if (!json || !online_ids || !avatar_urls || !st_list || !plat_list || !game_list) {
        free(json); free(online_ids); free(avatar_urls);
        free(st_list); free(plat_list); free(game_list); free(ids);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    size_t pos = 0;
    pos += (size_t)snprintf(json, cap, "{\"ok\":true,\"friends\":[");

    memset(avatar_index,0,sizeof(avatar_index));
    snprintf(avatar_owner,sizeof(avatar_owner),"%s",g_account_id);
    int emitted = 0;
    for (int base = 0; base < total_ids; base += 50) {
        int count = total_ids - base;
        if (count > 50) count = 50;

        char csv[1800];
        size_t cpos = 0;
        for (int i = 0; i < count; ++i) {
            cpos += (size_t)snprintf(csv + cpos, sizeof(csv) - cpos, "%s%s", (i > 0) ? "," : "", ids[base + i]);
        }
        char purl[3072], surl[3072];
        snprintf(purl, sizeof(purl),
                 "https://m.np.playstation.com/api/userProfile/v1/internal/users/profiles?accountIds=%s", csv);
        snprintf(surl, sizeof(surl),
                 "https://m.np.playstation.com/api/userProfile/v2/internal/users/basicPresences?accountIds=%s&platforms=PS4,PS5,MOBILE_APP,PSPC&type=primary&withOwnGameTitleInfo=true",
                 csv);

        psn_http_response_t pr, sr;
        (void)psn_authed_req("GET", purl, NULL, NULL, &pr);
        (void)psn_authed_req("GET", surl, NULL, NULL, &sr);



        /* Preferir accountId. Solo usar la posición si falta en el perfil. */
        memset(online_ids, 0, 50u * sizeof(*online_ids));
        memset(avatar_urls, 0, 50u * sizeof(*avatar_urls));
        if (pr.status_code == 200 && pr.body) {
            const char *pa = strstr(pr.body, "\"profiles\"");
            const char *pp = pa ? strchr(pa, '[') : NULL;
            int idx = 0;
            while (pp && *pp && *pp != ']' && idx < count) {
                if (*pp == '{') {
                    int depth = 0, in_str = 0;
                    const char *start = pp, *end = pp;
                    while (*end) {
                        if (*end == '"' && (end == start || end[-1] != '\\')) in_str = !in_str;
                        else if (!in_str) {
                            if (*end == '{') depth++;
                            else if (*end == '}' && --depth == 0) { end++; break; }
                        }
                        end++;
                    }
                    size_t olen = (size_t)(end - start);
                    char *obj = (char *)malloc(olen + 1u);
                    if (obj) {
                        memcpy(obj, start, olen);
                        obj[olen] = '\0';
                        int dest=idx;
                        char aid[32]={0};
                        if(json_get_str(obj,"accountId",aid,sizeof(aid)) && aid[0]) {
                            for(dest=0;dest<count && strcmp(aid,ids[base+dest]);++dest) {}
                        }
                        if(dest<count) {
                            (void)json_get_str(obj, "onlineId", online_ids[dest], sizeof(online_ids[dest]));
                            const char *av = strstr(obj, "\"avatars\"");
                            if (av) {
                                const char *m = strstr(av, "\"m\"");
                                const char *u = m ? strstr(m, "\"url\"") : strstr(av, "\"url\"");
                                if (!u) u = strstr(av, "\"url\"");
                                if (u) {
                                    (void)json_get_str(u, "url", avatar_urls[dest], sizeof(avatar_urls[dest]));
                                    if (strncmp(avatar_urls[dest], "http://", 7) == 0) {
                                        char tmp[256];
                                        snprintf(tmp, sizeof(tmp), "https://%s", avatar_urls[dest] + 7);
                                        snprintf(avatar_urls[dest], sizeof(avatar_urls[dest]), "%s", tmp);
                                    }
                                }
                            }
                        }
                        free(obj);
                    }
                    idx++;
                    pp = end;
                } else {
                    pp++;
                }
            }
        }

        /* Parsear basicPresences[] por límites de cada objeto { ... } */
        memset(st_list, 0, 50u * sizeof(*st_list));
        memset(plat_list, 0, 50u * sizeof(*plat_list));
        memset(game_list, 0, 50u * sizeof(*game_list));

        if (sr.status_code == 200 && sr.body) {
            const char *bp = strstr(sr.body, "\"basicPresences\"");
            const char *p = bp ? strchr(bp, '[') : NULL;
            while (p && *p && *p != ']') {
                if (*p == '{') {
                    int depth = 0, in_str = 0;
                    const char *start = p;
                    const char *end = p;
                    while (*end) {
                        if (*end == '"' && (end == start || end[-1] != '\\')) in_str = !in_str;
                        else if (!in_str) {
                            if (*end == '{') depth++;
                            else if (*end == '}' && --depth == 0) { end++; break; }
                        }
                        end++;
                    }
                    size_t olen = (size_t)(end - start);
                    char *obj = (char *)malloc(olen + 1u);
                    if (obj) {
                        memcpy(obj, start, olen);
                        obj[olen] = '\0';
                        char acc[32] = "";
                        if (json_get_str(obj, "accountId", acc, sizeof(acc))) {
                            for (int i = 0; i < count; ++i) {
                                if (strcmp(ids[base + i], acc) == 0) {
                                    char avail[32] = "";
                                    (void)json_get_str(obj, "onlineStatus", st_list[i], sizeof(st_list[i]));
                                    (void)json_get_str(obj, "platform", plat_list[i], sizeof(plat_list[i]));
                                    (void)json_get_str(obj, "titleName", game_list[i], sizeof(game_list[i]));
                                    (void)json_get_str(obj, "availability", avail, sizeof(avail));
                                    if (strcmp(plat_list[i], "MOBILE_APP") == 0) {
                                        snprintf(plat_list[i], sizeof(plat_list[i]), "PS App");
                                    } else if (strcmp(plat_list[i], "PSPC") == 0) {
                                        snprintf(plat_list[i], sizeof(plat_list[i]), "PC");
                                    }
                                    if (strcmp(st_list[i], "online") != 0 && strcmp(avail, "availableToPlay") == 0) {
                                        snprintf(st_list[i], sizeof(st_list[i]), "online");
                                        if (!plat_list[i][0] || strcmp(plat_list[i], "ps4") == 0 || strcmp(plat_list[i], "ps5") == 0) {
                                            snprintf(plat_list[i], sizeof(plat_list[i]), "PS App");
                                        }
                                    }
                                    break;
                                }
                            }
                        }
                        free(obj);
                    }
                    p = end;
                } else {
                    p++;
                }
            }
        } else {
            net_log_printf("[psn] basicPresences HTTP %d", sr.status_code);
        }

        for (int i = 0; i < count && pos + 1400 < cap; ++i) {
            if(media_cdn(avatar_urls[i])) {
                snprintf(avatar_index[base+i].id,32,"%s",ids[base+i]);
                snprintf(avatar_index[base+i].url,256,"%s",avatar_urls[i]);
            }
            if (emitted > 0) json[pos++] = ',';
            pos += (size_t)snprintf(json + pos, cap - pos, "{\"accountId\":\"%s\",\"onlineId\":", ids[base + i]);
            append_json_escaped(json, cap, &pos, online_ids[i][0] ? online_ids[i] : ids[base + i]);
            pos += (size_t)snprintf(json + pos, cap - pos, ",\"avatarUrl\":");
            append_json_escaped(json, cap, &pos, avatar_urls[i]);
            pos += (size_t)snprintf(json + pos, cap - pos, ",\"onlineStatus\":");
            append_json_escaped(json, cap, &pos, st_list[i]);
            pos += (size_t)snprintf(json + pos, cap - pos, ",\"platform\":");
            append_json_escaped(json, cap, &pos, plat_list[i]);
            pos += (size_t)snprintf(json + pos, cap - pos, ",\"gameTitle\":");
            append_json_escaped(json, cap, &pos, game_list[i]);
            pos += (size_t)snprintf(json + pos, cap - pos, "}");
            emitted++;
        }

        psn_http_free_response(&pr);
        psn_http_free_response(&sr);
    }

    free(online_ids);
    free(avatar_urls);
    free(st_list);
    free(plat_list);
    free(game_list);
    free(ids);

    pos += (size_t)snprintf(json + pos, cap - pos, "]}");
    if (pos < sizeof(g_friends_cache)) {
        pthread_mutex_lock(&g_vm_lock);
        memcpy(g_friends_cache, json, pos + 1u);
        g_friends_cache_len = pos;
        g_friends_cache_ts = time(NULL);
        pthread_mutex_unlock(&g_vm_lock);
    }
    *out_json = json;
    *out_len = pos;
    pthread_mutex_unlock(&g_psn_lock);
    return 0;
}

int psn_api_get_friends_cached_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    time_t now = time(NULL);
    pthread_mutex_lock(&g_vm_lock);
    if (g_friends_cache_len > 0 && g_friends_cache_ts > 0 && (now - g_friends_cache_ts) < 180) {
        char *copy = (char *)malloc(g_friends_cache_len + 1u);
        if (copy) {
            memcpy(copy, g_friends_cache, g_friends_cache_len + 1u);
            *out_json = copy;
            *out_len = g_friends_cache_len;
            pthread_mutex_unlock(&g_vm_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_vm_lock);
    /* Never block the UI thread on cold boot: wake monitor thread and return empty fast */
    g_push_wakeup = 1;
    const char *empty = "{\"ok\":true,\"friends\":[]}";
    *out_len = strlen(empty);
    *out_json = strdup(empty);
    return (*out_json) ? 0 : -1;
}

int psn_api_get_friend_requests_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);

    psn_http_response_t rr;
    if (psn_authed_req("GET",
                       "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/receivedRequests?limit=50",
                       NULL, NULL, &rr) != 0 || rr.status_code != 200 || !rr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "friendReqs HTTP %d %s", rr.status_code, rr.error);
        net_log_printf("[psn] freq err %d: %.180s", rr.status_code, rr.body ? rr.body : "");
        psn_http_free_response(&rr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    net_log_printf("[psn] freq status=%d body=%.160s", rr.status_code, rr.body);

    char (*ids)[32] = calloc(50, sizeof(*ids));
    if (!ids) {
        psn_http_free_response(&rr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    int total_ids = 0;
    const char *arr = strstr(rr.body, "\"receivedRequests\"");
    if (arr) {
        const char *cur = strchr(arr, '[');
        while (cur && *cur && *cur != ']' && total_ids < 50) {
            const char *ak = strstr(cur, "\"accountId\"");
            if (!ak) break;
            char tmp_id[32] = "";
            if (json_get_str(ak, "accountId", tmp_id, sizeof(tmp_id)) && tmp_id[0]) {
                snprintf(ids[total_ids++], 32, "%s", tmp_id);
            }
            cur = ak + 11;
        }
    }
    psn_http_free_response(&rr);

    size_t cap = 32768u;
    char *json = (char *)malloc(cap);
    if (!json) {
        free(ids);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    size_t pos = (size_t)snprintf(json, cap, "{\"ok\":true,\"requests\":[");

    if (total_ids > 0) {
        char csv[1800];
        size_t cpos = 0;
        for (int i = 0; i < total_ids; ++i) {
            cpos += (size_t)snprintf(csv + cpos, sizeof(csv) - cpos, "%s%s", (i > 0) ? "," : "", ids[i]);
        }
        char purl[3072];
        snprintf(purl, sizeof(purl),
                 "https://m.np.playstation.com/api/userProfile/v1/internal/users/profiles?accountIds=%s", csv);
        psn_http_response_t pr;
        char (*online_ids)[64] = calloc(50, sizeof(*online_ids));
        char (*avatar_urls)[256] = calloc(50, sizeof(*avatar_urls));
        if (online_ids && avatar_urls && psn_authed_req("GET", purl, NULL, NULL, &pr) == 0 &&
            pr.status_code == 200 && pr.body) {
            const char *pa = strstr(pr.body, "\"profiles\"");
            const char *cur = pa ? strchr(pa, '[') : NULL;
            for (int i = 0; cur && i < total_ids; ++i) {
                const char *obj = strchr(cur, '{');
                if (!obj) break;
                const char *nxt = strstr(obj + 1, "\"onlineId\"");
                if (!nxt) break;
                (void)json_get_str(obj, "onlineId", online_ids[i], sizeof(online_ids[i]));
                const char *av = strstr(obj, "\"avatarUrl\"");
                const char *next_prof = strstr(obj + 1, "\"onlineId\"");
                if (av && (!next_prof || av < next_prof || strstr(next_prof + 10, "\"onlineId\""))) {
                    (void)json_get_str(av, "avatarUrl", avatar_urls[i], sizeof(avatar_urls[i]));
                }
                cur = nxt + 10;
            }
        }
        psn_http_free_response(&pr);
        for (int i = 0; i < total_ids; ++i) {
            if (pos + 512 >= cap) break;
            pos += (size_t)snprintf(json + pos, cap - pos,
                                    "%s{\"accountId\":\"%s\",\"onlineId\":\"%s\",\"avatarUrl\":\"%s\"}",
                                    (i > 0) ? "," : "", ids[i],
                                    (online_ids && online_ids[i][0]) ? online_ids[i] : ids[i],
                                    avatar_urls ? avatar_urls[i] : "");
        }
        free(online_ids);
        free(avatar_urls);
    }

    free(ids);
    snprintf(json + pos, cap - pos, "]}");
    *out_json = json;
    *out_len = strlen(json);
    pthread_mutex_unlock(&g_psn_lock);
    return 0;
}

int psn_api_accept_friend_request(const char *account_id) {
    if (!account_id || !account_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/%s", account_id);
    psn_http_response_t r;
    int rc = psn_authed_req("PUT", url, NULL, "{}", &r);
    if (rc != 0 || r.status_code == 404 || r.status_code == 405) {
        psn_http_free_response(&r);
        rc = psn_authed_req("POST", url, NULL, "{}", &r);
    }
    net_log_printf("[psn] acceptFriend %s status=%d body=%.120s",
                   account_id, r.status_code, r.body ? r.body : "");
    int ok = (rc == 0 && r.status_code >= 200 && r.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "acceptFriend HTTP %d %s", r.status_code, r.error);
    psn_http_free_response(&r);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_decline_friend_request(const char *account_id) {
    if (!account_id || !account_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/receivedRequests/%s",
             account_id);
    psn_http_response_t r;
    int rc = psn_authed_req("DELETE", url, NULL, NULL, &r);
    net_log_printf("[psn] declineFriend %s status=%d", account_id, r.status_code);
    int ok = (rc == 0 && r.status_code >= 200 && r.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "declineFriend HTTP %d %s", r.status_code, r.error);
    psn_http_free_response(&r);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

static int is_all_digits(const char *s) {
    if (!s || !s[0]) return 0;
    for (size_t i = 0; s[i]; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
    }
    return 1;
}

static int lookup_account_id_locked(const char *online_id, char *out_aid, size_t cap) {
    if (!online_id || !online_id[0] || !out_aid || cap == 0) return -1;
    char enc[128];
    if (psn_url_encode(online_id, enc, sizeof(enc)) != 0) return -1;
    char url[384];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/%s/profile2", enc);
    psn_http_response_t r;
    int rc = psn_authed_req("GET", url, NULL, NULL, &r);
    if (rc == 0 && r.status_code == 200 && r.body) {
        if (json_get_str(r.body, "accountId", out_aid, cap) && out_aid[0]) {
            psn_http_free_response(&r);
            return 0;
        }
    }
    snprintf(g_last_error, sizeof(g_last_error), "lookup HTTP %d", r.status_code);
    psn_http_free_response(&r);
    return -1;
}

int psn_api_send_friend_request(const char *id_or_online_id) {
    if (!id_or_online_id || !id_or_online_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char aid[64] = "";
    if (is_all_digits(id_or_online_id)) {
        snprintf(aid, sizeof(aid), "%s", id_or_online_id);
    } else if (lookup_account_id_locked(id_or_online_id, aid, sizeof(aid)) != 0) {
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    char url[320];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/%s/requests",
             aid);
    psn_http_response_t r;
    int rc = psn_authed_req("POST", url, NULL, "{}", &r);
    if (rc != 0 || r.status_code == 404 || r.status_code == 405) {
        psn_http_free_response(&r);
        snprintf(url, sizeof(url),
                 "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/%s",
                 aid);
        rc = psn_authed_req("POST", url, NULL, "{}", &r);
    }
    net_log_printf("[psn] addFriend %s status=%d", aid, r.status_code);
    int ok = (rc == 0 && r.status_code >= 200 && r.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "addFriend HTTP %d %s", r.status_code, r.error);
    psn_http_free_response(&r);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_remove_friend(const char *account_id) {
    if (!account_id || !is_all_digits(account_id)) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/friends/%s",
             account_id);
    psn_http_response_t r;
    int rc = psn_authed_req("DELETE", url, NULL, NULL, &r);
    net_log_printf("[psn] removeFriend %s status=%d", account_id, r.status_code);
    int ok = (rc == 0 && r.status_code >= 200 && r.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "removeFriend HTTP %d %s", r.status_code, r.error);
    if (ok) { pthread_mutex_lock(&g_vm_lock); g_friends_cache_ts = 0; pthread_mutex_unlock(&g_vm_lock); }
    psn_http_free_response(&r);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_block_user(const char *account_id) {
    if (!account_id || !is_all_digits(account_id)) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/me/blocks/%s",
             account_id);
    psn_http_response_t r;
    int rc = psn_authed_req("POST", url, NULL, "{}", &r);
    net_log_printf("[psn] blockUser %s status=%d", account_id, r.status_code);
    int ok = (rc == 0 && r.status_code >= 200 && r.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "blockUser HTTP %d %s", r.status_code, r.error);
    if (ok) { pthread_mutex_lock(&g_vm_lock); g_friends_cache_ts = 0; pthread_mutex_unlock(&g_vm_lock); }
    psn_http_free_response(&r);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_get_profile_json(const char *account_id, char **out_json, size_t *out_len) {
    if (!account_id || !is_all_digits(account_id) || !out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char purl[256], turl[256];
    snprintf(purl, sizeof(purl),
             "https://m.np.playstation.com/api/userProfile/v1/internal/users/%s/profiles",
             account_id);
    snprintf(turl, sizeof(turl),
             "https://m.np.playstation.com/api/trophy/v1/users/%s/trophySummary",
             account_id);
    psn_http_response_t pr, tr;
    memset(&tr, 0, sizeof(tr));
    if (psn_authed_req("GET", purl, NULL, NULL, &pr) != 0 || pr.status_code != 200 || !pr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "profile HTTP %d %s", pr.status_code, pr.error);
        psn_http_free_response(&pr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    int tok = (psn_authed_req("GET", turl, NULL, NULL, &tr) == 0 && tr.status_code == 200 && tr.body);
    const char *tjson = tok ? tr.body : "null";
    size_t cap = pr.body_len + strlen(tjson) + 64u;
    char *res = (char *)malloc(cap);
    if (res) {
        int n = snprintf(res, cap, "{\"ok\":true,\"profile\":%s,\"trophies\":%s}", pr.body, tjson);
        *out_json = res;
        *out_len = (n > 0) ? (size_t)n : 0;
    }
    psn_http_free_response(&pr);
    psn_http_free_response(&tr);
    pthread_mutex_unlock(&g_psn_lock);
    return res ? 0 : -1;
}

int psn_api_get_messages_json(const char *group_id, const char *thread_id, char **out_json, size_t *out_len) {
    if (!group_id || !group_id[0] || !thread_id || !thread_id[0] || !out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[512];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/groups/%s/threads/%s/messages?limit=40",
             group_id, thread_id);
    psn_http_response_t mr;
    if (psn_authed_req("GET", url, NULL, NULL, &mr) != 0 || mr.status_code != 200 || !mr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "messages HTTP %d %s", mr.status_code, mr.error);
        psn_http_free_response(&mr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    *out_json = mr.body;
    *out_len = mr.body_len;
    mr.body = NULL;
    psn_http_free_response(&mr);
    pthread_mutex_unlock(&g_psn_lock);
    return 0;
}

static const char *sniff_media_ctype(const uint8_t *buf, size_t len) {
    if (len >= 8 && buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G') return "image/png";
    if (len >= 3 && buf[0] == 0xff && buf[1] == 0xd8 && buf[2] == 0xff) return "image/jpeg";
    if (len >= 4 && buf[0] == 'G' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == '8') return "image/gif";
    if (len >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WEBP", 4) == 0) return "image/webp";
    if (len >= 8 && memcmp(buf + 4, "ftyp", 4) == 0) return "video/mp4";
    if (len >= 4 && memcmp(buf, "OggS", 4) == 0) return "audio/ogg";
    return "application/octet-stream";
}

int psn_api_get_group_resource(const char *group_id, const char *resource_id,
                               uint8_t **out_buf, size_t *out_len,
                               char *ctype_out, size_t ctype_cap) {
    if (!group_id || !group_id[0] || !resource_id || !resource_id[0] || !out_buf || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[512];
    const char *fmts[2] = {
        "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/groups/%s/resources/%s",
        "https://m.np.playstation.com/api/gamingLoungeGroups/v1/groups/%s/resources/%s"
    };
    int last_status = 0;
    int media_status = 502;
    *out_buf=NULL;
    *out_len=0;
    size_t last_len = 0;
    char last_err[96] = "";
    for (int i = 0; i < 2; ++i) {
        snprintf(url, sizeof(url), fmts[i], group_id, resource_id);
        psn_http_response_t mr;
        const int request=psn_authed_req_accept("GET",url,NULL,NULL,
            "image/*, video/mp4, audio/ogg, application/octet-stream", &mr);
        EVENT("group_media_http",request? -1 : mr.status_code);
        if (!request && mr.status_code==200 && mr.body && mr.body_len>0) {
            const char *type=sniff_media_ctype((const uint8_t *)mr.body,mr.body_len);
            if(!strcmp(type,"application/octet-stream")){
                EVENT("group_media_format",1);
                psn_http_free_response(&mr);
                media_status=415;
                continue;
            }
            *out_buf = (uint8_t *)mr.body;
            *out_len = mr.body_len;
            if (ctype_out && ctype_cap > 0) {
                snprintf(ctype_out, ctype_cap, "%s", type);
            }
            mr.body = NULL;
            psn_http_free_response(&mr);
            pthread_mutex_unlock(&g_psn_lock);
            return 0;
        }
        last_status = mr.status_code;
        if(media_status!=415 && (last_status==401 || last_status==403 || last_status==404 || last_status==429))
            media_status=last_status;
        last_len = mr.body_len;
        snprintf(last_err, sizeof(last_err), "%s", mr.error);
        psn_http_free_response(&mr);
    }
    snprintf(g_last_error, sizeof(g_last_error), "media HTTP %d len=%zu %s", last_status, last_len, last_err);
    pthread_mutex_unlock(&g_psn_lock);
    return media_status;
}

int psn_api_get_ugc_json(const char *group_id, const char *ugc_id, char **out_json, size_t *out_len) {
    (void)group_id;
    if (!ugc_id || !ugc_id[0] || !out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[512];
    int last_status = 0;

    /* 1. Direct gameMediaService v2 URL endpoint (works for cloud captures & shared video clips) */
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/gameMediaService/v2/c2s/ugc/%s/url", ugc_id);
    psn_http_response_t mr;
    if (psn_authed_req("GET", url, NULL, NULL, &mr) == 0 && mr.status_code == 200 && mr.body && mr.body_len > 2) {
        *out_json = mr.body;
        *out_len = mr.body_len;
        mr.body = NULL;
        psn_http_free_response(&mr);
        pthread_mutex_unlock(&g_psn_lock);
        return 0;
    }
    last_status = mr.status_code;
    psn_http_free_response(&mr);

    /* 2. Lookup content metadata by ugcIds -> resolve internal id -> /ugc/{id}/url */
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/gameMediaService/v2/c2s/content?fields=title,sceTitleName,transcodeStatus&ugcIds=%s",
             ugc_id);
    psn_http_response_t cr;
    if (psn_authed_req("GET", url, NULL, NULL, &cr) == 0 && cr.status_code == 200 && cr.body && cr.body_len > 2) {
        char internal_id[128] = "";
        if (json_get_str(cr.body, "id", internal_id, sizeof(internal_id)) && internal_id[0] &&
            strcmp(internal_id, ugc_id) != 0) {
            psn_http_free_response(&cr);
            snprintf(url, sizeof(url),
                     "https://m.np.playstation.com/api/gameMediaService/v2/c2s/ugc/%s/url", internal_id);
            psn_http_response_t mr2;
            if (psn_authed_req("GET", url, NULL, NULL, &mr2) == 0 && mr2.status_code == 200 && mr2.body && mr2.body_len > 2) {
                *out_json = mr2.body;
                *out_len = mr2.body_len;
                mr2.body = NULL;
                psn_http_free_response(&mr2);
                pthread_mutex_unlock(&g_psn_lock);
                return 0;
            }
            last_status = mr2.status_code;
            psn_http_free_response(&mr2);
        } else {
            /* Return content metadata directly if it already embeds URLs */
            *out_json = cr.body;
            *out_len = cr.body_len;
            cr.body = NULL;
            psn_http_free_response(&cr);
            pthread_mutex_unlock(&g_psn_lock);
            return 0;
        }
    } else {
        if (cr.status_code) last_status = cr.status_code;
        psn_http_free_response(&cr);
    }

    snprintf(g_last_error, sizeof(g_last_error), "Clip no disponible (HTTP %d)", last_status);
    static const char empty_diag[] = "{\"ok\":false,\"reason\":\"ugc_unavailable\"}";
    size_t len = strlen(empty_diag);
    char *res = (char *)malloc(len + 1);
    if (res) {
        memcpy(res, empty_diag, len + 1);
        *out_json = res;
        *out_len = len;
    }
    pthread_mutex_unlock(&g_psn_lock);
    return res ? 0 : -1;
}

int psn_api_send_sticker(const char *group_id, const char *thread_id,
                         const char *package_id, const char *number,
                         const char *manifest_url, const char *image_url) {
    if (!group_id || !group_id[0] || !thread_id || !thread_id[0] ||
        !package_id || !package_id[0] || !number || !number[0] ||
        !manifest_url || !manifest_url[0] || !image_url || !image_url[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[512], body[1536];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/gamingLoungeGroups/v1/groups/%s/threads/%s/messages",
             group_id, thread_id);
    size_t pos = 0;
    pos += (size_t)snprintf(body + pos, sizeof(body) - pos,
                            "{\"messageType\":1013,\"messageDetail\":{\"stickerMessageDetail\":{\"type\":\"preset\",\"packageId\":");
    append_json_escaped(body, sizeof(body), &pos, package_id);
    pos += (size_t)snprintf(body + pos, sizeof(body) - pos, ",\"number\":");
    append_json_escaped(body, sizeof(body), &pos, number);
    pos += (size_t)snprintf(body + pos, sizeof(body) - pos, ",\"manifestFileUrl\":");
    append_json_escaped(body, sizeof(body), &pos, manifest_url);
    pos += (size_t)snprintf(body + pos, sizeof(body) - pos, ",\"imageUrl\":");
    append_json_escaped(body, sizeof(body), &pos, image_url);
    snprintf(body + pos, sizeof(body) - pos, "}}}");

    psn_http_response_t sr;
    int rc = psn_authed_req("POST", url, NULL, body, &sr);
    int ok = (rc == 0 && sr.status_code >= 200 && sr.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "sendSticker HTTP %d %s", sr.status_code, sr.error);
    psn_http_free_response(&sr);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_send_message(const char *group_id, const char *thread_id, const char *text) {
    if (!group_id || !group_id[0] || !thread_id || !thread_id[0] || !text || !text[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[512], body[2048];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/gamingLoungeGroups/v1/groups/%s/threads/%s/messages",
             group_id, thread_id);
    size_t pos = (size_t)snprintf(body, sizeof(body), "{\"messageType\":1,\"body\":");
    append_json_escaped(body, sizeof(body), &pos, text);
    snprintf(body + pos, sizeof(body) - pos, "}");

    psn_http_response_t sr;
    int rc = psn_authed_req("POST", url, NULL, body, &sr);
    int ok = (rc == 0 && sr.status_code >= 200 && sr.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "sendMessage HTTP %d %s", sr.status_code, sr.error);
    psn_http_free_response(&sr);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_open_dm(const char *account_id, char *out_gid, size_t gcap, char *out_tid, size_t tcap) {
    if (!account_id || !account_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char body[256];
    snprintf(body, sizeof(body), "{\"invitees\":[{\"accountId\":\"%s\"}]}", account_id);
    psn_http_response_t dr;
    int rc = psn_authed_req("POST",
                            "https://m.np.playstation.com/api/gamingLoungeGroups/v1/groups",
                            NULL, body, &dr);
    int ok = (rc == 0 && dr.status_code >= 200 && dr.status_code < 300 && dr.body);
    if (ok) {
        if (out_gid && gcap > 0) (void)json_get_str(dr.body, "groupId", out_gid, gcap);
        if (out_tid && tcap > 0) (void)json_get_str(dr.body, "threadId", out_tid, tcap);
    } else {
        snprintf(g_last_error, sizeof(g_last_error), "openDM HTTP %d %s", dr.status_code, dr.error);
    }
    psn_http_free_response(&dr);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

static void record_known_group_locked(const char *gid, const char *tid, int fav, int unread);

int psn_api_get_groups_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    pthread_mutex_lock(&g_psn_lock);

    psn_http_response_t gr;
    if (psn_authed_req("GET",
                       "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/groups"
                       "?includeFields=groupName,groupIcon,members,mainThread,joinedTimestamp,"
                       "modifiedTimestamp,isFavorite,existsNewArrival,notificationSetting,readReceipts"
                       "&limit=50&offset=0",
                       NULL, NULL, &gr) != 0 || gr.status_code != 200 || !gr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "groups HTTP %d %s", gr.status_code, gr.error);
        net_log_printf("[psn] groups err %d: %.180s", gr.status_code, gr.body ? gr.body : "");
        psn_http_free_response(&gr);

        /* Refresh active party member snapshot in background (consumed instantly by Tab 2 UI with zero freeze!) */
        if (g_voice_party_id[0]) {
            char shdr[160];
            snprintf(shdr, sizeof(shdr), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", g_voice_party_id);
            psn_http_response_t pr;
            if (psn_authed_req("GET",
                               "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3",
                               shdr, NULL, &pr) == 0 && pr.status_code == 200 && pr.body &&
                pr.body_len < sizeof(g_voice_party_cache)) {
                pthread_mutex_lock(&g_vm_lock);
                memcpy(g_voice_party_cache, pr.body, pr.body_len);
                g_voice_party_cache[pr.body_len] = '\0';
                g_voice_party_cache_len = pr.body_len;
                pthread_mutex_unlock(&g_vm_lock);
            }
            psn_http_free_response(&pr);
        }
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    size_t cap = 65536u;
    char *json = (char *)malloc(cap);
    if (!json) {
        psn_http_free_response(&gr);

        /* Refresh active party member snapshot in background (consumed instantly by Tab 2 UI with zero freeze!) */
        if (g_voice_party_id[0]) {
            char shdr[160];
            snprintf(shdr, sizeof(shdr), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", g_voice_party_id);
            psn_http_response_t pr;
            if (psn_authed_req("GET",
                               "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3",
                               shdr, NULL, &pr) == 0 && pr.status_code == 200 && pr.body &&
                pr.body_len < sizeof(g_voice_party_cache)) {
                pthread_mutex_lock(&g_vm_lock);
                memcpy(g_voice_party_cache, pr.body, pr.body_len);
                g_voice_party_cache[pr.body_len] = '\0';
                g_voice_party_cache_len = pr.body_len;
                pthread_mutex_unlock(&g_vm_lock);
            }
            psn_http_free_response(&pr);
        }
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    size_t pos = 0;
    pos += (size_t)snprintf(json, cap, "{\"ok\":true,\"groups\":[");

    const char *ga = strstr(gr.body, "\"groups\"");
    const char *p = ga ? strchr(ga, '[') : NULL;
    int emitted = 0;
    if (p) {
        extern int g_known_group_count; /* same TU */
        g_known_group_count = 0;
    }

    while (p && *p && *p != ']' && pos + 512 < cap) {
        if (*p == '{') {
            int depth = 0, in_str = 0;
            const char *start = p, *end = p;
            while (*end) {
                if (*end == '"' && (end == start || end[-1] != '\\')) in_str = !in_str;
                else if (!in_str) {
                    if (*end == '{') depth++;
                    else if (*end == '}' && --depth == 0) { end++; break; }
                }
                end++;
            }
            size_t olen = (size_t)(end - start);
            char *obj = (char *)malloc(olen + 1u);
            if (obj) {
                memcpy(obj, start, olen);
                obj[olen] = '\0';
                char gid[96] = "", tid[96] = "", gname[128] = "";
                int is_fav = (strstr(obj, "\"isFavorite\":true") != NULL ||
                              strstr(obj, "\"isFavorite\": true") != NULL) ? 1 : 0;
                int unread = (strstr(obj, "\"existsNewArrival\":true") != NULL ||
                              strstr(obj, "\"existsNewArrival\": true") != NULL) ? 1 : 0;
                (void)json_get_str(obj, "groupId", gid, sizeof(gid));
                const char *mt = strstr(obj, "\"mainThread\"");
                if (mt) (void)json_get_str(mt, "threadId", tid, sizeof(tid));
                const char *gn = strstr(obj, "\"groupName\"");
                if (gn) {
                    if (!json_get_str(gn, "value", gname, sizeof(gname))) {
                        (void)json_get_str(obj, "groupName", gname, sizeof(gname));
                    }
                }

                if (gid[0] != '\0') {
                    record_known_group_locked(gid, tid, is_fav, unread);
                    if (emitted > 0) json[pos++] = ',';
                    pos += (size_t)snprintf(json + pos, cap - pos,
                                            "{\"groupId\":\"%s\",\"threadId\":\"%s\",\"name\":", gid, tid);
                    append_json_escaped(json, cap, &pos, gname);
                    pos += (size_t)snprintf(json + pos, cap - pos,
                                            ",\"isFavorite\":%s,\"unread\":%s,\"members\":[",
                                            is_fav ? "true" : "false", unread ? "true" : "false");

                    const char *ma = strstr(obj, "\"members\"");
                    const char *mp = ma ? strchr(ma, '[') : NULL;
                    int mcnt = 0;
                    while (mp && *mp && *mp != ']' && pos + 128 < cap) {
                        if (*mp == '{') {
                            int md = 0, ms = 0;
                            const char *mstart = mp, *mend = mp;
                            while (*mend) {
                                if (*mend == '"' && (mend == mstart || mend[-1] != '\\')) ms = !ms;
                                else if (!ms) {
                                    if (*mend == '{') md++;
                                    else if (*mend == '}' && --md == 0) { mend++; break; }
                                }
                                mend++;
                            }
                            size_t mlen = (size_t)(mend - mstart);
                            char *mobj = (char *)malloc(mlen + 1u);
                            if (mobj) {
                                memcpy(mobj, mstart, mlen);
                                mobj[mlen] = '\0';
                                char oid[64] = "", aid[32] = "";
                                (void)json_get_str(mobj, "accountId", aid, sizeof(aid));
                                (void)json_get_str(mobj, "onlineId", oid, sizeof(oid));
                                if (oid[0] || aid[0]) {
                                    if (mcnt > 0) json[pos++] = ',';
                                    pos += (size_t)snprintf(json + pos, cap - pos, "{\"accountId\":\"%s\",\"onlineId\":", aid);
                                    append_json_escaped(json, cap, &pos, oid[0] ? oid : aid);
                                    json[pos++] = '}';
                                    mcnt++;
                                }
                                free(mobj);
                            }
                            mp = mend;
                        } else {
                            mp++;
                        }
                    }
                    pos += (size_t)snprintf(json + pos, cap - pos, "]}");
                    emitted++;
                }
                free(obj);
            }
            p = end;
        } else {
            p++;
        }
    }

    psn_http_free_response(&gr);
    pos += (size_t)snprintf(json + pos, cap - pos, "]}");
    if (pos < sizeof(g_groups_cache)) {
        pthread_mutex_lock(&g_vm_lock);
        memcpy(g_groups_cache, json, pos + 1u);
        g_groups_cache_len = pos;
        g_groups_cache_ts = time(NULL);
        pthread_mutex_unlock(&g_vm_lock);
    }
    *out_json = json;
    *out_len = pos;
    pthread_mutex_unlock(&g_psn_lock);
    return 0;
}

int psn_api_get_groups_cached_json(char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    time_t now = time(NULL);
    pthread_mutex_lock(&g_vm_lock);
    if (g_groups_cache_len > 0 && g_groups_cache_ts > 0 && (now - g_groups_cache_ts) < 180) {
        char *copy = (char *)malloc(g_groups_cache_len + 1u);
        if (copy) {
            memcpy(copy, g_groups_cache, g_groups_cache_len + 1u);
            *out_json = copy;
            *out_len = g_groups_cache_len;
            pthread_mutex_unlock(&g_vm_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_vm_lock);
    /* Never block the UI thread on cold boot: wake monitor thread and return empty fast */
    g_push_wakeup = 1;
    const char *empty = "{\"ok\":true,\"groups\":[]}";
    *out_len = strlen(empty);
    *out_json = strdup(empty);
    return (*out_json) ? 0 : -1;
}

#define KNOWN_GROUP_CAPACITY 64
static struct { char gid[96]; char tid[96]; int fav; int unread; } g_known_groups[KNOWN_GROUP_CAPACITY];
int g_known_group_count = 0;

static void record_known_group_locked(const char *gid, const char *tid, int fav, int unread) {
    if (!gid || !gid[0]) return;
    for (int i = 0; i < g_known_group_count; ++i) {
        if (strcmp(g_known_groups[i].gid, gid) == 0) {
            snprintf(g_known_groups[i].tid, sizeof(g_known_groups[i].tid), "%s", (tid && tid[0]) ? tid : gid);
            g_known_groups[i].fav = fav;
            g_known_groups[i].unread = unread;
            return;
        }
    }
    if (g_known_group_count < KNOWN_GROUP_CAPACITY) {
        snprintf(g_known_groups[g_known_group_count].gid, sizeof(g_known_groups[0].gid), "%s", gid);
        snprintf(g_known_groups[g_known_group_count].tid, sizeof(g_known_groups[0].tid), "%s", (tid && tid[0]) ? tid : gid);
        g_known_groups[g_known_group_count].fav = fav;
        g_known_groups[g_known_group_count].unread = unread;
        g_known_group_count++;
    }
}

static int add_party_sid(char sids[16][96], char sgids[16][96], int *n_sids, const char *sid, const char *gid) {
    if (!sid || !sid[0]) return 0;
    for (int i = 0; i < *n_sids; ++i) {
        if (strcmp(sids[i], sid) == 0) {
            if (gid && gid[0] && !sgids[i][0]) snprintf(sgids[i], 96, "%s", gid);
            return 0;
        }
    }
    if (*n_sids >= 16) return 0;
    snprintf(sids[*n_sids], 96, "%s", sid);
    snprintf(sgids[*n_sids], 96, "%s", gid ? gid : "");
    (*n_sids)++;
    return 1;
}

/* Read invitation objects only. An unrelated sessionId after an empty invitation
   must not make a chat appear joinable. */
static int party_invites_locked(int group_index, char sids[16][96], char gids[16][96], int *count) {
    const char *gid=g_known_groups[group_index].gid;
    const char *tid=g_known_groups[group_index].tid;
    char url[512];
    snprintf(url,sizeof(url),
             "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/groups/%s/threads/%s/messages?limit=12",
             gid,tid[0]?tid:gid);
    psn_http_response_t response;
    int ok=psn_authed_req("GET",url,NULL,NULL,&response)==0 && response.status_code==200 && response.body;
    if (ok) {
        static const char *const keys[]={"\"openPartySessionInvitationMessageDetail\"","\"partySessionInvitationMessageDetail\""};
        for (size_t type=0;type<sizeof(keys)/sizeof(*keys) && *count<16;type++) {
            size_t key_len=strlen(keys[type]);
            const char *hit=response.body;
            while (*count<16 && (hit=strstr(hit,keys[type]))!=NULL) {
                hit+=key_len;
                const char *object=hit;
                while (isspace((unsigned char)*object)) object++;
                if (*object++!=':') continue;
                while (isspace((unsigned char)*object)) object++;
                if (*object!='{') continue;
                const char *end=object;
                int depth=0, quoted=0;
                do {
                    if (quoted && *end=='\\' && end[1]) { end+=2; continue; }
                    if (*end=='"') quoted=!quoted;
                    if (!quoted && *end=='{') depth++;
                    if (!quoted && *end=='}') depth--;
                    end++;
                } while (*end && depth && end-object<4096);
                if (depth || end-object>=4096) continue;
                char invite[4096],sid[96]="";
                size_t len=(size_t)(end-object);
                memcpy(invite,object,len);invite[len]=0;
                if (json_get_str(invite,"sessionId",sid,sizeof(sid)) && sid[0] &&
                    strspn(sid,"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_")==strlen(sid))
                    (void)add_party_sid(sids,gids,count,sid,gid);
                hit=end;
            }
        }
    }
    psn_http_free_response(&response);
    return ok ? 0 : -1;
}

static void capture_peer_cd4_diag(const char *json);

int psn_api_get_parties_for_group_json(const char *group_id, char **out_json, size_t *out_len) {
    if (!out_json || !out_len) return -1;
    /* Instant microsecond cached snapshot for background UI polling (zero freeze on Social/Chats/Grupo!) */
    if (group_id && (strcmp(group_id, "__voice_cached__") == 0 || strcmp(group_id, "__all_cached__") == 0)) {
        int want_voice = (strcmp(group_id, "__voice_cached__") == 0);
        pthread_mutex_lock(&g_vm_lock);
        const char *src_buf = (want_voice && g_voice_party_cache_len > 0) ? g_voice_party_cache : g_all_parties_cache;
        size_t src_len = (want_voice && g_voice_party_cache_len > 0) ? g_voice_party_cache_len : g_all_parties_cache_len;
        if (src_len > 0) {
            char *copy = (char *)malloc(src_len + 1u);
            if (copy) {
                memcpy(copy, src_buf, src_len + 1u);
                *out_json = copy;
                *out_len = src_len;
                pthread_mutex_unlock(&g_vm_lock);
                return 0;
            }
        }
        pthread_mutex_unlock(&g_vm_lock);
        const char *empty = "{\"ok\":true,\"v2PartySessions\":[]}";
        *out_len = strlen(empty);
        *out_json = strdup(empty);
        return (*out_json) ? 0 : -1;
    }
    pthread_mutex_lock(&g_psn_lock);

    char sids[16][96];
    char sgids[16][96];
    memset(sids, 0, sizeof(sids));
    memset(sgids, 0, sizeof(sgids));
    int n_sids = 0;

    /* 1. Parties where the user is currently a member */
    psn_http_response_t lr;
    if (psn_authed_req("GET",
                       "https://m.np.playstation.com/api/sessionManager/v2/users/me/partySessions",
                       NULL, NULL, &lr) != 0 || lr.status_code != 200 || !lr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "myParties HTTP %d %s", lr.status_code, lr.error);
        net_log_printf("[psn] parties err %d: %.180s", lr.status_code, lr.body ? lr.body : "");
        psn_http_free_response(&lr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    const char *p = lr.body;
    while ((p = strstr(p, "\"sessionId\"")) != NULL && n_sids < 16) {
        char tmp[96] = "";
        if (json_get_str(p, "sessionId", tmp, sizeof(tmp)) && tmp[0]) {
            (void)add_party_sid(sids, sgids, &n_sids, tmp, "");
        }
        p += 11;
    }
    psn_http_free_response(&lr);

    /* 1b. Received party invitations (catches 1-on-1 mobile/console invites not tied to a group thread) */
    {
        psn_http_response_t ir;
        if (psn_authed_req("GET",
                           "https://m.np.playstation.com/api/sessionManager/v2/users/me/partySessionsInvitations",
                           NULL, NULL, &ir) == 0 && ir.status_code == 200 && ir.body) {
            const char *ip = ir.body;
            while ((ip = strstr(ip, "\"sessionId\"")) != NULL && n_sids < 16) {
                char tmp[96] = "";
                if (json_get_str(ip, "sessionId", tmp, sizeof(tmp)) && tmp[0]) {
                    (void)add_party_sid(sids, sgids, &n_sids, tmp, "");
                }
                ip += 11;
            }
        }
        psn_http_free_response(&ir);
    }

    /* Scan a bounded rotating slice, plus the conversation the user opened.
       Keep the previous results for groups outside this slice until they expire. */
    static struct {
        char gid[96];
        char sid[4][96];
        int count;
        time_t checked_at;
    } cached[KNOWN_GROUP_CAPACITY];
    static char cached_owner[sizeof(g_account_id)];
    static int next_group;
    static time_t last_scan;
    if (strcmp(cached_owner,g_account_id)) {
        snprintf(cached_owner,sizeof(cached_owner),"%s",g_account_id);
        memset(cached,0,sizeof(cached));
        next_group=0;
        last_scan=0;
    }
    int selected=-1;
    int fast_mode = (group_id && strcmp(group_id, "__fast__") == 0);
    if (group_id && *group_id && !fast_mode) {
        for (int i=0;i<g_known_group_count;i++) {
            if (strcmp(group_id,g_known_groups[i].gid)==0) { selected=i; break; }
        }
    }
    time_t now=time(NULL);
    int indices[4], total=0;
    if (selected>=0) indices[total++]=selected;
    if (!fast_mode && selected<0 && !g_voice_active && g_known_group_count>0 && (!last_scan || now<last_scan || now-last_scan>=12)) {
        last_scan=now;
        for (int visited=0;visited<g_known_group_count && total<4;visited++) {
            int index=next_group%g_known_group_count;
            next_group=(index+1)%g_known_group_count;
            if (index!=selected) indices[total++]=index;
        }
    }
    for (int check=0;check<total;check++) {
        const int index=indices[check];
        char found[16][96],groups[16][96];
        int count=0;
        if (party_invites_locked(index,found,groups,&count)!=0) continue;
        snprintf(cached[index].gid,sizeof(cached[index].gid),"%s",g_known_groups[index].gid);
        cached[index].checked_at=now;
        cached[index].count=count<4?count:4;
        memcpy(cached[index].sid,found,(size_t)cached[index].count*sizeof(found[0]));
        for(int i=0;i<cached[index].count;i++)
            (void)add_party_sid(sids,sgids,&n_sids,cached[index].sid[i],cached[index].gid);
    }
    for (int index=0;index<g_known_group_count && n_sids<16;index++) {
        if (strcmp(cached[index].gid,g_known_groups[index].gid) || cached[index].checked_at>now ||
            now-cached[index].checked_at>180) continue;
        for(int i=0;i<cached[index].count;i++)
            (void)add_party_sid(sids,sgids,&n_sids,cached[index].sid[i],cached[index].gid);
    }

    if (n_sids == 0) {
        const char *empty = "{\"ok\":true,\"v2PartySessions\":[]}";
        size_t elen = strlen(empty);
        pthread_mutex_lock(&g_vm_lock);
        memcpy(g_all_parties_cache, empty, elen + 1u);
        g_all_parties_cache_len = elen;
        pthread_mutex_unlock(&g_vm_lock);
        *out_len = elen;
        *out_json = strdup(empty);
        pthread_mutex_unlock(&g_psn_lock);
        return (*out_json) ? 0 : -1;
    }

    char id_hdr[1700];
    size_t hpos = (size_t)snprintf(id_hdr, sizeof(id_hdr), "X-PSN-SESSION-MANAGER-SESSION-IDS: ");
    for (int i = 0; i < n_sids; ++i) {
        hpos += (size_t)snprintf(id_hdr + hpos, sizeof(id_hdr) - hpos, "%s%s", (i > 0) ? "," : "", sids[i]);
    }
    snprintf(id_hdr + hpos, sizeof(id_hdr) - hpos, "\r\n");

    psn_http_response_t dr;
    if (psn_authed_req("GET",
                       "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3",
                       id_hdr, NULL, &dr) != 0 || dr.status_code != 200 || !dr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "partyDetails HTTP %d %s", dr.status_code, dr.error);
        psn_http_free_response(&dr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    /* Inject linkedGroupId for every session discovered from a group chat */
    size_t out_cap = dr.body_len + (size_t)n_sids * 140u + 16u;
    char *enriched = (char *)malloc(out_cap);
    if (!enriched) {
        *out_json = dr.body;
        *out_len = dr.body_len;
        dr.body = NULL;
        psn_http_free_response(&dr);
        pthread_mutex_unlock(&g_psn_lock);
        return 0;
    }
    const char *src = dr.body;
    size_t dst_pos = 0;
    while (*src && dst_pos + 1 < out_cap) {
        const char *hit = strstr(src, "\"sessionId\":\"");
        if (!hit) {
            size_t rem = strlen(src);
            if (dst_pos + rem >= out_cap) rem = out_cap - dst_pos - 1;
            memcpy(enriched + dst_pos, src, rem);
            dst_pos += rem;
            break;
        }
        size_t prefix = (size_t)(hit - src);
        if (dst_pos + prefix >= out_cap) prefix = out_cap - dst_pos - 1;
        memcpy(enriched + dst_pos, src, prefix);
        dst_pos += prefix;

        const char *val_start = hit + 13;
        const char *val_end = strchr(val_start, '"');
        if (!val_end) {
            size_t rem = strlen(hit);
            if (dst_pos + rem >= out_cap) rem = out_cap - dst_pos - 1;
            memcpy(enriched + dst_pos, hit, rem);
            dst_pos += rem;
            break;
        }
        size_t kv_len = (size_t)((val_end + 1) - hit);
        if (dst_pos + kv_len >= out_cap) kv_len = out_cap - dst_pos - 1;
        memcpy(enriched + dst_pos, hit, kv_len);
        dst_pos += kv_len;

        char sid_val[96] = "";
        size_t vlen = (size_t)(val_end - val_start);
        if (vlen < sizeof(sid_val)) { memcpy(sid_val, val_start, vlen); sid_val[vlen] = '\0'; }
        for (int i = 0; i < n_sids; ++i) {
            if (strcmp(sids[i], sid_val) == 0 && sgids[i][0]) {
                dst_pos += (size_t)snprintf(enriched + dst_pos, out_cap - dst_pos,
                                            ",\"linkedGroupId\":\"%s\"", sgids[i]);
                break;
            }
        }
        src = val_end + 1;
    }
    enriched[dst_pos] = '\0';
    capture_peer_cd4_diag(enriched);
    if (dst_pos < sizeof(g_all_parties_cache)) {
        pthread_mutex_lock(&g_vm_lock);
        memcpy(g_all_parties_cache, enriched, dst_pos + 1u);
        g_all_parties_cache_len = dst_pos;
        pthread_mutex_unlock(&g_vm_lock);
    }
    psn_http_free_response(&dr);
    *out_json = enriched;
    *out_len = dst_pos;
    pthread_mutex_unlock(&g_psn_lock);
    return 0;
}

static char g_peer_cd4_diag[384] = "";

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t b64_decode_text(const char *in, char *out, size_t cap) {
    if (!in || !out || cap < 2) return 0;
    size_t o = 0;
    int val = 0, valb = -8;
    for (const char *p = in; *p && *p != '=' && o + 1 < cap; ++p) {
        int d = b64_val((unsigned char)*p);
        if (d < 0) continue;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            unsigned char ch = (unsigned char)((val >> valb) & 0xFF);
            out[o++] = (ch >= 32u && ch <= 126u) ? (char)ch : '?';
            valb -= 8;
        }
    }
    out[o] = '\0';
    return o;
}

static void capture_peer_cd4_diag(const char *json) {
    if (!json) return;
    char found[384] = "";
    const char *p = json;
    int count = 0;
    size_t pos = 0;
    while ((p = strstr(p, "\"accountId\":\"")) != NULL && count < 2 && pos + 64 < sizeof(found)) {
        char aid[40] = "", plat[24] = "?", cd4_b64[320] = "", cd4_dec[220] = "";
        (void)json_get_str(p, "accountId", aid, sizeof(aid));
        if (!aid[0]) { p += 13; continue; }
        int is_me = (g_account_id[0] && strcmp(aid, g_account_id) == 0);
        if (is_me) { p += 13; continue; }
        const char *nxt = strstr(p + 13, "\"accountId\":\"");
        const char *lim = nxt ? nxt : (p + strlen(p));
        const char *pp = strstr(p, "\"platform\":\"");
        if (pp && pp < lim) (void)json_get_str(pp, "platform", plat, sizeof(plat));
        int vact = -1;
        const char *vp = strstr(p, "\"voiceChatActivated\":");
        if (vp && vp < lim) vact = (strncmp(vp + 21, "true", 4) == 0) ? 1 : 0;
        const char *cp = strstr(p, "\"customData4\":\"");
        if (cp && cp < lim && json_get_str(cp, "customData4", cd4_b64, sizeof(cd4_b64))) {
            (void)b64_decode_text(cd4_b64, cd4_dec, sizeof(cd4_dec));
        }
        /* Compact long UUIDs inside cd4_dec so the whole array fits cleanly on screen */
        char cd4_cmp[180];
        size_t o = 0;
        for (size_t i = 0; cd4_dec[i] && o + 2 < sizeof(cd4_cmp); ) {
            /* If 36-char UUID like 8-4-4-4-12, shorten to first 8 chars */
            if (cd4_dec[i + 0] && strlen(cd4_dec + i) >= 36 &&
                cd4_dec[i + 8] == '-' && cd4_dec[i + 13] == '-' &&
                cd4_dec[i + 18] == '-' && cd4_dec[i + 23] == '-') {
                memcpy(cd4_cmp + o, cd4_dec + i, 8);
                o += 8;
                i += 36;
            } else {
                cd4_cmp[o++] = cd4_dec[i++];
            }
        }
        cd4_cmp[o] = '\0';
        pos += (size_t)snprintf(found + pos, sizeof(found) - pos,
                                "%splat=%s v=%d cd4=%s",
                                count ? " | " : "", plat, vact, cd4_cmp[0] ? cd4_cmp : "(none)");
        count++;
        p += 13;
    }
    if (found[0]) snprintf(g_peer_cd4_diag, sizeof(g_peer_cd4_diag), "%s", found);
}

const char *psn_api_peer_cd4_diag(void) {
    return g_peer_cd4_diag;
}

int psn_api_get_parties_json(char **out_json,size_t *out_len) {
    return psn_api_get_parties_for_group_json(NULL,out_json,out_len);
}

int psn_api_create_party_named(const char *invitee_account_id, const char *session_name,
                               char *out_session_id, size_t cap) {
    pthread_mutex_lock(&g_psn_lock);
    char uuid[40];
    generate_uuid(uuid);

    char safe_name[96] = "";
    if (session_name && session_name[0]) {
        size_t j = 0;
        for (size_t i = 0; session_name[i] && j + 1 < sizeof(safe_name); ++i) {
            unsigned char c = (unsigned char)session_name[i];
            if (c < 0x20u || c == '"' || c == '\\') safe_name[j++] = ' ';
            else safe_name[j++] = (char)c;
        }
        safe_name[j] = '\0';
    }

    char body[1152];
    snprintf(body, sizeof(body),
             "{\"v2PartySessions\":[{\"joinableUserType\":\"INVITE_ONLY\",\"maxMembers\":16,"
             "\"members\":[{\"accountId\":\"me\",\"customData4\":\"%s\",\"platform\":\"me\","
             "\"pushContexts\":[{\"contextId\":\"%s\"}],\"voiceChatActivated\":false}],"
             "\"sessionName\":\"%s\",\"sessionType\":\"ROOM\",\"visibilityType\":\"INVITE_ONLY\"}]}",
             MOBILE_CD4, uuid, safe_name);

    psn_http_response_t cr;
    int rc = psn_authed_req("POST",
                            "https://m.np.playstation.com/api/sessionManager/v2/partySessions",
                            "X-PSN-SESSION-MANAGER-SET-PROFANITY-FILTER-LANGUAGE-CODE: es-ES\r\n",
                            body, &cr);
    if (rc != 0 || cr.status_code < 200 || cr.status_code >= 300 || !cr.body) {
        snprintf(g_last_error, sizeof(g_last_error), "createParty HTTP %d %s", cr.status_code, cr.error);
        psn_http_free_response(&cr);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char sid[96] = "";
    (void)json_get_str(cr.body, "sessionId", sid, sizeof(sid));
    psn_http_free_response(&cr);

    if (out_session_id && cap > 0) snprintf(out_session_id, cap, "%s", sid);
    pthread_mutex_unlock(&g_psn_lock);

    if (sid[0] != '\0' && invitee_account_id && invitee_account_id[0] != '\0') {
        return psn_api_invite_party(sid, invitee_account_id);
    }
    return (sid[0] != '\0') ? 0 : -1;
}

int psn_api_create_party(const char *invitee_account_id, char *out_session_id, size_t cap) {
    return psn_api_create_party_named(invitee_account_id, NULL, out_session_id, cap);
}

int psn_api_create_party_group_named(const char *group_id, const char *group_name,
                                     char *out_session_id, size_t cap) {
    char sid[96] = "";
    if (psn_api_create_party_named(NULL, group_name, sid, sizeof(sid)) != 0 || sid[0] == '\0') {
        return -1;
    }
    if (out_session_id && cap > 0) snprintf(out_session_id, cap, "%s", sid);

    if (group_id && group_id[0] != '\0') {
        /* Fetch the actual members of group_id and invite them (excluding ourselves) */
        pthread_mutex_lock(&g_psn_lock);
        char (*accs)[32] = calloc(16, sizeof(*accs));
        int n_acc = 0;
        if (accs) {
            char gurl[512];
            snprintf(gurl, sizeof(gurl),
                     "https://m.np.playstation.com/api/gamingLoungeGroups/v1/members/me/groups"
                     "?includeFields=members&limit=50&offset=0");
            psn_http_response_t gr;
            if (psn_authed_req("GET", gurl, NULL, NULL, &gr) == 0 && gr.status_code == 200 && gr.body) {
                const char *gp = strstr(gr.body, group_id);
                if (gp) {
                    /* Walk back to the enclosing group object '{' */
                    const char *obj = gp;
                    while (obj > gr.body && *obj != '{') obj--;
                    const char *ma = strstr(obj, "\"members\"");
                    const char *mp = ma ? strchr(ma, '[') : NULL;
                    const char *me = mp ? strchr(mp, ']') : NULL;
                    while (mp && me && mp < me && n_acc < 15) {
                        const char *ap = strstr(mp, "\"accountId\":\"");
                        if (!ap || ap >= me) break;
                        char aid[32] = "";
                        if (json_get_str(ap, "accountId", aid, sizeof(aid)) && aid[0] &&
                            strcmp(aid, g_account_id) != 0) {
                            int dup = 0;
                            for (int d = 0; d < n_acc; ++d) {
                                if (strcmp(accs[d], aid) == 0) { dup = 1; break; }
                            }
                            if (!dup) snprintf(accs[n_acc++], 32, "%s", aid);
                        }
                        mp = ap + 13;
                    }
                }
            }
            psn_http_free_response(&gr);
            net_log_printf("[psn] inviteGroup gid=%.16s found=%d members", group_id, n_acc);

            /* 1. Try native PSN group invitation (invitationsToGroups) first so the voice party
               links to the chat group and notifies ALL group members (even >15). */
            int grp_inv_ok = 0;
            {
                char gurl_inv[256], gbody[320];
                snprintf(gurl_inv, sizeof(gurl_inv),
                         "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/invitations", sid);
                snprintf(gbody, sizeof(gbody),
                         "{\"invitationType\":\"NORMAL\",\"invitations\":[],"
                         "\"invitationsToGroups\":[{\"to\":{\"groupId\":\"%s\"}}]}",
                         group_id);
                psn_http_response_t gir;
                int grc = psn_authed_req("POST", gurl_inv, NULL, gbody, &gir);
                net_log_printf("[psn] inviteToGroup gid=%.16s status=%d body=%.120s",
                               group_id, gir.status_code, gir.body ? gir.body : "");
                if (grc == 0 && gir.status_code >= 200 && gir.status_code < 300) {
                    grp_inv_ok = 1;
                }
                psn_http_free_response(&gir);
            }

            /* 2. Fallback: invite individual members if invitationsToGroups was rejected */
            char url[256], *body = (char *)malloc(1536);
            if (!grp_inv_ok && body && n_acc > 0) {
                size_t bpos = (size_t)snprintf(body, 1536, "{\"invitationType\":\"NORMAL\",\"invitations\":[");
                for (int i = 0; i < n_acc; ++i) {
                    bpos += (size_t)snprintf(body + bpos, 1536 - bpos,
                                             "%s{\"to\":{\"accountId\":\"%s\"}}",
                                             (i > 0) ? "," : "", accs[i]);
                }
                snprintf(body + bpos, 1536 - bpos, "],\"invitationsToGroups\":[]}");
                snprintf(url, sizeof(url),
                         "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/invitations", sid);
                psn_http_response_t ir;
                int rc = psn_authed_req("POST", url, NULL, body, &ir);
                net_log_printf("[psn] inviteGroup fallback status=%d body=%.120s", ir.status_code, ir.body ? ir.body : "");
                if (rc != 0 || ir.status_code < 200 || ir.status_code >= 300) {
                    snprintf(g_last_error, sizeof(g_last_error), "inviteGroup HTTP %d: %.120s",
                             ir.status_code, ir.body ? ir.body : "");
                    psn_http_free_response(&ir);
                    free(body);
                    free(accs);
                    pthread_mutex_unlock(&g_psn_lock);
                    return -1;
                }
                psn_http_free_response(&ir);
            }
            free(body);
            free(accs);
        }
        pthread_mutex_unlock(&g_psn_lock);
    }
    return 0;
}

int psn_api_create_party_group(const char *group_id, char *out_session_id, size_t cap) {
    return psn_api_create_party_group_named(group_id, NULL, out_session_id, cap);
}

int psn_api_join_party(const char *session_id) {
    if (!session_id || !session_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char uuid[40];
    generate_uuid(uuid);

    char url[256], body[512];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members", session_id);
    snprintf(body, sizeof(body),
             "{\"members\":[{\"accountId\":\"me\",\"customData4\":\"%s\",\"platform\":\"me\","
             "\"pushContexts\":[{\"contextId\":\"%s\"}],\"voiceChatActivated\":true}]}",
             MOBILE_CD4, uuid);

    psn_http_response_t jr;
    int rc = psn_authed_req("POST", url, NULL, body, &jr);
    int ok = (rc == 0 && jr.status_code >= 200 && jr.status_code < 300);
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "joinParty HTTP %d %s", jr.status_code, jr.error);
    psn_http_free_response(&jr);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

void psn_api_mark_leaving(const char *session_id) {
    psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
    g_voice_active = 0;
    g_voice_party_id[0] = '\0';
    static const char empty[] = "{\"ok\":true,\"v2PartySessions\":[]}";
    pthread_mutex_lock(&g_vm_lock);
    if (session_id && session_id[0]) {
        snprintf(g_left_party_sid, sizeof(g_left_party_sid), "%s", session_id);
    }
    memcpy(g_all_parties_cache, empty, sizeof(empty));
    g_all_parties_cache_len = sizeof(empty) - 1u;
    g_voice_party_cache[0] = '\0';
    g_voice_party_cache_len = 0;
    pthread_mutex_unlock(&g_vm_lock);
}

int psn_api_leave_party(const char *session_id) {
    if (!session_id || !session_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me", session_id);
    psn_http_response_t lr;
    int rc = psn_authed_req("DELETE", url, NULL, NULL, &lr);
    /* HTTP 404/410 means we are already out of this party on Sony's side -> treat as clean leave */
    int ok = (rc == 0 && ((lr.status_code >= 200 && lr.status_code < 300) ||
                          lr.status_code == 404 || lr.status_code == 410));
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "leaveParty HTTP %d %s", lr.status_code, lr.error);
    psn_http_free_response(&lr);
    /* Immediately clear cached parties so __all_cached__ never resurrects the party we just left! */
    static const char empty[] = "{\"ok\":true,\"v2PartySessions\":[]}";
    pthread_mutex_lock(&g_vm_lock);
    snprintf(g_left_party_sid, sizeof(g_left_party_sid), "%s", session_id);
    memcpy(g_all_parties_cache, empty, sizeof(empty));
    g_all_parties_cache_len = sizeof(empty) - 1u;
    g_voice_party_cache[0] = '\0';
    g_voice_party_cache_len = 0;
    pthread_mutex_unlock(&g_vm_lock);
    g_push_wakeup = 1;
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

int psn_api_invite_party(const char *session_id, const char *account_id) {
    if (!session_id || !session_id[0] || !account_id || !account_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    char url[256], body[256];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/invitations", session_id);
    snprintf(body, sizeof(body),
             "{\"invitationType\":\"NORMAL\",\"invitations\":[{\"to\":{\"accountId\":\"%s\"}}],"
             "\"invitationsToGroups\":[]}", account_id);

    psn_http_response_t ir;
    int rc = psn_authed_req("POST", url, NULL, body, &ir);
    int ok = (rc == 0 && ir.status_code >= 200 && ir.status_code < 300);
    net_log_printf("[psn] inviteParty sid=%.16s acc=%s status=%d body=%.120s",
                   session_id, account_id, ir.status_code, ir.body ? ir.body : "");
    if (!ok) snprintf(g_last_error, sizeof(g_last_error), "invite HTTP %d %s", ir.status_code, ir.error);
    psn_http_free_response(&ir);
    pthread_mutex_unlock(&g_psn_lock);
    return ok ? 0 : -1;
}

static size_t b64_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, o = 0;
    while (i < len && o + 5 < cap) {
        uint32_t a = in[i++];
        uint32_t b = (i < len) ? in[i++] : 0;
        uint32_t c = (i < len) ? in[i++] : 0;
        uint32_t t = (a << 16) | (b << 8) | c;
        size_t rem = len - (i - ((i > len) ? 0 : 0));
        (void)rem;
        out[o++] = tbl[(t >> 18) & 63];
        out[o++] = tbl[(t >> 12) & 63];
        out[o++] = tbl[(t >> 6) & 63];
        out[o++] = tbl[t & 63];
    }
    size_t mod = len % 3;
    if (mod == 1 && o >= 2) { out[o - 1] = '='; out[o - 2] = '='; }
    else if (mod == 2 && o >= 1) { out[o - 1] = '='; }
    out[o] = '\0';
    return o;
}

static void json_escape_sdp(const char *sdp, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = sdp; *p && o + 4 < cap; ++p) {
        if (*p == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (*p == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (*p == '"' || *p == '\\') { out[o++] = '\\'; out[o++] = *p; }
        else out[o++] = *p;
    }
    out[o] = '\0';
}

#ifdef PLNK_EMBEDDED
static void log_voice_counters(void) {
    psn_webrtc_stats_t current;
    psn_webrtc_get_stats(&current);
    EVENT("rtc_dcep_state",current.dcep_state);
    EVENT("rtc_tx",(int)current.tx_packets);
    EVENT("rtc_tx_error",(int)current.tx_errors);
    EVENT("rtc_rx_rtp",(int)current.rx_rtp);
    EVENT("rtc_rx_srtp_error",(int)current.rx_srtp_err);
    EVENT("rtc_rx_opus_error",(int)current.rx_opus_err);
    EVENT("rtc_rx_decoded",(int)current.rx_decoded);
}
#endif

void psn_webrtc_set_diag(const char *text);
int psn_webrtc_remote_dc_events(void);

static void save_rtc_json_diag(const char *tag, const char *body, char *out, size_t cap) {
    if (!body || !out || cap < 32) return;
    size_t o = strlen(out);
    if (o + 32 >= cap) return;
    o += (size_t)snprintf(out + o, cap - o, "[%s]\n", tag);
    for (const char *p = body; *p && o + 4 < cap; ) {
        if (*p == '\r' || *p == '\n') { p++; continue; }
        if (strncmp(p, "\"sdp\":\"", 7) == 0) {
            o += (size_t)snprintf(out + o, cap - o, "\"sdp\":\"<..>\"");
            p += 7;
            while (*p && !(*p == '"' && p[-1] != '\\')) p++;
            if (*p == '"') p++;
            continue;
        }
        if (strncmp(p, "\"bridgeToken\":\"", 15) == 0) {
            o += (size_t)snprintf(out + o, cap - o, "\"bridgeToken\":\"<..>\"");
            p += 15;
            while (*p && !(*p == '"' && p[-1] != '\\')) p++;
            if (*p == '"') p++;
            continue;
        }
        char ch = *p++;
        out[o++] = ch;
        if (ch == ',' && o > 1 && o + 2 < cap) out[o++] = '\n';
    }
    if (o + 2 < cap) out[o++] = '\n';
    out[o] = '\0';
}

static const char k_bridge_media_body[] =
    "{\"mediaTypes\":{\"application\":{\"isRequired\":true},"
    "\"audio\":{\"isRequired\":true,\"opus\":["
    "{\"bitrate\":24,\"channels\":1,\"codec\":\"CELT\",\"ptime\":40,\"samplingRates\":[16000]},"
    "{\"bitrate\":40,\"channels\":1,\"codec\":\"CELT\",\"ptime\":40,\"samplingRates\":[16000]}]}}}";

static int seed_bridge_peers_from_json(const char *body, const char *own_peer_id) {
    if (!body) return 0;
    int cnt = 0;
    const char *q = body;
    while ((q = strstr(q, "\"peerId\"")) != NULL) {
        char pid[96] = "";
        if (json_get_str(q, "peerId", pid, sizeof(pid)) && pid[0]) {
            cnt++;
            if (!own_peer_id || strcmp(pid, own_peer_id) != 0) {
                psn_webrtc_add_remote_peer(pid);
            }
        }
        q += 8;
    }
    return cnt;
}

static void handle_offer_update_locked(char *offer_sdp, size_t offer_cap) {
    if (!g_voice_active || !g_voice_bridge_id[0] || !g_voice_peer_id[0]) return;
    char ghdr[384], ourl[320], aurl[320];
    snprintf(ghdr, sizeof(ghdr),
             "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n",
             g_voice_bridge_token);
    if (!offer_sdp[0]) {
        snprintf(ourl, sizeof(ourl),
                 "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers/%s/offer",
                 g_voice_bridge_id, g_voice_peer_id);
        psn_http_response_t or;
        if (psn_authed_req("POST", ourl, ghdr, k_bridge_media_body, &or) == 0 &&
            or.status_code >= 200 && or.status_code < 300 && or.body) {
            (void)json_get_str(or.body, "sdp", offer_sdp, offer_cap);
        } else {
            snprintf(g_last_error, sizeof(g_last_error), "bid=%.8s offerHTTP=%d",
                     g_voice_bridge_id, or.status_code);
        }
        psn_http_free_response(&or);
    }
    if (!offer_sdp[0]) return;

    char *answer_sdp = (char *)malloc(16384);
    char *esc_sdp = (char *)malloc(24576);
    char *abody = (char *)malloc(25600);
    if (answer_sdp && esc_sdp && abody) {
        int ma_cnt = 0;
        for (const char *mp = offer_sdp; (mp = strstr(mp, "m=audio ")) != NULL; mp += 8) ma_cnt++;
        int has_so = (strstr(offer_sdp, "a=sendonly") != NULL);
        int has_ro = (strstr(offer_sdp, "a=recvonly") != NULL);
        int has_sr = (strstr(offer_sdp, "a=sendrecv") != NULL);
        const char *odir = (has_sr || (has_so && has_ro)) ? "sr" :
                           has_so ? "so" : has_ro ? "ro" : "in";
        int rrc = psn_webrtc_renegotiate(offer_sdp, answer_sdp, 16384);
        if (rrc == 0) {
            json_escape_sdp(answer_sdp, esc_sdp, 24576);
            snprintf(aurl, sizeof(aurl),
                     "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers/%s/answer",
                     g_voice_bridge_id, g_voice_peer_id);
            snprintf(abody, 25600, "{\"answer\":{\"sdp\":\"%s\"}}", esc_sdp);
            psn_http_response_t ar;
            int arc = psn_authed_req("POST", aurl, ghdr, abody, &ar);
            if (arc == 0 && ar.status_code >= 200 && ar.status_code < 300) {
                psn_webrtc_mark_answered();
                psn_webrtc_nudge_peers();
            }
            snprintf(g_last_error, sizeof(g_last_error), "bid=%.8s upd=%d ma=%d d=%s",
                     g_voice_bridge_id, ar.status_code, ma_cnt, odir);
            net_log_printf("[psn] offerUpdated -> answer HTTP %d ma=%d d=%s", ar.status_code, ma_cnt, odir);
            psn_http_free_response(&ar);
        } else {
            snprintf(g_last_error, sizeof(g_last_error), "bid=%.8s renegERR ma=%d d=%s",
                     g_voice_bridge_id, ma_cnt, odir);
            net_log_printf("[psn] offerUpdated renegERR ma=%d d=%s", ma_cnt, odir);
        }
    }
    free(answer_sdp); free(esc_sdp); free(abody);
}

static void put_le32(uint8_t *p, uint32_t v);
static void put_le64(uint8_t *p, uint64_t v);

/* Tell a remote party member to skip P2P timeout (~20s) and join our RTC bridge immediately (~2s) */
static void send_bridge_fallback_locked(const char *session_id, const char *target_aid, const char *target_plat) {
    if (!session_id || !session_id[0] || !target_aid || !target_aid[0] || !g_account_id[0]) return;
    static const char body[] =
        "3/1/1\n{\"global_seq_num\":0,\"p2p_error_code\":-2123525363,\"retry_count\":0,\"type\":\"bridge_fallback\"}";
    const size_t blen = sizeof(body) - 1u;
    uint8_t pkt[44 + 160];
    if (44u + blen > sizeof(pkt)) return;
    memset(pkt, 0, 44u);
    put_le32(pkt + 0, 1u);
    put_le32(pkt + 4, 1u);
    put_le32(pkt + 8, 1u);
    put_le32(pkt + 12, 0u);
    put_le64(pkt + 16, strtoull(g_account_id, NULL, 10));
    put_le32(pkt + 24, 100001u); /* MOBILE */
    put_le32(pkt + 28, 0u);
    put_le64(pkt + 32, 0ULL);
    put_le32(pkt + 40, (uint32_t)blen);
    memcpy(pkt + 44, body, blen);

    char b64[320], cmurl[256], cmbody[640];
    (void)b64_encode(pkt, 44u + blen, b64, sizeof(b64));
    snprintf(cmurl, sizeof(cmurl),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/customMessage", session_id);
    snprintf(cmbody, sizeof(cmbody),
             "{\"channel\":\"miranda:12\",\"payload\":\"ver=1.0, type=binary, body=%s\","
             "\"to\":[{\"accountId\":\"%s\",\"platform\":\"%s\"}],\"withoutSequenceNumber\":true}",
             b64, target_aid, (target_plat && target_plat[0]) ? target_plat : "MOBILE_APP");
    psn_http_response_t cmr;
    int rc = psn_authed_req("POST", cmurl, NULL, cmbody, &cmr);
    net_log_printf("[psn] bridge_fallback -> %s (%s) rc=%d http=%d",
                   target_aid, (target_plat && target_plat[0]) ? target_plat : "?", rc, cmr.status_code);
    psn_http_free_response(&cmr);
}

static int voice_http_ok(int status);
static int voice_request(const char *event, const char *method, const char *url,
                         const char *headers, const char *body, psn_http_response_t *response);
static int register_voice_bridge(const char *session_id, char *bid, size_t bid_cap,
                                 char *token, size_t token_cap);
static void remove_voice_peer(const char *bid, const char *peer_id, const char *headers);
static int activate_voice_member(const char *url, const char *combined, const char *binding);

/* Reconexión transparente y rápida en <1s sin expulsar al usuario del grupo */
static int voice_reconnect_locked(void) {
    if (!g_voice_active || !g_voice_party_id[0]) return -1;
    if (ensure_token_locked() != 0) return -1;

    char sid[96], old_bid[96], old_btok[256], old_pid[96];
    snprintf(sid, sizeof(sid), "%s", g_voice_party_id);
    snprintf(old_bid, sizeof(old_bid), "%s", g_voice_bridge_id);
    snprintf(old_btok, sizeof(old_btok), "%s", g_voice_bridge_token);
    snprintf(old_pid, sizeof(old_pid), "%s", g_voice_peer_id);

    net_log_printf("[voice] Iniciando auto-reconexión rápida para sid=%.16s", sid);
    psn_webrtc_stop();

    if (old_bid[0] && old_pid[0] && old_btok[0]) {
        char ohdr[384];
        snprintf(ohdr, sizeof(ohdr), "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n", old_btok);
        remove_voice_peer(old_bid, old_pid, ohdr);
    }

    char bid[96] = "", btok[256] = "", my_duid[160] = "";
    snprintf(bid, sizeof(bid), "%s", old_bid);
    snprintf(btok, sizeof(btok), "%s", old_btok);
    snprintf(my_duid, sizeof(my_duid), "%s", g_member_duid[0] ? g_member_duid : g_duid);
    /* Fast reconnect: reuse known bridgeId/bridgeToken directly (saves ~1.2s HTTPS lookup!) */
    if (!bid[0] || !btok[0]) {
        char hdr_ids[160];
        snprintf(hdr_ids, sizeof(hdr_ids), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", sid);
        psn_http_response_t dr;
        int lookup = voice_request("voice_reconn_lookup", "GET",
            "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3", hdr_ids, NULL, &dr);
        if (voice_http_ok(lookup) && dr.body) {
            (void)json_get_str(dr.body, "bridgeId", bid, sizeof(bid));
            (void)json_get_str(dr.body, "bridgeToken", btok, sizeof(btok));
            if (g_account_id[0]) {
                char my_pat[64];
                snprintf(my_pat, sizeof(my_pat), "\"accountId\":\"%s\"", g_account_id);
                const char *mp = strstr(dr.body, my_pat);
                if (mp) {
                    const char *next_m = strstr(mp + 13, "\"accountId\":\"");
                    const char *dp = strstr(mp, "\"deviceUniqueId\"");
                    if (dp && (!next_m || dp < next_m)) (void)json_get_str(dp, "deviceUniqueId", my_duid, sizeof(my_duid));
                }
            }
        }
        psn_http_free_response(&dr);
        if (!voice_http_ok(lookup)) return -1;
        if ((!bid[0] || !btok[0]) && register_voice_bridge(sid, bid, sizeof(bid), btok, sizeof(btok)) != 0) return -1;
    }

    char phdr[384], peer_id[96] = "";
    char *offer_sdp = (char *)calloc(1, 16384);
    char *answer_sdp = (char *)calloc(1, 16384);
    char *esc_sdp = (char *)calloc(1, 24576);
    char *abody = (char *)calloc(1, 25600);
    if (!offer_sdp || !answer_sdp || !esc_sdp || !abody) {
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        return -1;
    }

    int ok = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        char purl[320];
        snprintf(purl, sizeof(purl),
                 "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers?allow_duid_duplication=false&g=2", bid);
        snprintf(phdr, sizeof(phdr), "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n", btok);
        psn_http_response_t peer;
        int status = voice_request("voice_reconn_peer", "POST", purl, phdr, k_bridge_media_body, &peer);
        if (voice_http_ok(status) && peer.body) {
            (void)json_get_str(peer.body, "peerId", peer_id, sizeof(peer_id));
            (void)json_get_str(peer.body, "sdp", offer_sdp, 16384);
        }
        psn_http_free_response(&peer);
        if (voice_http_ok(status) && peer_id[0] && offer_sdp[0]) { ok = 1; break; }
        if (attempt == 0 && (status == 404 || status == 410)) {
            if (register_voice_bridge(sid, bid, sizeof(bid), btok, sizeof(btok)) == 0) continue;
        }
        break;
    }

    if (ok) {
        psn_webrtc_set_bridge_ctx(peer_id, g_account_id, my_duid);
        if (psn_webrtc_start(offer_sdp, answer_sdp, 16384) == 0) {
            char aurl[320];
            json_escape_sdp(answer_sdp, esc_sdp, 24576);
            snprintf(aurl, sizeof(aurl),
                     "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers/%s/answer", bid, peer_id);
            snprintf(abody, 25600, "{\"answer\":{\"sdp\":\"%s\"}}", esc_sdp);
            psn_http_response_t ar;
            int a_status = voice_request("voice_reconn_ans", "POST", aurl, phdr, abody, &ar);
            psn_http_free_response(&ar);
            if (voice_http_ok(a_status)) {
                psn_webrtc_mark_answered();
                psn_voice_fx_voice_route(AUDIO_MODE_BRIDGE);
                char cd4_json[320], cd4_b64[512], murl[256], pbody1[760], pbody2[736];
                snprintf(cd4_json, sizeof(cd4_json),
                         "[\"\",\"AgAAAA==\",\"1\",\"0\",\"6.2.0\",\"0\",\"0\",\"0\",\"%s\\n%s\",\"\"]",
                         bid, peer_id);
                (void)b64_encode((const uint8_t *)cd4_json, strlen(cd4_json), cd4_b64, sizeof(cd4_b64));
                snprintf(murl, sizeof(murl),
                         "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me", sid);
                snprintf(pbody1, sizeof(pbody1), "{\"customData4\":\"%s\",\"voiceChatActivated\":true}", cd4_b64);
                snprintf(pbody2, sizeof(pbody2), "{\"customData4\":\"%s\"}", cd4_b64);
                (void)activate_voice_member(murl, pbody1, pbody2);
                snprintf(g_voice_bridge_id, sizeof(g_voice_bridge_id), "%s", bid);
                snprintf(g_voice_bridge_token, sizeof(g_voice_bridge_token), "%s", btok);
                snprintf(g_voice_peer_id, sizeof(g_voice_peer_id), "%s", peer_id);
                net_log_printf("[voice] Auto-reconexión rápida OK (bid=%.8s peer=%.8s)", bid, peer_id);
                ps5_tv_notify_action(1, "PartyLink: Voz reconectada automáticamente", "", "");
            } else {
                psn_webrtc_stop();
                ok = 0;
            }
        } else {
            ok = 0;
        }
    }

    free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
    return ok ? 0 : -1;
}

static void *voice_poll_thread(void *arg) {
    (void)arg;
    char *upd_sdp = (char *)malloc(16384);
    char prev_names[16][48];
    int prev_cnt = -1;
    char fallback_sent[16][32];
    int fallback_cnt = 0;
    int first_run = 1;
    int reconn_backoff = 0;
    int dc_del_watch = 0;
    int dc_del_ev_snap = 0;
#ifdef PLNK_EMBEDDED
    unsigned polls = 0;
#endif

    while (!g_voice_poll_stop) {
        int fast_wake = 0;
        if (!first_run) {
            for (int s = 0; s < 250 && !g_voice_poll_stop; ++s) { /* 5.0s calm PS App cycle, 20ms instant event wakeups */
                usleep(20000u);
                if (upd_sdp && psn_webrtc_take_offer_update(upd_sdp, 16384)) {
                    pthread_mutex_lock(&g_psn_lock);
                    handle_offer_update_locked(upd_sdp, 16384);
                    pthread_mutex_unlock(&g_psn_lock);
                }
                if (psn_webrtc_take_dc_deleted()) {
                    /* Remote peer closed its DataChannel: immediately send bridge_fallback and reconnect fast if not reopened in 0.6s */
                    net_log_printf("[voice] dataChannelDeleted -> reenviando bridge_fallback inmediato");
                    dc_del_ev_snap = psn_webrtc_remote_dc_events();
                    dc_del_watch = 30; /* 30 * 20ms = 0.6s */
                    char cj[16384];
                    size_t cl = 0;
                    pthread_mutex_lock(&g_vm_lock);
                    if (g_voice_party_cache_len > 0 && g_voice_party_cache_len < sizeof(cj)) {
                        memcpy(cj, g_voice_party_cache, g_voice_party_cache_len + 1u);
                        cl = g_voice_party_cache_len;
                    }
                    pthread_mutex_unlock(&g_vm_lock);
                    if (cl > 0) {
                        pthread_mutex_lock(&g_psn_lock);
                        const char *mp = strstr(cj, "\"members\":[");
                        const char *me = mp ? strchr(mp, ']') : NULL;
                        const char *p = mp;
                        while (me && (p = strstr(p, "\"accountId\":\"")) != NULL && p < me) {
                            const char *nxt = strstr(p + 13, "\"accountId\":\"");
                            const char *lim = (nxt && nxt < me) ? nxt : me;
                            char aid[32] = "", plat[24] = "MOBILE_APP";
                            (void)json_get_str(p, "accountId", aid, sizeof(aid));
                            const char *pp = strstr(p, "\"platform\":\"");
                            if (pp && pp < lim) (void)json_get_str(pp, "platform", plat, sizeof(plat));
                            if (aid[0] && !(g_account_id[0] && strcmp(aid, g_account_id) == 0)) {
                                send_bridge_fallback_locked(g_voice_party_id, aid, plat);
                            }
                            p += 13;
                        }
                        pthread_mutex_unlock(&g_psn_lock);
                    }
                    psn_webrtc_nudge_peers();
                }
                if (dc_del_watch > 0) {
                    if (psn_webrtc_remote_dc_events() > dc_del_ev_snap) {
                        dc_del_watch = 0;
                        psn_webrtc_nudge_peers();
                    } else if (--dc_del_watch == 0) {
                        net_log_printf("[voice] Peer no reabrió DC tras 3s -> auto-reconexión rápida");
                        pthread_mutex_lock(&g_psn_lock);
                        int rrc = voice_reconnect_locked();
                        pthread_mutex_unlock(&g_psn_lock);
                        if (rrc == 0) {
                            fallback_cnt = 0;
                            first_run = 1;
                            break;
                        }
                    }
                }
                if (psn_webrtc_needs_reconnect()) {
                    if (reconn_backoff > 0) { reconn_backoff--; }
                    else {
                        pthread_mutex_lock(&g_psn_lock);
                        int rrc = voice_reconnect_locked();
                        pthread_mutex_unlock(&g_psn_lock);
                        if (rrc == 0) {
                            fallback_cnt = 0;
                            first_run = 1;
                            reconn_backoff = 250;
                            break;
                        } else {
                            reconn_backoff = 250;
                        }
                    }
                } else {
                    reconn_backoff = 0;
                }
                if (psn_webrtc_take_member_event()) {
                    fast_wake = 1;
                    break;
                }
            }
        } else {
            first_run = 0;
            /* Instant startup path: fire bridge_fallback FIRST so mobile switches off P2P immediately,
               then answer any pending offerUpdated and nudge user_table_updated right away! */
            char cached_json[16384];
            size_t cached_len = 0;
            pthread_mutex_lock(&g_vm_lock);
            if (g_voice_party_cache_len > 0 && g_voice_party_cache_len < sizeof(cached_json)) {
                memcpy(cached_json, g_voice_party_cache, g_voice_party_cache_len + 1u);
                cached_len = g_voice_party_cache_len;
            }
            pthread_mutex_unlock(&g_vm_lock);
            if (cached_len > 0) {
                pthread_mutex_lock(&g_psn_lock);
                if (g_voice_active && g_voice_party_id[0]) {
                    const char *mp = strstr(cached_json, "\"members\":[");
                    const char *me = mp ? strchr(mp, ']') : NULL;
                    const char *p = mp;
                    int ccnt = 0;
                    while (me && ccnt < 16 && (p = strstr(p, "\"accountId\":\"")) != NULL && p < me) {
                        const char *nxt = strstr(p + 13, "\"accountId\":\"");
                        const char *lim = (nxt && nxt < me) ? nxt : me;
                        char aid[32] = "", oid[48] = "", plat[24] = "MOBILE_APP";
                        (void)json_get_str(p, "accountId", aid, sizeof(aid));
                        const char *op = strstr(p, "\"onlineId\":\"");
                        if (op && op < lim) (void)json_get_str(op, "onlineId", oid, sizeof(oid));
                        const char *pp = strstr(p, "\"platform\":\"");
                        if (pp && pp < lim) (void)json_get_str(pp, "platform", plat, sizeof(plat));
                        if (aid[0]) {
                            snprintf(prev_names[ccnt++], 48, "%s", oid[0] ? oid : aid);
                            if (!(g_account_id[0] && strcmp(aid, g_account_id) == 0) && fallback_cnt < 16) {
                                snprintf(fallback_sent[fallback_cnt++], 32, "%s", aid);
                                send_bridge_fallback_locked(g_voice_party_id, aid, plat);
                            }
                        }
                        p += 13;
                    }
                    prev_cnt = ccnt;
                }
                pthread_mutex_unlock(&g_psn_lock);
                psn_webrtc_nudge_peers();
            }
            if (upd_sdp && psn_webrtc_take_offer_update(upd_sdp, 16384)) {
                pthread_mutex_lock(&g_psn_lock);
                handle_offer_update_locked(upd_sdp, 16384);
                pthread_mutex_unlock(&g_psn_lock);
            }
            /* Skip redundant GET /bridges + GET /partySessions on tick 0 */
            continue;
        }
        if (g_voice_poll_stop) break;
        if (fast_wake) usleep(100000u); /* allow sessionManager to reflect leave/join */
#ifdef PLNK_EMBEDDED
        if (++polls % 5 == 0) log_voice_counters();
#endif

        pthread_mutex_lock(&g_psn_lock);
        if (!g_voice_active || !g_voice_bridge_id[0] || !g_voice_peer_id[0]) {
            pthread_mutex_unlock(&g_psn_lock);
            break;
        }
        if (upd_sdp && psn_webrtc_take_offer_update(upd_sdp, 16384)) {
            handle_offer_update_locked(upd_sdp, 16384);
        }
        char gurl[256], ghdr[384];
        snprintf(gurl, sizeof(gurl),
                 "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s",
                 g_voice_bridge_id);
        snprintf(ghdr, sizeof(ghdr),
                 "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n",
                 g_voice_bridge_token);
        psn_http_response_t gr;
        int rc = psn_authed_req("GET", gurl, ghdr, NULL, &gr);
        if (rc == 0 && gr.status_code == 200 && gr.body) {
            int cnt = seed_bridge_peers_from_json(gr.body, g_voice_peer_id);
            if (cnt >= 2) {
                static char b2_diag[1400];
                b2_diag[0] = '\0';
                save_rtc_json_diag("bridge2", gr.body, b2_diag, sizeof(b2_diag));
                psn_webrtc_set_diag(b2_diag);
            }
        }
        psn_http_free_response(&gr);
        if (upd_sdp && psn_webrtc_take_offer_update(upd_sdp, 16384)) {
            handle_offer_update_locked(upd_sdp, 16384);
        }

        /* Refresh active party members in background, send fast bridge_fallback, and fire INSTANT join/leave notifications */
        if (g_voice_party_id[0]) {
            char shdr[160];
            snprintf(shdr, sizeof(shdr), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", g_voice_party_id);
            psn_http_response_t pr;
            if (psn_authed_req("GET",
                               "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3",
                               shdr, NULL, &pr) == 0 && pr.status_code == 200 && pr.body &&
                pr.body_len < sizeof(g_voice_party_cache)) {
                pthread_mutex_lock(&g_vm_lock);
                memcpy(g_voice_party_cache, pr.body, pr.body_len);
                g_voice_party_cache[pr.body_len] = '\0';
                g_voice_party_cache_len = pr.body_len;
                pthread_mutex_unlock(&g_vm_lock);

                char cur_names[16][48];
                char cur_aids[16][32];
                char cur_plats[16][24];
                int cur_cnt = 0;
                const char *mp = strstr(pr.body, "\"members\":[");
                if (mp) {
                    const char *me = strchr(mp, ']');
                    const char *p = mp;
                    while (me && cur_cnt < 16 && (p = strstr(p, "\"accountId\":\"")) != NULL && p < me) {
                        const char *nxt = strstr(p + 13, "\"accountId\":\"");
                        const char *lim = (nxt && nxt < me) ? nxt : me;
                        char aid[32] = "", oid[48] = "", plat[24] = "MOBILE_APP";
                        (void)json_get_str(p, "accountId", aid, sizeof(aid));
                        const char *op = strstr(p, "\"onlineId\":\"");
                        if (op && op < lim) (void)json_get_str(op, "onlineId", oid, sizeof(oid));
                        const char *pp = strstr(p, "\"platform\":\"");
                        if (pp && pp < lim) (void)json_get_str(pp, "platform", plat, sizeof(plat));
                        if (aid[0]) {
                            snprintf(cur_aids[cur_cnt], 32, "%s", aid);
                            snprintf(cur_names[cur_cnt], 48, "%s", oid[0] ? oid : aid);
                            snprintf(cur_plats[cur_cnt], 24, "%s", plat);
                            cur_cnt++;
                        }
                        p += 13;
                    }
                }
                /* Remove departed members from fallback_sent so rejoins get fast bridge_fallback again */
                for (int k = 0; k < fallback_cnt; ) {
                    int present = 0;
                    for (int i = 0; i < cur_cnt; ++i) {
                        if (strcmp(fallback_sent[k], cur_aids[i]) == 0) { present = 1; break; }
                    }
                    if (!present) {
                        for (int j = k; j + 1 < fallback_cnt; ++j)
                            memcpy(fallback_sent[j], fallback_sent[j + 1], 32);
                        fallback_cnt--;
                    } else {
                        k++;
                    }
                }
                /* Fast-connect: send bridge_fallback once to every remote member in our party */
                for (int i = 0; i < cur_cnt; ++i) {
                    if (g_account_id[0] && strcmp(cur_aids[i], g_account_id) == 0) continue;
                    int sent = 0;
                    for (int k = 0; k < fallback_cnt; ++k) {
                        if (strcmp(fallback_sent[k], cur_aids[i]) == 0) { sent = 1; break; }
                    }
                    if (!sent && fallback_cnt < 16) {
                        snprintf(fallback_sent[fallback_cnt++], 32, "%s", cur_aids[i]);
                        send_bridge_fallback_locked(g_voice_party_id, cur_aids[i], cur_plats[i]);
                    }
                }
                /* Instant join / leave notifications with distinct harmonic chimes */
                if (prev_cnt >= 0) {
                    for (int i = 0; i < cur_cnt; ++i) {
                        if (g_online_id[0] && strcmp(cur_names[i], g_online_id) == 0) continue;
                        int was = 0;
                        for (int k = 0; k < prev_cnt; ++k) {
                            if (strcmp(prev_names[k], cur_names[i]) == 0) { was = 1; break; }
                        }
                        if (!was) {
                            char msg[160];
                            snprintf(msg, sizeof(msg), "PartyLink: %s se unió a la llamada", cur_names[i]);
                            ps5_audio_trigger_sfx(1);
                            ps5_tv_notify(msg);
                        }
                    }
                    for (int k = 0; k < prev_cnt; ++k) {
                        if (g_online_id[0] && strcmp(prev_names[k], g_online_id) == 0) continue;
                        int still = 0;
                        for (int i = 0; i < cur_cnt; ++i) {
                            if (strcmp(cur_names[i], prev_names[k]) == 0) { still = 1; break; }
                        }
                        if (!still) {
                            char msg[160];
                            snprintf(msg, sizeof(msg), "PartyLink: %s salió de la llamada", prev_names[k]);
                            ps5_audio_trigger_sfx(2);
                            ps5_tv_notify(msg);
                        }
                    }
                }
                memcpy(prev_names, cur_names, sizeof(prev_names));
                prev_cnt = cur_cnt;
            }
            psn_http_free_response(&pr);
        }
        pthread_mutex_unlock(&g_psn_lock);
    }
    free(upd_sdp);
    return NULL;
}

static int voice_http_ok(int status) { return status >= 200 && status < 300; }

static int voice_request(const char *event, const char *method, const char *url,
                         const char *headers, const char *body, psn_http_response_t *response) {
    int rc = psn_authed_req(method, url, headers, body, response);
    int status = rc == 0 ? response->status_code : -1;
    EVENT(event, status);
    (void)event;
    return status;
}

static int register_voice_bridge(const char *session_id, char *bid, size_t bid_cap,
                                 char *token, size_t token_cap) {
    psn_http_response_t response;
    int status = voice_request("voice_bridge_create", "POST",
        "https://m.np.playstation.com/api/rtcBridge/v1/bridges",
        "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\n", "{}", &response);
    if (!voice_http_ok(status) || !response.body ||
        !json_get_str(response.body, "bridgeId", bid, bid_cap) ||
        !json_get_str(response.body, "bridgeToken", token, token_cap) || !bid[0] || !token[0]) {
        snprintf(g_last_error, sizeof(g_last_error), "Crear puente de voz HTTP %d", status);
        psn_http_free_response(&response);
        return -1;
    }
    psn_http_free_response(&response);
    char url[256], body[512];
    snprintf(url, sizeof(url),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/bridges", session_id);
    snprintf(body, sizeof(body), "{\"bridges\":[{\"bridgeId\":\"%s\",\"bridgeToken\":\"%s\"}]}", bid, token);
    status = voice_request("voice_bridge_attach", "POST", url, NULL, body, &response);
    psn_http_free_response(&response);
    if (voice_http_ok(status)) return 0;
    snprintf(g_last_error, sizeof(g_last_error), "Asociar puente al grupo HTTP %d", status);
    return -1;
}

static void remove_voice_peer(const char *bid, const char *peer_id, const char *headers) {
    char url[320];
    snprintf(url, sizeof(url), "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers/%s", bid, peer_id);
    psn_http_response_t response;
    (void)voice_request("voice_peer_remove", "DELETE", url, headers, NULL, &response);
    psn_http_free_response(&response);
}

static int activate_voice_member(const char *url, const char *combined, const char *binding) {
    psn_http_response_t response;
    int status = voice_request("voice_member_activate", "PATCH", url, NULL, combined, &response);
    psn_http_free_response(&response);
    /* The existing split form is only used when the server rejects the request format. */
    if (status != 400 && status != 422) return status;
    status = voice_request("voice_member_bind", "PATCH", url, NULL, binding, &response);
    psn_http_free_response(&response);
    if (!voice_http_ok(status)) return status;
    status = voice_request("voice_member_enable", "PATCH", url, NULL, "{\"voiceChatActivated\":true}", &response);
    psn_http_free_response(&response);
    return status;
}

int psn_api_voice_connect(const char *session_id) {
    if (!session_id || !session_id[0]) return -1;
    psn_api_voice_disconnect();

    pthread_mutex_lock(&g_psn_lock);
    if (ensure_token_locked() != 0) {
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char bid[96] = "", btok[256] = "", my_duid[160] = "";
    snprintf(my_duid, sizeof(my_duid), "%s", g_duid);
    char hdr_ids[160];
    snprintf(hdr_ids, sizeof(hdr_ids), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", session_id);
    EVENT("voice_attempt", 0);
    psn_http_response_t dr;
    int lookup = voice_request("voice_group_lookup", "GET",
        "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3", hdr_ids, NULL, &dr);
    if (voice_http_ok(lookup) && dr.body) {
        capture_peer_cd4_diag(dr.body);
        if (dr.body_len < sizeof(g_voice_party_cache)) {
            pthread_mutex_lock(&g_vm_lock);
            memcpy(g_voice_party_cache, dr.body, dr.body_len);
            g_voice_party_cache[dr.body_len] = '\0';
            g_voice_party_cache_len = dr.body_len;
            pthread_mutex_unlock(&g_vm_lock);
        }
        (void)json_get_str(dr.body, "bridgeId", bid, sizeof(bid));
        (void)json_get_str(dr.body, "bridgeToken", btok, sizeof(btok));
        /* Extract our member's exact deviceUniqueId strictly inside "members":[ (used in user_table_updated) */
        if (g_account_id[0]) {
            const char *mstart = strstr(dr.body, "\"members\":[");
            const char *search_from = mstart ? mstart : dr.body;
            char my_pat[64];
            snprintf(my_pat, sizeof(my_pat), "\"accountId\":\"%s\"", g_account_id);
            const char *mp = strstr(search_from, my_pat);
            if (mp) {
                const char *next_m = strstr(mp + 13, "\"accountId\":\"");
                const char *dp = strstr(mp, "\"deviceUniqueId\"");
                if (dp && (!next_m || dp < next_m)) {
                    if (json_get_str(dp, "deviceUniqueId", my_duid, sizeof(my_duid)) && my_duid[0]) {
                        snprintf(g_member_duid, sizeof(g_member_duid), "%s", my_duid);
                    }
                }
            }
        }
    }
    psn_http_free_response(&dr);
    if (!voice_http_ok(lookup)) {
        snprintf(g_last_error, sizeof(g_last_error), "Consultar grupo de voz HTTP %d", lookup);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    if ((!bid[0] || !btok[0]) && register_voice_bridge(session_id, bid, sizeof(bid), btok, sizeof(btok))) {
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char phdr[384];
    char peer_id[96] = "";
    char *offer_sdp = (char *)calloc(1, 16384);
    char *answer_sdp = (char *)calloc(1, 16384);
    char *esc_sdp = (char *)calloc(1, 24576);
    char *abody = (char *)calloc(1, 25600);
    if (!offer_sdp || !answer_sdp || !esc_sdp || !abody) {
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        char purl[320];
        snprintf(purl, sizeof(purl),
                 "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers?allow_duid_duplication=false&g=2", bid);
        snprintf(phdr, sizeof(phdr), "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n", btok);
        psn_http_response_t peer;
        int status = voice_request("voice_peer_add", "POST", purl, phdr, k_bridge_media_body, &peer);
        if (voice_http_ok(status) && peer.body) {
            (void)json_get_str(peer.body, "peerId", peer_id, sizeof(peer_id));
            (void)json_get_str(peer.body, "sdp", offer_sdp, 16384);
        }
        psn_http_free_response(&peer);
        if (voice_http_ok(status) && peer_id[0]) break;
        if (attempt == 0 && (status == 404 || status == 410)) {
            if (register_voice_bridge(session_id, bid, sizeof(bid), btok, sizeof(btok)) == 0) continue;
        } else {
            snprintf(g_last_error, sizeof(g_last_error), "Abrir participante de voz HTTP %d", status);
        }
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    psn_webrtc_set_bridge_ctx(peer_id, g_account_id, my_duid);

    if (peer_id[0] == '\0' || offer_sdp[0] == '\0' ||
        psn_webrtc_start(offer_sdp, answer_sdp, 16384) != 0) {
        if (peer_id[0]) remove_voice_peer(bid, peer_id, phdr);
        EVENT("voice_sdp_failed", 1);
        snprintf(g_last_error, sizeof(g_last_error), "Error negociando SDP WebRTC");
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    char aurl[320];
    json_escape_sdp(answer_sdp, esc_sdp, 24576);
    snprintf(aurl, sizeof(aurl),
             "https://m.np.playstation.com/api/rtcBridge/v1/bridges/%s/peers/%s/answer", bid, peer_id);
    snprintf(abody, 25600, "{\"answer\":{\"sdp\":\"%s\"}}", esc_sdp);

    psn_http_response_t ar;
    int a_status = voice_request("voice_answer", "POST", aurl, phdr, abody, &ar);
    int aok = voice_http_ok(a_status);
    psn_http_free_response(&ar);
    if (!aok) {
        psn_webrtc_stop();
        remove_voice_peer(bid, peer_id, phdr);
        snprintf(g_last_error, sizeof(g_last_error), "Respuesta de voz HTTP %d", a_status);
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }
    psn_webrtc_mark_answered();
    psn_voice_fx_voice_route(AUDIO_MODE_BRIDGE);

    /* Publicar bridgeId + peerId en customData4[8] y activar voz en sessionManager */
    char cd4_json[320], cd4_b64[512], murl[256];
    snprintf(cd4_json, sizeof(cd4_json),
             "[\"\",\"AgAAAA==\",\"1\",\"0\",\"6.2.0\",\"0\",\"0\",\"0\",\"%s\\n%s\",\"\"]",
             bid, peer_id);
    (void)b64_encode((const uint8_t *)cd4_json, strlen(cd4_json), cd4_b64, sizeof(cd4_b64));
    snprintf(murl, sizeof(murl),
             "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me", session_id);

    char pbody1[760], pbody2[736];
    snprintf(pbody1, sizeof(pbody1), "{\"customData4\":\"%s\",\"voiceChatActivated\":true}", cd4_b64);
    snprintf(pbody2, sizeof(pbody2), "{\"customData4\":\"%s\"}", cd4_b64);
    int patch_http = activate_voice_member(murl, pbody1, pbody2);
    if (!voice_http_ok(patch_http)) {
        psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
        psn_webrtc_stop();
        remove_voice_peer(bid, peer_id, phdr);
        snprintf(g_last_error, sizeof(g_last_error), "Activar voz en el grupo HTTP %d", patch_http);
        free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    int ma_cnt = 0;
    for (const char *mp = offer_sdp; (mp = strstr(mp, "m=audio ")) != NULL; mp += 8) ma_cnt++;
    const char *odir = strstr(offer_sdp, "a=sendrecv") ? "sr" :
                       strstr(offer_sdp, "a=recvonly") ? "ro" :
                       strstr(offer_sdp, "a=sendonly") ? "so" :
                       strstr(offer_sdp, "a=inactive") ? "in" : "?";
    snprintf(g_last_error, sizeof(g_last_error), "Grupo HTTP %d · pistas %d · %s",
             patch_http, ma_cnt, odir);
    free(offer_sdp); free(answer_sdp); free(esc_sdp); free(abody);

    snprintf(g_voice_party_id, sizeof(g_voice_party_id), "%s", session_id);
    snprintf(g_voice_bridge_id, sizeof(g_voice_bridge_id), "%s", bid);
    snprintf(g_voice_bridge_token, sizeof(g_voice_bridge_token), "%s", btok);
    snprintf(g_voice_peer_id, sizeof(g_voice_peer_id), "%s", peer_id);
    g_voice_active = 1;
    g_voice_poll_stop = 0;
    pthread_attr_t vattr;
    pthread_attr_init(&vattr);
    (void)pthread_attr_setstacksize(&vattr, 256u * 1024u);
    if (pthread_create(&g_voice_poll_tid, &vattr, voice_poll_thread, NULL) == 0) {
        g_voice_poll_running = 1;
    }
    pthread_attr_destroy(&vattr);
    pthread_mutex_unlock(&g_psn_lock);
    EVENT("voice_member_ready", 0);
    return 0;
}

typedef struct {
    char party_id[96];
    char bridge_id[96];
    char bridge_token[256];
    char peer_id[96];
} voice_cleanup_ctx_t;

static void *voice_disconnect_cleanup_thread(void *arg) {
    voice_cleanup_ctx_t *c = (voice_cleanup_ctx_t *)arg;
    if (!c) return NULL;
    pthread_mutex_lock(&g_psn_lock);
    if (c->bridge_id[0] && c->peer_id[0]) {
        char headers[384];
        snprintf(headers, sizeof(headers), "X-PSN-RTC-TITLE-ID: METROPOL_AND\r\nX-PSN-BRIDGE-TOKEN: %s\r\n",
                 c->bridge_token);
        remove_voice_peer(c->bridge_id, c->peer_id, headers);
    }
    /* Only PATCH voiceChatActivated:false if we haven't already left/rejoined another party */
    if (c->party_id[0] && strcmp(g_voice_party_id, c->party_id) != 0) {
        char murl[256];
        snprintf(murl, sizeof(murl),
                 "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me",
                 c->party_id);
        psn_http_response_t mr;
        (void)psn_authed_req("PATCH", murl, NULL, "{\"voiceChatActivated\":false}", &mr);
        psn_http_free_response(&mr);
    }
    pthread_mutex_unlock(&g_psn_lock);
    memset(c, 0, sizeof(*c));
    free(c);
    return NULL;
}

void psn_api_voice_disconnect(void) {
    /* Stop WebRTC & hardware audio immediately so leaving a party feels instant (<20ms). */
    if (g_voice_active) psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
    psn_webrtc_stop();
    if (g_voice_poll_running) {
        g_voice_poll_stop = 1;
        pthread_join(g_voice_poll_tid, NULL);
        g_voice_poll_running = 0;
    }
    voice_cleanup_ctx_t *c = NULL;
    pthread_mutex_lock(&g_psn_lock);
    if (g_voice_active) {
        c = (voice_cleanup_ctx_t *)calloc(1, sizeof(*c));
        if (c) {
            snprintf(c->party_id, sizeof(c->party_id), "%s", g_voice_party_id);
            snprintf(c->bridge_id, sizeof(c->bridge_id), "%s", g_voice_bridge_id);
            snprintf(c->bridge_token, sizeof(c->bridge_token), "%s", g_voice_bridge_token);
            snprintf(c->peer_id, sizeof(c->peer_id), "%s", g_voice_peer_id);
        }
#ifdef PLNK_EMBEDDED
        log_voice_counters();
#endif
        EVENT("voice_end", 0);
        psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
    }
    g_voice_active = 0;
    g_voice_party_id[0] = '\0';
    g_voice_bridge_id[0] = '\0';
    memset(g_voice_bridge_token, 0, sizeof(g_voice_bridge_token));
    g_voice_peer_id[0] = '\0';
    pthread_mutex_lock(&g_vm_lock);
    g_voice_party_cache[0] = '\0';
    g_voice_party_cache_len = 0;
    pthread_mutex_unlock(&g_vm_lock);
    pthread_mutex_unlock(&g_psn_lock);

    if (c) {
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
        if (pthread_create(&tid, &attr, voice_disconnect_cleanup_thread, c) == 0) {
            pthread_detach(tid);
        } else {
            free(c);
        }
        pthread_attr_destroy(&attr);
    }
}

void psn_api_voice_status(int *active_out, char *session_out, size_t scap) {
    if (active_out) *active_out = g_voice_active;
    if (session_out && scap > 0) snprintf(session_out, scap, "%s", g_voice_party_id);
}

void psn_api_leave_active_on_exit(void) {
    char sid[96] = "";
    pthread_mutex_lock(&g_psn_lock);
    if (g_voice_party_id[0]) snprintf(sid, sizeof(sid), "%s", g_voice_party_id);
    pthread_mutex_unlock(&g_psn_lock);
    psn_api_voice_disconnect();
    if (sid[0]) (void)psn_api_leave_party(sid);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu); p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xffffffffu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

int psn_api_share_watch(const char *session_id, const char *streamer_account_id, const char *streamer_platform) {
    if (!session_id || !session_id[0]) return -1;
    pthread_mutex_lock(&g_psn_lock);
    if (ensure_token_locked() != 0) {
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    if (streamer_account_id && streamer_account_id[0]) {
        uint8_t pkt[48];
        memset(pkt, 0, sizeof(pkt));
        put_le32(pkt + 0, 1u);
        put_le32(pkt + 4, 1u);
        put_le32(pkt + 8, 4u);
        put_le64(pkt + 16, strtoull(g_account_id, NULL, 10));
        put_le64(pkt + 24, 100001ULL); /* MirandaPlatformMobile */
        put_le32(pkt + 40, 4u);
        put_le32(pkt + 44, 2u);

        char b64[128], cmurl[256], cmbody[512];
        (void)b64_encode(pkt, sizeof(pkt), b64, sizeof(b64));
        snprintf(cmurl, sizeof(cmurl),
                 "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/customMessage", session_id);
        snprintf(cmbody, sizeof(cmbody),
                 "{\"channel\":\"miranda:12\",\"payload\":\"ver=1.0, type=binary, body=%s\","
                 "\"to\":[{\"accountId\":\"%s\",\"platform\":\"%s\"}],\"withoutSequenceNumber\":true}",
                 b64, streamer_account_id, (streamer_platform && streamer_platform[0]) ? streamer_platform : "PS5");
        psn_http_response_t cmr;
        (void)psn_authed_req("POST", cmurl, NULL, cmbody, &cmr);
        psn_http_free_response(&cmr);
    }

    psn_broadcast_info_t info;
    memset(&info, 0, sizeof(info));
    snprintf(info.party_session_id, sizeof(info.party_session_id), "%s", session_id);
    int found = 0;

    for (int attempt = 0; attempt < 8 && !found; ++attempt) {
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "X-PSN-SESSION-MANAGER-SESSION-IDS: %s\r\n", session_id);
        psn_http_response_t dr;
        if (psn_authed_req("GET",
                           "https://m.np.playstation.com/api/sessionManager/v2/partySessions?view=v3",
                           hdr, NULL, &dr) == 0 && dr.status_code == 200 && dr.body) {
            const char *src = dr.body;
            char cd_dec[2048];
            if (json_get_str(src, "hash", info.hash, sizeof(info.hash)) &&
                json_get_str(src, "sessionID", info.session_id, sizeof(info.session_id)) &&
                json_get_str(src, "sfuID", info.sfu_id, sizeof(info.sfu_id)) &&
                json_get_str(src, "signalingServerAddress", info.sig_host, sizeof(info.sig_host))) {
                char port_s[16] = "3443";
                (void)json_get_str(src, "signalingServerPort", port_s, sizeof(port_s));
                info.sig_port = (uint16_t)atoi(port_s);
                if (info.sig_port == 0) info.sig_port = 3443;
                found = 1;
            } else {
                const char *cp = dr.body;
                while (!found && (cp = strstr(cp, "\"customData1\"")) != NULL) {
                    char cd_b64[2048] = "";
                    if (json_get_str(cp, "customData1", cd_b64, sizeof(cd_b64)) && cd_b64[0]) {
                        if (b64_decode_text(cd_b64, cd_dec, sizeof(cd_dec)) > 8 &&
                            json_get_str(cd_dec, "hash", info.hash, sizeof(info.hash)) &&
                            json_get_str(cd_dec, "sessionID", info.session_id, sizeof(info.session_id)) &&
                            json_get_str(cd_dec, "sfuID", info.sfu_id, sizeof(info.sfu_id)) &&
                            json_get_str(cd_dec, "signalingServerAddress", info.sig_host, sizeof(info.sig_host))) {
                            char port_s[16] = "3443";
                            (void)json_get_str(cd_dec, "signalingServerPort", port_s, sizeof(port_s));
                            info.sig_port = (uint16_t)atoi(port_s);
                            if (info.sig_port == 0) info.sig_port = 3443;
                            found = 1;
                        }
                    }
                    cp += 13;
                }
            }
        }
        psn_http_free_response(&dr);
        if (!found) {
            pthread_mutex_unlock(&g_psn_lock);
            usleep(500000u);
            pthread_mutex_lock(&g_psn_lock);
        }
    }

    if (!found) {
        snprintf(g_last_error, sizeof(g_last_error), "No hay broadcastInfo activo");
        pthread_mutex_unlock(&g_psn_lock);
        return -1;
    }

    /* Mark ourselves as actively watching in customData1 (required by PS5 Share Screen!) */
    if (streamer_account_id && streamer_account_id[0]) {
        char wjson[128], wb64[192], murl[256], mbody[256];
        snprintf(wjson, sizeof(wjson), "{\"Watching\":[%s],\"isPointerSendingReady\":false}", streamer_account_id);
        (void)b64_encode((const uint8_t *)wjson, strlen(wjson), wb64, sizeof(wb64));
        snprintf(murl, sizeof(murl),
                 "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me", session_id);
        snprintf(mbody, sizeof(mbody), "{\"customData1\":\"%s\"}", wb64);
        psn_http_response_t wr;
        (void)psn_authed_req("PATCH", murl, NULL, mbody, &wr);
        psn_http_free_response(&wr);
    }

    int rc = psn_share_start(&info, g_access_token);
    pthread_mutex_unlock(&g_psn_lock);
    return rc;
}

void psn_api_share_stop(void) {
    psn_share_stop();
    pthread_mutex_lock(&g_psn_lock);
    if (g_voice_party_id[0]) {
        char murl[256];
        snprintf(murl, sizeof(murl),
                 "https://m.np.playstation.com/api/sessionManager/v2/partySessions/%s/members/me",
                 g_voice_party_id);
        psn_http_response_t mr;
        (void)psn_authed_req("PATCH", murl, NULL, "{\"customData1\":\"e30=\"}", &mr);
        psn_http_free_response(&mr);
    }
    pthread_mutex_unlock(&g_psn_lock);
}

static pthread_t g_mon_tid;
static int g_mon_running = 0;
static volatile int g_mon_stop = 0;
static pthread_t g_push_tid;
static int g_push_running = 0;

static int push_valid_fqdn(const char *s) {
    static const char suffix[] = "-pushcl.np.communication.playstation.net";
    size_t slen = strlen(s ? s : "");
    size_t xlen = sizeof(suffix) - 1u;
    if (slen <= xlen || slen >= 128u) return 0;
    if (strcmp(s + slen - xlen, suffix) != 0) return 0;
    for (size_t i = 0; i < slen; ++i) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return 0;
    }
    return 1;
}

static long push_json_int(const char *json, const char *key, long defv) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return defv;
    p = strchr(p + strlen(pat), ':');
    if (!p) return defv;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '-' && (*p < '0' || *p > '9')) return defv;
    return strtol(p, NULL, 10);
}

static int push_send_and_wait_reply(psn_ws_ctx_t *ws, const char *msg, const char *tran_id,
                                    char *reply_buf, size_t reply_cap) {
    if (psn_ws_send_text(ws, msg, strlen(msg)) != 0) return -1;
    char expected[48];
    snprintf(expected, sizeof(expected), "\"tranId\":\"%s\"", tran_id);
    for (int tries = 0; tries < 10 && !g_mon_stop; ++tries) {
        int n = psn_ws_recv_text(ws, reply_buf, reply_cap, 1500);
        if (n < 0) return -1;
        if (n == 0) continue;
        if (strstr(reply_buf, expected) != NULL || strstr(reply_buf, "\"returnCode\"") != NULL) {
            return (push_json_int(reply_buf, "returnCode", -1) == 0) ? 0 : -2;
        }
        if (push_json_int(reply_buf, "method", 0) == 3001) {
            g_push_wakeup = 1;
        }
    }
    return -1;
}

static void *psn_push_thread(void *arg) {
    (void)arg;
    int reconnecting = 0;
    char *tok = (char *)malloc(4096);
    char *ehdr = (char *)malloc(4608);
    char *txbuf = (char *)malloc(4608);
    char *rxbuf = (char *)malloc(8192);
    if (!tok || !ehdr || !txbuf || !rxbuf) {
        free(tok); free(ehdr); free(txbuf); free(rxbuf);
        return NULL;
    }

    while (!g_mon_stop) {
        char aid[32] = "";
        int have_tok = 0;
        pthread_mutex_lock(&g_psn_lock);
        if (g_access_token[0] && g_account_id[0] && is_all_digits(g_account_id)) {
            snprintf(tok, 4096, "%s", g_access_token);
            snprintf(aid, sizeof(aid), "%s", g_account_id);
            have_tok = 1;
        }
        pthread_mutex_unlock(&g_psn_lock);
        if (!have_tok) {
            for (int w = 0; w < 20 && !g_mon_stop; ++w) usleep(100000u);
            continue;
        }

        /* 1. Bootstrap real Sony PushCL server address (NEVER holds g_psn_lock!) */
        snprintf(ehdr, 4608,
                 "Authorization: Bearer %s\r\n"
                 "Accept: application/json\r\n"
                 "X-PSN-APP-TYPE: MOBILE_APP.PSAPP\r\n"
                 "X-PSN-APP-VER: 26.9.2\r\n", tok);
        psn_http_response_t br;
        memset(&br, 0, sizeof(br));
        int brc = psn_http_request(
            "GET",
            "https://mobile-pushcl.np.communication.playstation.net/np/serveraddr"
            "?keepAliveStatusType=6&fields=keepAliveStatus&version=3.0",
            ehdr, NULL, 0, &br);
        char fqdn[160] = "";
        if (brc == 0 && br.status_code == 200 && br.body) {
            (void)json_get_str(br.body, "fqdn", fqdn, sizeof(fqdn));
        } else {
            net_log_printf("[push] bootstrap HTTP %d err='%s'", br.status_code, br.error);
        }
        psn_http_free_response(&br);
        if (!push_valid_fqdn(fqdn)) {
            for (int w = 0; w < 300 && !g_mon_stop; ++w) usleep(100000u);
            continue;
        }

        /* 2. Connect to Sony Push WebSocket (wss://<fqdn>/np/pushNotification, subprotocol np-pushpacket) */
        snprintf(ehdr, 4608,
                 "Authorization: Bearer %s\r\n"
                 "X-PSN-RECONNECTION: %s\r\n"
                 "X-PSN-OS-VER: 15\r\n"
                 "X-PSN-KEEP-ALIVE-STATUS-TYPE: 6\r\n"
                 "X-PSN-PROTOCOL-VERSION: 3.0\r\n"
                 "X-PSN-APP-TYPE: MOBILE_APP.PSAPP\r\n"
                 "X-PSN-APP-VER: 26.9.2\r\n",
                 tok, reconnecting ? "true" : "false");
        char werr[128] = "";
        psn_ws_ctx_t *ws = psn_ws_connect_ex(fqdn, 443u, "/np/pushNotification",
                                             "np-pushpacket", ehdr, werr, sizeof(werr));
        if (!ws) {
            net_log_printf("[push] WS fallo (%s): %s", fqdn, werr);
            for (int w = 0; w < 200 && !g_mon_stop; ++w) usleep(100000u);
            continue;
        }

        /* 3. Handshake: CHANGE_USER_STATUS (1003) + CHANGE_KEEP_ALIVE_STATUS_TYPE (1007 -> type 3) */
        int tran = 1;
        snprintf(txbuf, 4608,
                 "{\"version\":\"3.0\",\"method\":1003,\"tranId\":\"%d\","
                 "\"accountId\":%s,\"status\":\"active\",\"auth\":{\"accessToken\":\"%s\"}}",
                 tran, aid, tok);
        int hrc = push_send_and_wait_reply(ws, txbuf, "1", rxbuf, 8192);
        long ka_interval_ms = 10000;
        long ka_timeout_ms = 40000;
        if (hrc == 0) {
            tran = 2;
            snprintf(txbuf, 4608,
                     "{\"version\":\"3.0\",\"method\":1007,\"tranId\":\"%d\",\"keepAliveStatusType\":3}",
                     tran);
            hrc = push_send_and_wait_reply(ws, txbuf, "2", rxbuf, 8192);
            if (hrc == 0) {
                ka_interval_ms = push_json_int(rxbuf, "clientKeepAliveInterval", 10000);
                ka_timeout_ms = push_json_int(rxbuf, "clientKeepAliveTimeout", 40000);
                if (ka_interval_ms < 5000) ka_interval_ms = 5000;
                if (ka_interval_ms > 60000) ka_interval_ms = 60000;
                if (ka_timeout_ms < 20000) ka_timeout_ms = 20000;
                if (ka_timeout_ms > 120000) ka_timeout_ms = 120000;
            }
        }
        if (hrc != 0) {
            net_log_printf("[push] handshake fallo rc=%d (%s)", hrc, fqdn);
            psn_ws_close(ws);
            for (int w = 0; w < 200 && !g_mon_stop; ++w) usleep(100000u);
            continue;
        }

        reconnecting = 1;
        net_log_printf("[push] Sony Push WebSocket activo (%s ka=%ldms to=%ldms)",
                       fqdn, ka_interval_ms, ka_timeout_ms);

        /* 4. Live read + RFC 6455 PING/PONG keepalive loop */
        struct timespec pts_last;
        clock_gettime(CLOCK_MONOTONIC, &pts_last);
        while (!g_mon_stop) {
            /* Check quickly if session signed out or token refreshed */
            int tok_changed = 0, signed_out = 0;
            pthread_mutex_lock(&g_psn_lock);
            if (!g_access_token[0]) signed_out = 1;
            else if (strcmp(g_access_token, tok) != 0) {
                snprintf(tok, 4096, "%s", g_access_token);
                tok_changed = 1;
            }
            pthread_mutex_unlock(&g_psn_lock);
            if (signed_out) break;
            if (tok_changed) {
                tran++;
                char tid_s[16];
                snprintf(tid_s, sizeof(tid_s), "%d", tran);
                snprintf(txbuf, 4608,
                         "{\"version\":\"3.0\",\"method\":1003,\"tranId\":\"%s\","
                         "\"accountId\":%s,\"status\":\"active\",\"auth\":{\"accessToken\":\"%s\"}}",
                         tid_s, aid, tok);
                if (psn_ws_send_text(ws, txbuf, strlen(txbuf)) != 0) break;
            }

            int n = psn_ws_recv_text(ws, rxbuf, 8192, 1000);
            if (n < 0) {
                net_log_printf("[push] WS cerrado -> reconectar");
                break;
            }
            if (n > 0) {
                long meth = push_json_int(rxbuf, "method", 0);
                if (meth == 3001) {
                    char dtype[96] = "";
                    (void)json_get_str(rxbuf, "dataType", dtype, sizeof(dtype));
                    net_log_printf("[push] evento dataType='%s'", dtype[0] ? dtype : "?");
                    pthread_mutex_lock(&g_vm_lock);
                    g_friends_cache_ts = 0;
                    g_groups_cache_ts = 0;
                    pthread_mutex_unlock(&g_vm_lock);
                    g_push_wakeup = 1;
                }
            }
            struct timespec pts_now;
            clock_gettime(CLOCK_MONOTONIC, &pts_now);
            int64_t ping_age = (int64_t)(pts_now.tv_sec - pts_last.tv_sec) * 1000 +
                               (int64_t)(pts_now.tv_nsec - pts_last.tv_nsec) / 1000000;
            if (ping_age >= ka_interval_ms) {
                pts_last = pts_now;
                if (psn_ws_send_ping(ws) != 0) {
                    net_log_printf("[push] ping fallo -> reconectar");
                    break;
                }
            }
            if (psn_ws_last_rx_age_ms(ws) > (uint64_t)(ka_timeout_ms + ka_interval_ms)) {
                net_log_printf("[push] keepalive timeout -> reconectar");
                break;
            }
        }
        psn_ws_close(ws);
        for (int w = 0; w < 100 && !g_mon_stop; ++w) usleep(100000u);
    }

    free(tok); free(ehdr); free(txbuf); free(rxbuf);
    return NULL;
}

static void *psn_monitor_thread(void *arg) {
    (void)arg;
    char (*prev_fids)[32] = calloc(200, 32);
    uint8_t *prev_fon = calloc(200, 1);
    int prev_fcnt = -1;
    char (*prev_sids)[96] = calloc(16, 96);
    int prev_scnt = -1;
    char (*prev_pnames)[16][48] = calloc(16, sizeof(*prev_pnames));
    int prev_pcnt[16];
    memset(prev_pcnt, 0, sizeof(prev_pcnt));
    int prev_req_cnt = -1;
    char seen_call_sids[32][96];
    int seen_call_n = 0;
    int seen_call_next = 0;
    char recent_call_gids[8][96];
    time_t recent_call_ts[8];
    int recent_call_n = 0;
    memset(seen_call_sids, 0, sizeof(seen_call_sids));
    memset(recent_call_gids, 0, sizeof(recent_call_gids));
    memset(recent_call_ts, 0, sizeof(recent_call_ts));
    unsigned mon_tick = 0;
    unsigned jitter_seed = (unsigned)time(NULL) ^ (unsigned)getpid();

    while (!g_mon_stop && prev_fids && prev_fon && prev_sids) {
        /* Natural official PlayStation App cadence: warm caches fast on boot (0.5s), then 25-33s jittered */
        jitter_seed = jitter_seed * 1664525u + 1013904223u;
        int wait_ticks = (mon_tick == 0u) ? 5 : (250 + (int)((jitter_seed >> 16) % 80u));
        int pushed = 0;
        for (int w = 0; w < wait_ticks && !g_mon_stop; ++w) {
            if (g_push_wakeup) { g_push_wakeup = 0; pushed = 1; break; }
            usleep(100000u);
        }
        if (g_mon_stop) break;
        mon_tick++;

        psn_status_t st;
        psn_api_get_status(&st);
        if (!st.logged_in) continue;

        /* 1. Amigos conectados: cada ~85s (cada 3 ciclos) o al recibir Push / primer arranque */
        if (pushed || mon_tick == 1u || (mon_tick % 3u) == 0u) {
        char *fj = NULL;
        size_t fl = 0;
        if (psn_api_get_friends_json(&fj, &fl) == 0 && fj) {
            int n = 0;
            const char *cur = fj;
            while (n < 200 && (cur = strstr(cur, "\"accountId\":\"")) != NULL) {
                const char *obj_end = strchr(cur, '}');
                char slice[640];
                if (obj_end && (size_t)(obj_end - cur) < sizeof(slice) - 1) {
                    size_t slen = (size_t)(obj_end - cur) + 1u;
                    memcpy(slice, cur, slen);
                    slice[slen] = '\0';
                } else {
                    snprintf(slice, sizeof(slice), "%.600s", cur);
                }
                char aid[32] = "", oid[64] = "", ost[16] = "", game[96] = "";
                (void)json_get_str(slice, "accountId", aid, sizeof(aid));
                (void)json_get_str(slice, "onlineId", oid, sizeof(oid));
                (void)json_get_str(slice, "onlineStatus", ost, sizeof(ost));
                (void)json_get_str(slice, "gameTitle", game, sizeof(game));
                int is_on = (strcmp(ost, "online") == 0);
                if (prev_fcnt >= 0 && is_on) {
                    int was_on = 0;
                    for (int k = 0; k < prev_fcnt; ++k) {
                        if (strcmp(prev_fids[k], aid) == 0) { was_on = prev_fon[k]; break; }
                    }
                    if (!was_on) {
                        char msg[192];
                        if (game[0]) snprintf(msg, sizeof(msg), "PartyLink: %s conectado (%s)", oid, game);
                        else snprintf(msg, sizeof(msg), "PartyLink: %s se ha conectado", oid);
                        ps5_audio_trigger_sfx(3);
                        ps5_tv_notify_action(1, msg, "open_dm", aid);
                    }
                }
                snprintf(prev_fids[n], 32, "%s", aid);
                prev_fon[n] = (uint8_t)is_on;
                n++;
                cur += 13;
            }
            prev_fcnt = n;
            free(fj);
        }
        }

        if (g_mon_stop) break;
        usleep(500000u);
        if (g_mon_stop) break;

        /* 2. Comprobar grupos activos, llamadas iniciadas y entradas/salidas de miembros */
        char *pj = NULL;
        size_t pl = 0;
        if (psn_api_get_parties_json(&pj, &pl) == 0 && pj) {
            char (*new_sids)[96] = calloc(16, 96);
            char (*new_pnames)[16][48] = calloc(16, sizeof(*new_pnames));
            int new_pcnt[16];
            memset(new_pcnt, 0, sizeof(new_pcnt));
            int sc = 0;
            const char *cur = pj;
            while (new_sids && new_pnames && sc < 16 && (cur = strstr(cur, "\"sessionId\":\"")) != NULL) {
                char sid[96] = "", sname[64] = "";
                (void)json_get_str(cur, "sessionId", sid, sizeof(sid));
                const char *next_sid = strstr(cur + 13, "\"sessionId\":\"");
                const char *limit = next_sid ? next_sid : (cur + strlen(cur));
                const char *sn_p = strstr(cur, "\"sessionName\":\"");
                if (sn_p && sn_p < limit) (void)json_get_str(sn_p, "sessionName", sname, sizeof(sname));
                if (!sname[0]) {
                    const char *gn_p = strstr(cur, "\"groupName\":\"");
                    if (gn_p && gn_p < limit) (void)json_get_str(gn_p, "groupName", sname, sizeof(sname));
                }

                /* Collect current members of this party */
                int mc = 0;
                const char *mp = strstr(cur, "\"members\":[");
                if (mp && mp < limit) {
                    const char *me = strchr(mp, ']');
                    if (!me || me > limit) me = limit;
                    const char *op = mp;
                    while (mc < 16 && (op = strstr(op, "\"onlineId\":\"")) != NULL && op < me) {
                        char oid[48] = "";
                        if (json_get_str(op, "onlineId", oid, sizeof(oid)) && oid[0]) {
                            snprintf(new_pnames[sc][mc++], 48, "%s", oid);
                        }
                        op += 12;
                    }
                }
                new_pcnt[sc] = mc;
                snprintf(new_sids[sc], 96, "%s", sid);

                if (prev_scnt >= 0 && sid[0]) {
                    /* Active call join/leave is already handled instantaneously by voice_poll_thread */
                    int is_active_voice = (g_voice_active && g_voice_party_id[0] && strcmp(g_voice_party_id, sid) == 0);
                    int prev_idx = -1;
                    for (int k = 0; k < prev_scnt; ++k) {
                        if (strcmp(prev_sids[k], sid) == 0) { prev_idx = k; break; }
                    }
                    int already_notified_sid = 0;
                    for (int k = 0; k < seen_call_n; ++k) {
                        if (strcmp(seen_call_sids[k], sid) == 0) { already_notified_sid = 1; break; }
                    }
                    int just_left_sid = 0;
                    pthread_mutex_lock(&g_vm_lock);
                    if (g_left_party_sid[0] && strcmp(g_left_party_sid, sid) == 0) just_left_sid = 1;
                    pthread_mutex_unlock(&g_vm_lock);
                    if ((is_active_voice || just_left_sid) && !already_notified_sid) {
                        snprintf(seen_call_sids[seen_call_next], 96, "%s", sid);
                        seen_call_next = (seen_call_next + 1) % 32;
                        if (seen_call_n < 32) seen_call_n++;
                        already_notified_sid = 1;
                    }
                    if (prev_idx < 0 && !is_active_voice && !already_notified_sid) {
                        snprintf(seen_call_sids[seen_call_next], 96, "%s", sid);
                        seen_call_next = (seen_call_next + 1) % 32;
                        if (seen_call_n < 32) seen_call_n++;
                        char lgid[96] = "";
                        const char *lgp = strstr(cur, "\"linkedGroupId\":\"");
                        if (lgp && lgp < limit) (void)json_get_str(lgp, "linkedGroupId", lgid, sizeof(lgid));
                        if (lgid[0]) {
                            int slot = recent_call_n % 8;
                            snprintf(recent_call_gids[slot], 96, "%s", lgid);
                            recent_call_ts[slot] = time(NULL);
                            recent_call_n++;
                        }
                        char msg[160];
                        snprintf(msg, sizeof(msg), "PartyLink: Llamada iniciada%s%s", sname[0] ? " en " : "", sname);
                        ps5_audio_trigger_sfx(1);
                        ps5_tv_notify_action(1, msg, "join_party", sid);
                    } else if (prev_idx >= 0 && !is_active_voice) {
                        /* Notify members who joined */
                        for (int m = 0; m < mc; ++m) {
                            int found = 0;
                            for (int pm = 0; pm < prev_pcnt[prev_idx]; ++pm) {
                                if (strcmp(prev_pnames[prev_idx][pm], new_pnames[sc][m]) == 0) { found = 1; break; }
                            }
                            if (!found) {
                                char msg[192];
                                snprintf(msg, sizeof(msg), "PartyLink: %s se unió a %s", new_pnames[sc][m], sname[0] ? sname : "la llamada");
                                ps5_audio_trigger_sfx(1);
                                ps5_tv_notify_action(1, msg, "join_party", sid);
                            }
                        }
                        /* Notify members who left */
                        for (int pm = 0; pm < prev_pcnt[prev_idx]; ++pm) {
                            int found = 0;
                            for (int m = 0; m < mc; ++m) {
                                if (strcmp(prev_pnames[prev_idx][pm], new_pnames[sc][m]) == 0) { found = 1; break; }
                            }
                            if (!found) {
                                char msg[192];
                                snprintf(msg, sizeof(msg), "PartyLink: %s salió de %s", prev_pnames[prev_idx][pm], sname[0] ? sname : "la llamada");
                                ps5_audio_trigger_sfx(2);
                                ps5_tv_notify_action(2, msg, "", "");
                            }
                        }
                    }
                }
                sc++;
                cur += 13;
            }
            if (new_sids && new_pnames) {
                memcpy(prev_sids, new_sids, 16 * 96);
                memcpy(prev_pnames, new_pnames, 16 * sizeof(*new_pnames));
                memcpy(prev_pcnt, new_pcnt, sizeof(prev_pcnt));
                prev_scnt = sc;
            }
            free(new_sids);
            free(new_pnames);
            free(pj);
        }

        if (g_mon_stop) break;
        usleep(500000u);
        if (g_mon_stop) break;

        /* 3. Solicitudes de amistad: cada ~3 min (cada 6 ciclos) o al recibir Push / primer arranque (como PS App) */
        if (pushed || mon_tick == 1u || (mon_tick % 6u) == 0u) {
        char *rj = NULL;
        size_t rl = 0;
        if (psn_api_get_friend_requests_json(&rj, &rl) == 0 && rj) {
            int rc = 0;
            const char *cur = rj;
            while ((cur = strstr(cur, "\"accountId\":\"")) != NULL) { rc++; cur += 13; }
            if (prev_req_cnt >= 0 && rc > prev_req_cnt) {
                ps5_audio_trigger_sfx(3);
                ps5_tv_notify_action(3, "PartyLink: Nueva solicitud de amistad", "", "");
            }
            prev_req_cnt = rc;
            free(rj);
        }
        }
        /* 4. Mensajes sin leer en grupos: cada ~56s (cada 2 ciclos) o al recibir Push / primer arranque */
        if (pushed || mon_tick == 1u || (mon_tick % 2u) == 0u) {
        char *gj = NULL;
        size_t gl = 0;
        static char prev_unread_gids[16][96];
        static int prev_unread_n = -1;
        if (psn_api_get_groups_json(&gj, &gl) == 0 && gj) {
            char cur_unread[16][96];
            int cur_un = 0;
            const char *gp = gj;
            while (cur_un < 16 && (gp = strstr(gp, "\"groupId\":\"")) != NULL) {
                char gid[96] = "", gname[64] = "";
                (void)json_get_str(gp, "groupId", gid, sizeof(gid));
                const char *nxt = strstr(gp + 11, "\"groupId\":\"");
                const char *lim = nxt ? nxt : (gp + strlen(gp));
                const char *np = strstr(gp, "\"name\":\"");
                if (np && np < lim) (void)json_get_str(np, "name", gname, sizeof(gname));
                const char *up = strstr(gp, "\"unread\":true");
                if (up && up < lim && gid[0]) {
                    snprintf(cur_unread[cur_un++], 96, "%s", gid);
                    if (prev_unread_n >= 0) {
                        int seen = 0;
                        for (int k = 0; k < prev_unread_n; ++k)
                            if (strcmp(prev_unread_gids[k], gid) == 0) { seen = 1; break; }
                        /* Don't double-notify "Nuevo mensaje" when a party invite just fired for this group */
                        time_t now_t = time(NULL);
                        for (int k = 0; k < 8 && !seen; ++k) {
                            if (recent_call_gids[k][0] && strcmp(recent_call_gids[k], gid) == 0 &&
                                now_t >= recent_call_ts[k] && (now_t - recent_call_ts[k]) < 20) {
                                seen = 1;
                            }
                        }
                        if (!seen) {
                            char msg[160];
                            snprintf(msg, sizeof(msg), "PartyLink: Nuevo mensaje en %s", gname[0] ? gname : "un chat");
                            ps5_audio_trigger_sfx(3);
                            ps5_tv_notify_action(3, msg, "open_chat", gid);
                        }
                    }
                }
                gp += 11;
            }
            memcpy(prev_unread_gids, cur_unread, sizeof(cur_unread));
            prev_unread_n = cur_un;
            free(gj);
        }
        }
    }

    free(prev_fids);
    free(prev_fon);
    free(prev_sids);
    free(prev_pnames);
    return NULL;
}

void psn_api_start_monitor(void) {
    if (g_mon_running) return;
    g_mon_stop = 0;
    g_push_wakeup = 0;
    pthread_attr_t mattr;
    pthread_attr_init(&mattr);
    (void)pthread_attr_setstacksize(&mattr, 256u * 1024u);
    if (pthread_create(&g_mon_tid, &mattr, psn_monitor_thread, NULL) == 0) {
        g_mon_running = 1;
    }
    if (!g_push_running && pthread_create(&g_push_tid, &mattr, psn_push_thread, NULL) == 0) {
        g_push_running = 1;
    }
    pthread_attr_destroy(&mattr);
}

void psn_api_stop_monitor(void) {
    if (!g_mon_running && !g_push_running) return;
    g_mon_stop = 1;
    if (g_mon_running) {
        pthread_join(g_mon_tid, NULL);
        g_mon_running = 0;
    }
    if (g_push_running) {
        pthread_join(g_push_tid, NULL);
        g_push_running = 0;
    }
}
