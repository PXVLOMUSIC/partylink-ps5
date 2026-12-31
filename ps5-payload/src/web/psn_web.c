#include "psn_web.h"
#include "audio_cave_abi.h"
#include "net_log.h"
#include "ps5_audio.h"
#ifndef PLNK_EMBEDDED
#include "psn_ambient_mp3.h"
#endif
#include "psn_api.h"
#ifndef PLNK_EMBEDDED
#include "psn_bg_jpg.h"
#endif
#include "psn_config.h"
#include "psn_http.h"
#ifndef PLNK_EMBEDDED
#include "psn_icon_png.h"
#endif
#include "psn_ota.h"
#include "psn_share.h"
#include "psn_webrtc.h"
#include "psn_voice_fx.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>

static pthread_t g_web_tid;
static int g_web_running = 0;
static volatile int g_web_stop = 0;
static int g_listen_fd = -1;
static psn_stop_cb_t g_on_stop = NULL;
static volatile int g_slow_inflight = 0;

typedef struct {
    int type;                /* 0x00 */
    int req_id;              /* 0x04 */
    int priority;            /* 0x08 */
    int msg_id;              /* 0x0C */
    int target_id;           /* 0x10 (-1 = default/all) */
    int user_id;             /* 0x14 (-1 = active user) */
    int unk1;                /* 0x18 */
    int unk2;                /* 0x1C */
    int app_id;              /* 0x20 */
    int error_num;           /* 0x24 */
    int unk3;                /* 0x28 */
    char use_icon_image_uri; /* 0x2C */
    char message[1024];      /* 0x2D */
    char uri[1024];          /* 0x42D */
    char unkstr[1027];       /* 0x82D */
} ps5_notify_req_t;

_Static_assert(sizeof(ps5_notify_req_t) == 0xC30, "ps5_notify_req_t must be 0xC30 bytes");

int sceKernelSendNotificationRequest(int device, ps5_notify_req_t *req, size_t size, int blocking);

static int ps5_send_tv_notify(const char *text) {
    if (!text || !text[0]) return -1;
    ps5_notify_req_t req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.target_id = -1;
    req.user_id = -1;
    req.use_icon_image_uri = 0;
    snprintf(req.message, sizeof(req.message), "%s", text);
    int rc = sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
    net_log_printf("[notify] rc=%d (0x%x) msg=%.64s", rc, (unsigned)rc, req.message);
    return rc;
}

typedef struct {
    uint32_t id;
    int kind;
    uint64_t ts_ms;
    char msg[160];
    char action[24];
    char target[96];
} ui_notif_item_t;

static pthread_mutex_t g_notif_lock = PTHREAD_MUTEX_INITIALIZER;
static ui_notif_item_t g_ui_notifs[8];
static uint32_t g_ui_notif_seq = 0;
static uint64_t g_ui_fg_ms = 0;
static uint64_t g_ui_app_seen_ms = 0;
static int g_notifs_enabled = 1;

#define PARTYLINK_VERSION "v1.1.1"
static pthread_mutex_t g_upd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_diag_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_diag_running = 0;
static int g_diag_done = 0;
static int g_diag_elfldr = 0;
static int g_diag_auth = 0;
static int g_diag_psn = 0;
static int g_diag_upd_blocked = 1;
static int g_upd_checking = 0;
static int g_upd_last_check_ok = 1;
static int g_upd_checked = 0;
static int g_upd_avail = 0;
static char g_upd_latest[64] = PARTYLINK_VERSION;
static char g_upd_url[256] = "https://github.com/PXVLOMUSIC/partylink-ps5/releases/latest";
static char g_upd_eboot_url[PSN_OTA_URL_CAP] = "";
static char g_upd_elf_url[PSN_OTA_URL_CAP] = "";
static char g_upd_notes[PSN_OTA_NOTES_CAP] = "";
static char g_upd_eboot_sha[65] = "";
static char g_upd_elf_sha[65] = "";
static int g_upd_has_checksums = 0;
/* OTA install state: 0=idle, 1=downloading, 2=ready_to_close, 3=applying, -1=error */
static int g_upd_phase = 0;
static char g_upd_err[128] = "";
static int g_upd_has_eboot = 0;
static int g_upd_has_elf = 0;

static int upd_can_ota_locked(void) {
#ifdef PLNK_EMBEDDED
    return 0;
#else
    return g_upd_avail && g_upd_has_checksums &&
           g_upd_eboot_url[0] != '\0' && g_upd_elf_url[0] != '\0';
#endif
}

static void json_escape_str(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    if (!dst || cap == 0) return;
    for (size_t i = 0; src && src[i]; ++i) {
        unsigned char c = (unsigned char)src[i];
        char tmp[8];
        size_t n = 0;
        if (c == '"' || c == '\\') { tmp[0] = '\\'; tmp[1] = (char)c; n = 2; }
        else if (c == '\n') { tmp[0] = '\\'; tmp[1] = 'n'; n = 2; }
        else if (c == '\r') { tmp[0] = '\\'; tmp[1] = 'r'; n = 2; }
        else if (c == '\t') { tmp[0] = '\\'; tmp[1] = 't'; n = 2; }
        else if (c < 0x20u) {
            snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)c);
            n = 6;
        } else { tmp[0] = (char)c; n = 1; }
        if (j + n + 1 >= cap) break;
        memcpy(dst + j, tmp, n);
        j += n;
    }
    dst[j] = '\0';
}

static int ota_fetch_text(const char *url, char *out, size_t cap, size_t *out_len) {
    if (!url || !out || cap < 2 || !out_len) return -1;
    char cur_url[2048];
    if (snprintf(cur_url, sizeof(cur_url), "%s", url) >= (int)sizeof(cur_url)) return -1;
    psn_http_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int ok = 0;
    for (int hop = 0; hop < 5; ++hop) {
        memset(&resp, 0, sizeof(resp));
        int rc = psn_http_request("GET", cur_url,
            "User-Agent: PartyLink-PS5/1.1.1\r\nAccept: text/plain, */*\r\n",
            NULL, 0, &resp);
        if (rc != 0) { psn_http_free_response(&resp); return -1; }
        if ((resp.status_code == 301 || resp.status_code == 302 ||
             resp.status_code == 303 || resp.status_code == 307 ||
             resp.status_code == 308) && resp.location[0]) {
            if (strncmp(resp.location, "https://", 8) != 0 ||
                strlen(resp.location) >= sizeof(cur_url)) {
                psn_http_free_response(&resp);
                return -1;
            }
            snprintf(cur_url, sizeof(cur_url), "%s", resp.location);
            psn_http_free_response(&resp);
            continue;
        }
        if (resp.status_code == 200 && resp.body && resp.body_len > 0) ok = 1;
        break;
    }
    if (!ok || resp.body_len >= cap) {
        psn_http_free_response(&resp);
        return -1;
    }
    memcpy(out, resp.body, resp.body_len);
    out[resp.body_len] = '\0';
    *out_len = resp.body_len;
    psn_http_free_response(&resp);
    return 0;
}

#ifndef PLNK_EMBEDDED
#define OTA_UPDATE_DIR     "/data/partylink/update"
#define OTA_EBOOT_NEW      OTA_UPDATE_DIR "/eboot.bin.new"
#define OTA_ELF_NEW        OTA_UPDATE_DIR "/partylink.elf.new"
#define OTA_MIN_ARTIFACT   (100u * 1024u)

typedef struct {
    const char *root;
    char eboot_sha[65];
    char elf_sha[65];
} ota_apply_job_t;

static void ota_set_error(const char *msg) {
    pthread_mutex_lock(&g_upd_lock);
    g_upd_phase = -1;
    g_upd_has_eboot = 0;
    g_upd_has_elf = 0;
    snprintf(g_upd_err, sizeof(g_upd_err), "%s", msg ? msg : "Error de actualización.");
    pthread_mutex_unlock(&g_upd_lock);
}
#endif /* !PLNK_EMBEDDED */

static void ota_run_check_sync(void) {
    int ok_fetch = 1;
    psn_http_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int hrc = psn_http_request("GET",
        "https://api.github.com/repos/PXVLOMUSIC/partylink-ps5/releases/latest",
        "User-Agent: PartyLink-PS5/1.1.1\r\nAccept: application/vnd.github+json\r\n",
        NULL, 0, &resp);
    if (hrc == 0 && resp.status_code == 200 && resp.body && resp.body_len > 0) {
        psn_ota_release_t *rel = (psn_ota_release_t *)calloc(1, sizeof(*rel));
        if (rel && psn_ota_parse_release_json(resp.body, resp.body_len, rel) == 0) {
            int avail = psn_ota_version_newer(rel->tag, PARTYLINK_VERSION);
            char eboot_sha[65] = "", elf_sha[65] = "";
            int have_eboot_sha = 0, have_elf_sha = 0;

            if (avail && rel->has_eboot && rel->has_elf) {
                char sums_eboot[65] = "", sums_elf[65] = "";
                int sums_eboot_ok = 0, sums_elf_ok = 0;
                if (rel->has_sums) {
                    size_t sums_cap = 32768u;
                    char *sums = (char *)malloc(sums_cap + 1u);
                    size_t sums_len = 0;
                    if (sums && ota_fetch_text(rel->sums_url, sums, sums_cap, &sums_len) == 0) {
                        sums_eboot_ok = psn_ota_parse_sums(sums, sums_len, "eboot.bin", sums_eboot);
                        sums_elf_ok = psn_ota_parse_sums(sums, sums_len, "partylink.elf", sums_elf);
                    }
                    free(sums);
                }
                if (sums_eboot_ok) {
                    snprintf(eboot_sha, sizeof(eboot_sha), "%s", sums_eboot);
                    have_eboot_sha = 1;
                } else if (rel->has_eboot_api_sha) {
                    snprintf(eboot_sha, sizeof(eboot_sha), "%s", rel->eboot_api_sha);
                    have_eboot_sha = 1;
                }
                if (sums_elf_ok) {
                    snprintf(elf_sha, sizeof(elf_sha), "%s", sums_elf);
                    have_elf_sha = 1;
                } else if (rel->has_elf_api_sha) {
                    snprintf(elf_sha, sizeof(elf_sha), "%s", rel->elf_api_sha);
                    have_elf_sha = 1;
                }
                if (sums_eboot_ok && rel->has_eboot_api_sha &&
                    !psn_ota_hex_equal(sums_eboot, rel->eboot_api_sha)) {
                    have_eboot_sha = 0;
                }
                if (sums_elf_ok && rel->has_elf_api_sha &&
                    !psn_ota_hex_equal(sums_elf, rel->elf_api_sha)) {
                    have_elf_sha = 0;
                }
            }
            int checksums_ok = have_eboot_sha && have_elf_sha &&
                               psn_ota_hex_valid(eboot_sha) && psn_ota_hex_valid(elf_sha);

            pthread_mutex_lock(&g_upd_lock);
            int can_ota = upd_can_ota_locked();
            if (g_upd_phase == 0 || g_upd_phase == -1) {
                snprintf(g_upd_latest, sizeof(g_upd_latest), "%s", rel->tag);
                if (rel->html_url[0]) snprintf(g_upd_url, sizeof(g_upd_url), "%s", rel->html_url);
                snprintf(g_upd_eboot_url, sizeof(g_upd_eboot_url), "%s", rel->has_eboot ? rel->eboot_url : "");
                snprintf(g_upd_elf_url, sizeof(g_upd_elf_url), "%s", rel->has_elf ? rel->elf_url : "");
                snprintf(g_upd_notes, sizeof(g_upd_notes), "%s", rel->notes);
                snprintf(g_upd_eboot_sha, sizeof(g_upd_eboot_sha), "%s", checksums_ok ? eboot_sha : "");
                snprintf(g_upd_elf_sha, sizeof(g_upd_elf_sha), "%s", checksums_ok ? elf_sha : "");
                g_upd_has_checksums = checksums_ok;
                g_upd_has_eboot = 0;
                g_upd_has_elf = 0;
                g_upd_avail = avail;
                g_upd_phase = 0;
                g_upd_err[0] = '\0';
                g_upd_checked = 1;
                can_ota = upd_can_ota_locked();
            }
            pthread_mutex_unlock(&g_upd_lock);
            net_log_printf("[update] GitHub latest=%s current=%s avail=%d assets(eb=%d elf=%d sums=%d) checksums=%d can_ota=%d notes_trunc=%d",
                           rel->tag, PARTYLINK_VERSION, avail, rel->has_eboot, rel->has_elf,
                           rel->has_sums, checksums_ok, can_ota, rel->notes_truncated);
        } else {
            ok_fetch = 0;
            net_log_printf("[update] GitHub release JSON invalido");
        }
        free(rel);
    } else {
        ok_fetch = 0;
        net_log_printf("[update] GitHub check failed rc=%d http=%d err=%s",
                       hrc, resp.status_code, resp.error);
    }
    psn_http_free_response(&resp);
    pthread_mutex_lock(&g_upd_lock);
    g_upd_last_check_ok = ok_fetch;
    g_upd_checking = 0;
    pthread_mutex_unlock(&g_upd_lock);
}

#ifndef PLNK_EMBEDDED
static void *ota_check_thread(void *arg) {
    (void)arg;
    ota_run_check_sync();
    return NULL;
}

/* Async network / DNS / elfldr diagnostic for Settings -> Test de red
 * mode: 0 = raw system DNS (for update-block check), 1 = loopback literal, 2 = PartyLink PSN resolver (with UDP/DoH bypass)
 */
static int diag_probe_host(const char *host, const char *port_str, int mode, int timeout_ms) {
    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_port = htons((uint16_t)atoi(port_str));

    if (mode == 2) {
        uint32_t ip_be = 0;
        if (psn_dns_resolve_ipv4(host, &ip_be, NULL, 0) != 0) {
            return 0;
        }
        target.sin_addr.s_addr = ip_be;
    } else {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
            return 0;
        }
        struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
        uint32_t ip = ntohl(sin->sin_addr.s_addr);
        if (mode == 0 && (ip == 0u || (ip >> 24) == 127u || ip == 0x3ed22675u ||
                          ip == 0xa5e35391u || ip == 0xc0f1dd4fu || ip == 0xa8eb5c6cu)) {
            freeaddrinfo(res);
            return 0;
        }
        target = *sin;
        freeaddrinfo(res);
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return 0;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&target, sizeof(target));
    int ok = 0;
    if (rc == 0) {
        ok = 1;
    } else if (errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        if (select(fd + 1, NULL, &wfds, NULL, &tv) > 0) {
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                ok = 1;
            }
        }
    }
    close(fd);
    return ok;
}

static void *net_diag_thread(void *arg) {
    (void)arg;
    int elf = diag_probe_host("127.0.0.1", "9021", 1, 900);
    int auth = diag_probe_host("ca.account.sony.com", "443", 2, 2200);
    int psn = diag_probe_host("m.np.playstation.com", "443", 2, 2200);
    int upd_open = diag_probe_host("fus01.ps5.update.playstation.net", "443", 0, 1500);
    pthread_mutex_lock(&g_diag_lock);
    g_diag_elfldr = elf;
    g_diag_auth = auth;
    g_diag_psn = psn;
    g_diag_upd_blocked = upd_open ? 0 : 1;
    g_diag_done = 1;
    g_diag_running = 0;
    pthread_mutex_unlock(&g_diag_lock);
    net_log_printf("[diag] elfldr=%d auth=%d psn=%d upd_blocked=%d", elf, auth, psn, upd_open ? 0 : 1);
    return NULL;
}

static int http_download_verified(const char *url, const char *dst_path,
                                  const char *expected_sha, int require_elf) {
    char cur_url[2048];
    if (!url || !dst_path || !expected_sha || strlen(url) >= sizeof(cur_url)) return -1;
    snprintf(cur_url, sizeof(cur_url), "%s", url);
    psn_http_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int ok = 0;
    for (int hop = 0; hop < 5; ++hop) {
        memset(&resp, 0, sizeof(resp));
        int rc = psn_http_request("GET", cur_url,
            "User-Agent: PartyLink-PS5/1.1.1\r\nAccept: application/octet-stream\r\n",
            NULL, 0, &resp);
        if (rc != 0) {
            net_log_printf("[update] HTTP fallo hop=%d rc=%d err=%s", hop, rc, resp.error);
            psn_http_free_response(&resp);
            return -1;
        }
        if ((resp.status_code == 301 || resp.status_code == 302 ||
             resp.status_code == 303 || resp.status_code == 307 ||
             resp.status_code == 308) && resp.location[0]) {
            if (strncmp(resp.location, "https://", 8) != 0 ||
                strlen(resp.location) >= sizeof(cur_url)) {
                net_log_printf("[update] Redireccion rechazada (no HTTPS o demasiado larga)");
                psn_http_free_response(&resp);
                return -2;
            }
            snprintf(cur_url, sizeof(cur_url), "%s", resp.location);
            psn_http_free_response(&resp);
            continue;
        }
        if (resp.status_code == 200 && resp.body && resp.body_len >= OTA_MIN_ARTIFACT) {
            ok = 1;
        } else {
            net_log_printf("[update] Descarga HTTP inesperada status=%d len=%zu",
                           resp.status_code, resp.body_len);
        }
        break;
    }
    if (!ok) {
        psn_http_free_response(&resp);
        return -2;
    }

    char part_path[512];
    if (snprintf(part_path, sizeof(part_path), "%s.part", dst_path) >= (int)sizeof(part_path)) {
        psn_http_free_response(&resp);
        return -4;
    }
    (void)unlink(part_path);
    (void)unlink(dst_path);
    int fd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) {
        psn_http_free_response(&resp);
        return -4;
    }
    size_t off = 0;
    int write_rc = 0;
    while (off < resp.body_len) {
        ssize_t w = write(fd, resp.body + off, resp.body_len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { write_rc = -5; break; }
        off += (size_t)w;
    }
    if (write_rc == 0 && fsync(fd) != 0) write_rc = -5;
    if (close(fd) != 0 && write_rc == 0) write_rc = -5;
    psn_http_free_response(&resp);
    if (write_rc != 0) {
        (void)unlink(part_path);
        return write_rc;
    }

    int vrc = psn_ota_verify_file(part_path, require_elf, expected_sha, OTA_MIN_ARTIFACT);
    if (vrc != 0) {
        net_log_printf("[update] Verificacion fallida para %s (rc=%d)", dst_path, vrc);
        (void)unlink(part_path);
        return -3;
    }
    if (rename(part_path, dst_path) != 0) {
        (void)unlink(part_path);
        return -4;
    }
    return 0;
}

static void *ota_download_thread(void *arg) {
    (void)arg;
    char eu[PSN_OTA_URL_CAP], pu[PSN_OTA_URL_CAP], es[65], ps[65];
    int valid_job = 0;
    pthread_mutex_lock(&g_upd_lock);
    snprintf(eu, sizeof(eu), "%s", g_upd_eboot_url);
    snprintf(pu, sizeof(pu), "%s", g_upd_elf_url);
    snprintf(es, sizeof(es), "%s", g_upd_eboot_sha);
    snprintf(ps, sizeof(ps), "%s", g_upd_elf_sha);
    g_upd_has_eboot = 0;
    g_upd_has_elf = 0;
    g_upd_err[0] = '\0';
    valid_job = eu[0] && pu[0] &&
                psn_ota_hex_valid(es) && psn_ota_hex_valid(ps);
    pthread_mutex_unlock(&g_upd_lock);

    (void)mkdir("/data", 0755);
    (void)mkdir("/data/partylink", 0700);
    (void)mkdir("/data/partylink/update", 0700);
    (void)unlink(OTA_EBOOT_NEW);
    (void)unlink(OTA_ELF_NEW);
    (void)unlink(OTA_EBOOT_NEW ".part");
    (void)unlink(OTA_ELF_NEW ".part");

    if (!valid_job) {
        ota_set_error("Sin paquete OTA verificado.");
        return NULL;
    }
    net_log_printf("[update] Descargando y verificando eboot.bin...");
    int rc = http_download_verified(eu, OTA_EBOOT_NEW, es, 0);
    if (rc != 0) {
        net_log_printf("[update] Error eboot.bin rc=%d", rc);
        ota_set_error("Error al descargar o verificar eboot.bin.");
        return NULL;
    }
    net_log_printf("[update] Descargando y verificando partylink.elf...");
    rc = http_download_verified(pu, OTA_ELF_NEW, ps, 1);
    if (rc != 0) {
        net_log_printf("[update] Error partylink.elf rc=%d", rc);
        (void)unlink(OTA_EBOOT_NEW);
        ota_set_error("Error al descargar o verificar partylink.elf.");
        return NULL;
    }
    pthread_mutex_lock(&g_upd_lock);
    if (g_upd_phase == 1) {
        g_upd_has_eboot = 1;
        g_upd_has_elf = 1;
        g_upd_phase = 2; /* verified and ready for BigApp clean exit */
        g_upd_err[0] = '\0';
    }
    pthread_mutex_unlock(&g_upd_lock);
    net_log_printf("[update] Descarga verificada (eboot=1 elf=1). Listo para aplicar.");
    return NULL;
}

static int ota_stage_artifact(const char *src, const char *stage, const char *expected_sha,
                              int require_elf) {
    char part[512];
    if (snprintf(part, sizeof(part), "%s.part", stage) >= (int)sizeof(part)) return -1;
    (void)unlink(part);
    (void)unlink(stage);
    if (psn_ota_copy_file(src, part, 0755) != 0) { (void)unlink(part); return -2; }
    int vrc = psn_ota_verify_file(part, require_elf, expected_sha, OTA_MIN_ARTIFACT);
    if (vrc != 0) {
        (void)unlink(part);
        return -3;
    }
    if (rename(part, stage) != 0) {
        (void)unlink(part);
        return -4;
    }
    return 0;
}

static void *ota_apply_thread(void *arg) {
    ota_apply_job_t *job = (ota_apply_job_t *)arg;
    int failed = 0;
    char err[128] = "";

    char app[96], service[96], app_stage[112], service_stage[112];
    snprintf(app,sizeof(app),"%s/eboot.bin",job->root);
    snprintf(service,sizeof(service),"%s/assets/partylink.elf",job->root);
    snprintf(app_stage,sizeof(app_stage),"%s.ota_new",app);
    snprintf(service_stage,sizeof(service_stage),"%s.ota_new",service);
    net_log_printf("[update] destino %s",job->root);
    /*
     * Stage both files beside their final destinations first. This verifies
     * write permissions and free space before touching the current install.
     */
    if (ota_stage_artifact(OTA_EBOOT_NEW, app_stage, job->eboot_sha, 0) != 0) {
        failed = 1;
        snprintf(err, sizeof(err), "No se pudo preparar eboot.bin.");
    } else if (ota_stage_artifact(OTA_ELF_NEW, service_stage, job->elf_sha, 1) != 0) {
        failed = 1;
        (void)unlink(app_stage);
        snprintf(err, sizeof(err), "No se pudo preparar partylink.elf.");
    }

    if (!failed) {
        /* Wait until the BigApp stops polling /api/live?fg= (user closed it cleanly via PS button)
           so Sony NEVER shows "Something went wrong with this game or app". */
        net_log_printf("[update] Archivos listos; esperando cierre limpio de PartyLink (sin latido 4.5s)...");
        {
            struct timeval tv0;
            gettimeofday(&tv0, NULL);
            uint64_t t0 = (uint64_t)tv0.tv_sec * 1000ULL + (uint64_t)(tv0.tv_usec / 1000);
            pthread_mutex_lock(&g_notif_lock);
            g_ui_app_seen_ms = t0;
            pthread_mutex_unlock(&g_notif_lock);
        }
        int waited_ms = 0;
        for (;;) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            uint64_t now_t = (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
            pthread_mutex_lock(&g_notif_lock);
            uint64_t last_seen = g_ui_app_seen_ms;
            pthread_mutex_unlock(&g_notif_lock);
            if (now_t >= last_seen + 4500ULL) break;
            if (waited_ms >= 300000) break; /* 5 min safety cap */
            usleep(200000u);
            waited_ms += 200;
        }
        usleep(500000u);
        const char *active=psn_ota_active_root();
        if (!active || strcmp(active,job->root)) {
            failed=1;
            snprintf(err,sizeof(err),"La instalación activa ha cambiado.");
        } else if (psn_ota_swap_files(app_stage, app,
                               service_stage, service,
                               err, sizeof(err)) != 0) {
            failed = 1;
        }
    }

    if (failed) {
        (void)unlink(app_stage);
        (void)unlink(service_stage);

        (void)unlink(OTA_EBOOT_NEW);
        (void)unlink(OTA_ELF_NEW);
        if (!err[0]) snprintf(err, sizeof(err), "Error al instalar la actualización.");
        net_log_printf("[update] %s", err);
        ota_set_error(err);
        (void)ps5_send_tv_notify("PartyLink: Error al instalar actualizacion.");
        free(job);
        return NULL;
    }

    (void)unlink(OTA_EBOOT_NEW);
    (void)unlink(OTA_ELF_NEW);
    net_log_printf("[update] Instalacion completada con exito! Notificando y cerrando demonio...");
    (void)ps5_send_tv_notify("PartyLink actualizado correctamente! Ya puedes abrir la aplicacion.");
    usleep(500000u);
    if (g_on_stop) g_on_stop();
    free(job);
    return NULL;
}
#endif /* !PLNK_EMBEDDED */

static uint64_t web_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

void ps5_tv_notify_action(int kind, const char *text, const char *action, const char *target) {
    if (!text || !text[0]) return;
    uint64_t now = web_now_ms();
    int send_sys = 1;
    const char *act = action ? action : "";
    const char *tgt = target ? target : "";
    pthread_mutex_lock(&g_notif_lock);
    if (!g_notifs_enabled) {
        pthread_mutex_unlock(&g_notif_lock);
        return;
    }
    /* Deduplicate identical notifications or repeated invites for the same target within 25s */
    for (int i = 0; i < 8; ++i) {
        const ui_notif_item_t *prev = &g_ui_notifs[i];
        if (!prev->id || now < prev->ts_ms || (now - prev->ts_ms) > 25000ULL) continue;
        if (strcmp(prev->msg, text) == 0 ||
            (act[0] && tgt[0] && strcmp(prev->action, act) == 0 && strcmp(prev->target, tgt) == 0)) {
            pthread_mutex_unlock(&g_notif_lock);
            return;
        }
    }
    uint32_t id = ++g_ui_notif_seq;
    ui_notif_item_t *slot = &g_ui_notifs[id & 7u];
    slot->id = id;
    slot->kind = kind ? kind : 4;
    slot->ts_ms = now;
    snprintf(slot->msg, sizeof(slot->msg), "%s", text);
    snprintf(slot->action, sizeof(slot->action), "%s", act);
    snprintf(slot->target, sizeof(slot->target), "%s", tgt);
    /* When PartyLink UI is in foreground, show ONLY styled in-app cards (zero PS5 debug banners!) */
    if (g_ui_fg_ms && now >= g_ui_fg_ms && (now - g_ui_fg_ms) < 5000ULL) {
        send_sys = 0;
    }
    pthread_mutex_unlock(&g_notif_lock);
    if (send_sys) {
        (void)ps5_send_tv_notify(text);
    }
}

void ps5_tv_notify(const char *text) {
    ps5_tv_notify_action(0, text, "", "");
}

#ifndef PLNK_EMBEDDED
static const char INDEX_HTML[] =
"<!doctype html><html lang='es'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<meta name='theme-color' content='#050814'>"
"<meta name='apple-mobile-web-app-capable' content='yes'>"
"<link rel='manifest' href='/manifest.json'>"
"<link rel='apple-touch-icon' href='/icon.png'>"
"<link rel='icon' type='image/png' href='/icon.png'>"
"<title>PartyLink · PS5</title>"
"<style>"
":root{--bg:#050814;--card:rgba(11,17,34,.82);--card2:rgba(20,30,54,.82);--bd:rgba(255,255,255,.08);"
"--tx:#f1f5f9;--mut:#94a3b8;--ps:#0070d1;--ps2:#38bdf8;--vio:#a855f7;--ac-rgb:56,189,248;--ok:#22c55e;--warn:#f59e0b;--err:#ef4444}"
"*{box-sizing:border-box}"
"*::-webkit-scrollbar{width:6px;height:6px}"
"*::-webkit-scrollbar-track{background:transparent}"
"*::-webkit-scrollbar-thumb{background:rgba(var(--ac-rgb),.3);border-radius:999px}"
"*::-webkit-scrollbar-thumb:hover{background:rgba(var(--ac-rgb),.55)}"
"body{margin:0;padding:18px 16px 28px;font-family:Inter,system-ui,-apple-system,Segoe UI,Roboto,sans-serif;"
"background:radial-gradient(ellipse at 18% 0%,rgba(var(--ac-rgb),.14),transparent 45%),"
"radial-gradient(ellipse at 85% 10%,rgba(168,85,247,.1),transparent 42%),"
"linear-gradient(180deg,rgba(5,8,20,.8),rgba(5,8,20,.95)),url('/bg.jpg') center/cover fixed no-repeat var(--bg);"
"color:var(--tx);min-height:100vh;-webkit-font-smoothing:antialiased}"
".wrap{max-width:1420px;margin:0 auto}"
".top{position:relative;display:flex;justify-content:space-between;align-items:center;"
"gap:12px;flex-wrap:wrap;margin-bottom:14px;padding:10px 16px;border-radius:18px;background:rgba(10,16,32,.82);"
"backdrop-filter:blur(18px);-webkit-backdrop-filter:blur(18px);border:1px solid rgba(255,255,255,.1);"
"box-shadow:0 12px 38px rgba(0,0,0,.48),inset 0 1px 0 rgba(255,255,255,.07);overflow:hidden}"
".top::before{content:'';position:absolute;top:0;left:12%;right:12%;height:1px;"
"background:linear-gradient(90deg,transparent,var(--ps2),var(--vio),transparent);opacity:.85}"
".brand{display:flex;align-items:center;gap:11px}.logo{width:40px;height:40px;border-radius:12px;"
"box-shadow:0 0 18px rgba(var(--ac-rgb),.28);border:1px solid rgba(var(--ac-rgb),.45)}"
"h1{font-size:1.12rem;margin:0;letter-spacing:-.02em;font-weight:750;"
"background:linear-gradient(90deg,#f8fafc,var(--ps2));-webkit-background-clip:text;-webkit-text-fill-color:transparent}"
"p.sub{margin:2px 0 0;font-size:.72rem;color:var(--mut)}"
".pill{display:inline-flex;align-items:center;gap:7px;padding:5px 11px;border-radius:999px;font-size:.74rem;"
"font-weight:600;background:rgba(15,23,42,.74);border:1px solid var(--bd);color:var(--tx)}"
".ping{font-variant-numeric:tabular-nums;color:var(--ps2);font-size:.72rem;padding:4px 9px;border-radius:999px;"
"background:rgba(var(--ac-rgb),.09);border:1px solid rgba(var(--ac-rgb),.26)}"
".dot{width:8px;height:8px;border-radius:50%;background:var(--mut);flex-shrink:0}"
".dot.on{background:var(--ok);box-shadow:0 0 10px var(--ok)}"
".grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px;align-items:start}"
"@media(max-width:860px){.grid{grid-template-columns:1fr}}"
".grid3{display:grid;grid-template-columns:335px 1fr 355px;gap:14px;align-items:start}"
".col{display:flex;flex-direction:column;gap:14px;min-width:0}"
"@media(max-width:1080px){.grid3{grid-template-columns:1fr}}"
".card{position:relative;background:linear-gradient(180deg,rgba(255,255,255,.032),transparent 26%),rgba(11,17,34,.85);"
"backdrop-filter:blur(12px);-webkit-backdrop-filter:blur(12px);"
"border:1px solid rgba(255,255,255,.08);border-radius:18px;padding:15px 17px;"
"box-shadow:0 10px 30px rgba(0,0,0,.42),inset 0 1px 0 rgba(255,255,255,.05);"
"transition:border-color .2s ease,box-shadow .22s ease}"
".card:hover{border-color:rgba(var(--ac-rgb),.55);box-shadow:0 14px 36px rgba(0,0,0,.52),0 0 22px rgba(var(--ac-rgb),.16)}"
".card h2{font-size:.96rem;margin:0 0 4px;display:flex;justify-content:space-between;align-items:center;letter-spacing:-.01em;font-weight:700}"
".hint{font-size:.76rem;color:var(--mut);margin:0 0 10px;line-height:1.42}.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:8px 0}"
".seg{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;width:100%;margin:10px 0}"
".seg button{flex-direction:column;gap:2px;line-height:1.25;padding:9px 8px;text-align:center}"
"button,a.btn{background:var(--card2);color:var(--tx);border:1px solid var(--bd);border-radius:10px;padding:7px 12px;"
"cursor:pointer;font-weight:600;font-size:.8rem;transition:all .15s ease;text-decoration:none;display:inline-flex;align-items:center;justify-content:center;gap:6px}"
"button:hover,a.btn:hover{border-color:rgba(var(--ac-rgb),.65);background:rgba(var(--ac-rgb),.12);transform:translateY(-1px)}"
"button:focus-visible,a.btn:focus-visible,input:focus-visible,select:focus-visible{outline:2px solid var(--ps2);outline-offset:1px}"
"button.active{background:linear-gradient(135deg,var(--ps2),var(--vio));border-color:rgba(var(--ac-rgb),.6);color:#fff;box-shadow:0 4px 16px rgba(var(--ac-rgb),.3)}"
"button.ok{background:linear-gradient(135deg,#15803d,#16a34a);border-color:#4ade80;color:#fff;box-shadow:0 3px 12px rgba(22,163,74,.25)}"
"button.danger{background:rgba(153,27,27,.82);border-color:rgba(248,113,113,.45);color:#fff}button.sm{padding:5px 9px;font-size:.73rem;border-radius:9px}"
"button.fav.on{color:#facc15;border-color:rgba(250,204,21,.55);background:rgba(250,204,21,.14)}"
"input[type=range]{flex:1;height:6px;border-radius:999px;background:linear-gradient(90deg,var(--ps2),var(--vio));outline:none;accent-color:var(--ps2);cursor:pointer}"
".eq{display:flex;align-items:flex-end;gap:4px;height:50px;padding:7px 10px;background:rgba(4,7,17,.74);"
"border:1px solid var(--bd);border-radius:12px;margin:10px 0;box-shadow:inset 0 2px 10px rgba(0,0,0,.45)}"
".eqb{flex:1;min-width:5px;height:4%;border-radius:4px 4px 2px 2px;"
"background:linear-gradient(180deg,#fff 0%,var(--ps2) 38%,var(--vio) 100%);"
"box-shadow:0 0 7px rgba(var(--ac-rgb),.34);transition:height .18s linear;will-change:height}"
".msgs{display:flex;flex-direction:column;gap:8px;padding:10px 6px}"
".msg{max-width:78%;padding:8px 12px;border-radius:14px;font-size:.83rem;line-height:1.38;border:1px solid var(--bd);background:rgba(26,36,58,.78)}"
".msg.me{background:linear-gradient(135deg,rgba(var(--ac-rgb),.28),rgba(168,85,247,.26));border-color:rgba(var(--ac-rgb),.4)}"
".msg b{display:block;font-size:.7rem;color:var(--ps2);margin-bottom:2px}"
"input[type=password],input[type=text]{flex:1;min-width:140px;"
"background:rgba(4,7,17,.78);color:var(--tx);border:1px solid var(--bd);border-radius:10px;padding:8px 11px;font-size:.82rem;outline:none;transition:border-color .15s}"
"input:focus{border-color:var(--ps2)}"
".vu{height:9px;background:rgba(4,7,17,.85);border-radius:999px;overflow:hidden;border:1px solid var(--bd);margin:10px 0 8px}"
".vuf{height:100%;width:0%;background:linear-gradient(90deg,var(--ok),var(--warn) 75%,var(--err));transition:width .07s linear;will-change:width}"
".metrics{display:grid;grid-template-columns:repeat(3,1fr);gap:8px;margin-top:8px}"
".m{background:rgba(4,7,17,.58);border:1px solid var(--bd);border-radius:12px;padding:8px 10px;font-size:.71rem;color:var(--mut);min-width:0;overflow-wrap:anywhere}"
".m b{display:block;color:var(--tx);font-size:.84rem;margin-top:2px;font-variant-numeric:tabular-nums;overflow-wrap:anywhere}"
".list{max-height:260px;overflow-y:auto;margin-top:8px;border-top:1px solid var(--bd);scrollbar-width:thin;scrollbar-color:rgba(var(--ac-rgb),.3) transparent}"
".item{display:flex;justify-content:space-between;align-items:center;padding:8px 6px;border-bottom:1px solid rgba(255,255,255,.06);gap:8px;font-size:.82rem;transition:background .14s}"
".item:hover{background:rgba(var(--ac-rgb),.05)}"
".item.onf{background:rgba(var(--ac-rgb),.055);border-radius:10px;padding:8px;border:1px solid rgba(var(--ac-rgb),.2);margin-bottom:4px}"
".item.gfav{background:rgba(250,204,21,.075);border:1px solid rgba(250,204,21,.34);border-radius:10px;padding:9px 8px;margin-bottom:5px}"
".tag{font-size:.69rem;padding:2px 8px;border-radius:999px;background:rgba(var(--ac-rgb),.1);color:var(--ps2);border:1px solid rgba(var(--ac-rgb),.22);font-weight:600}"
".notifs{position:fixed;top:84px;right:18px;display:flex;flex-direction:column;gap:10px;z-index:120;max-width:340px;pointer-events:none}"
".notif{position:relative;overflow:hidden;display:flex;align-items:center;gap:11px;background:rgba(11,17,34,.95);backdrop-filter:blur(14px);"
"border:1px solid rgba(var(--ac-rgb),.4);border-left:4px solid var(--ps2);border-radius:14px;padding:11px 14px;"
"box-shadow:0 12px 30px rgba(0,0,0,.55);color:#fff;animation:psIn .22s ease-out}"
".notif::after{content:'';position:absolute;left:0;bottom:0;height:2px;width:100%;background:var(--ps2);animation:nbar 4.2s linear forwards}"
"@keyframes nbar{from{width:100%}to{width:0%}}"
".nico{width:34px;height:34px;border-radius:50%;background:rgba(var(--ac-rgb),.18);display:grid;place-items:center;font-size:1rem;flex-shrink:0}"
".nttl{font-size:.83rem;font-weight:700;line-height:1.25}.nsub{font-size:.74rem;color:#94a3b8;margin-top:2px}"
"@keyframes psIn{from{opacity:0;transform:translateX(24px)}to{opacity:1;transform:none}}"
".tabs{display:flex;gap:6px;margin:0 auto 14px;padding:5px;width:fit-content;border-radius:999px;"
"background:rgba(10,16,32,.8);backdrop-filter:blur(14px);border:1px solid rgba(255,255,255,.09);flex-wrap:wrap;justify-content:center;"
"box-shadow:0 8px 24px rgba(0,0,0,.35)}"
".tab{padding:8px 18px;border-radius:999px;background:transparent;border:1px solid transparent;color:var(--mut);font-weight:700;font-size:.82rem}"
".tab:hover{color:var(--tx);background:rgba(var(--ac-rgb),.08);transform:none}"
".tab.on{background:linear-gradient(135deg,var(--ps2),var(--vio));color:#fff;border-color:rgba(var(--ac-rgb),.6);box-shadow:0 4px 16px rgba(var(--ac-rgb),.32)}"
".pane{display:none;animation:fadeIn .18s ease-out}.pane.on{display:block}"
"@keyframes fadeIn{from{opacity:.4;transform:translateY(4px)}to{opacity:1;transform:none}}"
".shstage{background:radial-gradient(circle at 50% 45%,rgba(var(--ac-rgb),.12),rgba(168,85,247,.06) 45%,rgba(2,6,23,.95) 80%);"
"border:1px solid rgba(var(--ac-rgb),.28);border-radius:14px;min-height:360px;display:flex;flex-direction:column;"
"align-items:center;justify-content:center;padding:18px;text-align:center;position:relative;transition:.2s;"
"box-shadow:inset 0 0 36px rgba(var(--ac-rgb),.06)}"
".shstage.big{min-height:540px}"
".pip{position:fixed;right:18px;bottom:18px;width:320px;background:rgba(2,6,23,.95);border:1px solid var(--ps2);"
"border-radius:14px;padding:10px;box-shadow:0 16px 36px rgba(0,0,0,.65);z-index:115;display:none;backdrop-filter:blur(12px);touch-action:none}"
".pip.on{display:block}"
".pip.tl{left:18px;top:18px;right:auto;bottom:auto}"
".pip.tr{right:18px;top:18px;left:auto;bottom:auto}"
".pip.bl{left:18px;bottom:18px;right:auto;top:auto}"
".pip.br{right:18px;bottom:18px;left:auto;top:auto}"
".pip.side-l{left:12px;top:86px;bottom:18px;right:auto;width:34vw;max-width:460px;min-width:260px}"
".pip.side-r{right:12px;top:86px;bottom:18px;left:auto;width:34vw;max-width:460px;min-width:260px}"
".piphdr{display:flex;justify-content:space-between;align-items:center;margin-bottom:6px;cursor:grab;user-select:none}"
".piphdr:active{cursor:grabbing}"
".pipctl{display:flex;gap:3px;flex-wrap:wrap;margin-top:6px;align-items:center;justify-content:space-between}"
"button:disabled{opacity:.32;cursor:not-allowed;transform:none!important;box-shadow:none!important;filter:grayscale(.6)}"
".vpill{display:inline-flex;align-items:center;gap:7px;padding:5px 11px;border-radius:999px;font-size:.75rem;font-weight:700;"
"background:rgba(15,23,42,.85);border:1px solid var(--bd);color:var(--mut);transition:.2s}"
".vpill.on{background:rgba(34,197,94,.16);border-color:rgba(74,222,128,.55);color:#86efac;box-shadow:0 0 16px rgba(34,197,94,.2)}"
".vpill.wait{background:rgba(245,158,11,.15);border-color:rgba(251,191,36,.5);color:#fde68a}"
".vpill.err{background:rgba(239,68,68,.18);border-color:rgba(248,113,113,.55);color:#fca5a5}"
".dot.wait{background:var(--warn);box-shadow:0 0 10px var(--warn);animation:pulse 1s infinite}"
".dot.err{background:var(--err);box-shadow:0 0 10px var(--err)}"
"@keyframes pulse{0%,100%{opacity:1}50%{opacity:.35}}"
".modalbg{position:fixed;inset:0;background:rgba(2,6,23,.72);backdrop-filter:blur(8px);display:none;align-items:center;justify-content:center;z-index:150;padding:16px}"
".modalbg.on{display:flex}"
".modal{width:100%;max-width:420px;background:rgba(11,17,34,.96);border:1px solid rgba(var(--ac-rgb),.45);border-radius:18px;padding:18px;box-shadow:0 24px 60px rgba(0,0,0,.65)}"
".trow{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin-top:10px;text-align:center}"
".tbox{background:rgba(4,7,17,.65);border:1px solid var(--bd);border-radius:10px;padding:8px 6px;font-size:.76rem}"
".tbox b{display:block;font-size:1rem;margin-top:2px}"
".sec{font-size:.66rem;font-weight:700;letter-spacing:.08em;color:var(--mut);text-transform:uppercase;padding:8px 4px 4px;display:flex;align-items:center;gap:6px}"
".sec::after{content:'';flex:1;height:1px;background:var(--bd)}"
".ico{width:15px;height:15px;flex-shrink:0;vertical-align:middle}"
".qbtn{padding:5px 10px;border-radius:999px;font-size:.74rem;gap:5px;background:rgba(15,23,42,.74);border:1px solid var(--bd)}"
".qbtn.off{background:rgba(239,68,68,.18);border-color:rgba(248,113,113,.55);color:#fca5a5}"
".swatches{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:8px 0}"
".sw{width:28px;height:28px;border-radius:999px;border:2px solid rgba(255,255,255,.18);cursor:pointer;padding:0;transition:transform .15s,border-color .15s}"
".sw:hover{transform:scale(1.12);border-color:#fff}"
".sw.on{border-color:#fff;box-shadow:0 0 12px rgba(var(--ac-rgb),.75)}"
".daysep{align-self:center;font-size:.66rem;color:var(--mut);background:rgba(15,23,42,.72);border:1px solid var(--bd);border-radius:999px;padding:2px 10px;margin:4px 0}"
".mrow{display:flex;gap:7px;align-items:flex-end}.mrow.me{justify-content:flex-end}"
".mav{width:24px;height:24px;border-radius:50%;object-fit:cover;border:1px solid var(--bd);flex-shrink:0}"
".skel{height:44px;border-radius:10px;margin:6px 0;background:linear-gradient(90deg,rgba(255,255,255,.03) 25%,rgba(255,255,255,.08) 50%,rgba(255,255,255,.03) 75%);background-size:200% 100%;animation:shim 1.2s infinite}"
"@keyframes shim{0%{background-position:200% 0}100%{background-position:-200% 0}}"
".fclick{cursor:pointer;border-radius:8px;padding:2px 4px;margin:-2px -4px;transition:background .15s}"
".fclick:hover{background:rgba(var(--ac-rgb),.1)}"
".grid2{display:grid;grid-template-columns:1fr 1fr;gap:14px;align-items:start}"
".chatgrid{display:grid;grid-template-columns:290px 1fr;gap:14px;align-items:start}"
".citem{display:flex;align-items:center;gap:9px;padding:9px 8px;border-radius:10px;cursor:pointer;border:1px solid transparent;transition:.14s;margin-bottom:3px}"
".citem:hover{background:rgba(var(--ac-rgb),.08)}"
".citem.on{background:rgba(var(--ac-rgb),.14);border-color:rgba(var(--ac-rgb),.45)}"
"@media(max-width:860px){.grid2,.chatgrid{grid-template-columns:1fr}}"
"@media(max-width:760px){body{padding-bottom:78px}.tabs{position:fixed;left:10px;right:10px;bottom:10px;margin:0;width:auto;z-index:130;justify-content:space-around;padding:5px}.tab{padding:8px 11px;font-size:.75rem}}"
"</style></head><body><div class='wrap'>"
"<div class='top'><div class='brand'><img src='/icon.png' class='logo' alt='PL' style='object-fit:cover;padding:0'><div><h1>PartyLink</h1>"
"<p class='sub'>Grupos, voz, chat y amigos reales de PSN sin vincular tu cuenta a la consola</p></div></div>"
"<div class='row' style='margin:0;gap:6px'>"
"<button id='qmute' class='qbtn' title='Silenciar micro (M)' onclick='toggleMute()'><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><rect x='9' y='3' width='6' height='11' rx='3'/><path d='M5 10a7 7 0 0 0 14 0M12 17v4M8 21h8'/></svg><span id='qmt'>Micro</span></button>"
"<button id='qdeaf' class='qbtn' title='No oír grupo (D)' onclick='toggleDeaf()'><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><path d='M3 14v-2a9 9 0 0 1 18 0v2'/><path d='M21 15a2 2 0 0 1-2 2h-1a2 2 0 0 1-2-2v-3a2 2 0 0 1 2-2h3ZM3 15a2 2 0 0 0 2 2h1a2 2 0 0 0 2-2v-3a2 2 0 0 0-2-2H3Z'/></svg><span id='qdt'>Audio</span></button>"
"<button id='qamb' class='qbtn' title='Música ambiental' onclick='toggleAmb()'><span>♫</span><span id='qat'>Música</span></button>"
"<audio id='amba' src='/ambient.mp3' loop preload='none'></audio>"
"<span id='pingms' class='ping'>-- ms</span>"
"<span id='vtop' class='vpill'><span id='vtopd' class='dot'></span><span id='vtopt'>Voz desconectada</span></span>"
"<span class='pill'><span id='pdot' class='dot'></span><span id='ptxt'>PSN Desconectado</span></span>"
"<button class='danger sm' onclick='stopApp()'>Detener</button></div></div>"
"<div class='tabs'>"
"<button id='tb_social' class='tab on' onclick=\"setTab('social')\"><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><circle cx='9' cy='8' r='3.5'/><path d='M2.5 19a6.5 6.5 0 0 1 13 0'/><path d='M16 7a3 3 0 0 1 0 6M18 19a5 5 0 0 0-3-4.6'/></svg> Social</button>"
"<button id='tb_chats' class='tab' onclick=\"setTab('chats')\"><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><path d='M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2Z'/></svg> Chats</button>"
"<button id='tb_grupo' class='tab' onclick=\"setTab('grupo')\"><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><rect x='9' y='3' width='6' height='11' rx='3'/><path d='M5 10a7 7 0 0 0 14 0M12 17v4'/></svg> Grupo <span id='gbadge' class='tag' style='margin-left:4px'>Inactivo</span></button>"
"<button id='tb_ajustes' class='tab' onclick=\"setTab('ajustes')\"><svg class='ico' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.9' stroke-linecap='round'><circle cx='12' cy='12' r='3'/><path d='M12 2v3M12 19v3M4.9 4.9l2.1 2.1M17 17l2.1 2.1M2 12h3M19 12h3M4.9 19.1 7 17M17 7l2.1-2.1'/></svg> Ajustes</button>"
"</div>"
"<div id='pn_social' class='pane on'><div class='grid2'>"
"<div class='col'>"
"<div class='card'><h2>Grupos de Voz Activos <span id='vbadge' class='vpill'><span id='vbd1' class='dot'></span><span id='vbt1'>Voz desconectada</span></span></h2>"
"<div class='row'><button class='sm' onclick='loadParties()'>Actualizar</button>"
"<input id='sid' type='text' placeholder='sessionId manual' style='min-width:110px'>"
"<button class='sm' onclick='joinParty()'>Unirse</button>"
"<button class='sm' onclick='leaveParty()'>Salir</button></div>"
"<div id='parties' class='list' style='max-height:220px'><p class='hint' style='margin-top:10px'>Cargando grupos activos...</p></div></div>"
"<div class='card'><h2>Mis Grupos (PSN) <span id='gcnt' class='tag'>0</span></h2>"
"<p class='hint'>Favoritos arriba, vista limpia y último mensaje.</p>"
"<div class='row'><button class='sm' onclick='loadGroups()'>Cargar</button>"
"<button id='bhid' class='sm' onclick='toggleShowHidden()'>Ver todos</button>"
"<button class='sm ok' onclick='createParty(\"\")'>+ Nuevo vacío</button></div>"
"<div id='groups' class='list' style='max-height:360px'><div class='skel'></div><div class='skel'></div></div></div>"
"</div>"
"<div class='col'>"
"<div class='card'><h2>Amigos PSN <span id='fcnt' class='tag'>0</span></h2>"
"<p class='hint'>Conectados primero; pulsa en un amigo para ver su perfil.</p>"
"<div class='row'><input id='fsearch' type='text' placeholder='Buscar amigo...' oninput='renderFriends()' style='min-width:110px'>"
"<button id='bonly' class='sm' onclick='toggleOnlineOnly()'>Solo online</button>"
"<button class='sm' onclick='loadFriends()'>Cargar</button></div>"
"<div class='row' style='margin-top:4px'><input id='fadd' type='text' placeholder='Añadir amigo (onlineId)...' onkeydown=\"if(event.key==='Enter')addFriend()\" style='min-width:110px'>"
"<button class='sm ok' onclick='addFriend()'>+ Añadir</button></div>"
"<div id='freq' class='list' style='max-height:140px;margin-bottom:8px;display:none'></div>"
"<div id='friends' class='list' style='max-height:470px'><div class='skel'></div><div class='skel'></div><div class='skel'></div></div></div>"
"</div>"
"</div></div>"
"<div id='pn_chats' class='pane'><div class='chatgrid'>"
"<div class='card'><h2>Conversaciones <span id='ccnt' class='tag'>0</span></h2>"
"<p class='hint'>Tus grupos y mensajes recientes.</p>"
"<div id='chatlist' class='list' style='max-height:60vh'><div class='skel'></div><div class='skel'></div></div></div>"
"<div class='card'><h2 style='gap:10px'><span style='display:flex;align-items:center;gap:9px'><img id='chatAv' class='mav' style='width:30px;height:30px;display:none'><span id='chatTitle'>Mensajes PSN</span></span><span id='chatSub' class='tag'>Selecciona chat</span></h2>"
"<div class='row' style='margin-top:6px;margin-bottom:8px'><input id='mtxt' type='text' placeholder='Escribe un mensaje...' onkeydown=\"if(event.key==='Enter')sendMsg()\">"
"<button class='ok' onclick='sendMsg()'>Enviar</button></div>"
"<div id='msgs' class='list' style='height:54vh;max-height:54vh'><p class='hint' style='margin-top:10px'>Selecciona una conversación o pulsa Chat en un amigo</p></div>"
"</div>"
"</div></div>"
"<div id='pn_grupo' class='pane'><div class='grid3'>"
"<div class='col'>"
"<div class='card'><h2><span id='gtitle'>Sala de Grupo</span> <span id='vbadge2' class='vpill'><span id='vbd2' class='dot'></span><span id='vbt2'>Voz desconectada</span></span></h2>"
"<p id='vst' class='hint'>Entra o inicia un grupo desde Social para hablar y ver pantalla compartida.</p>"
"<div class='row'>"
"<button id='bconn' class='sm ok' onclick='connectCurVoice()'>🎙️ Conectar Voz</button>"
"<button id='bdisc' class='sm danger' onclick='disconnectVoice()' disabled>🔇 Desconectar</button>"
"<button id='bleave' class='sm danger' onclick='leaveCurParty()' disabled>Salir</button>"
"</div>"
"<div class='row' style='margin-bottom:0'>"
"<select id='ginv' style='flex:1;background:rgba(6,9,19,.8);color:var(--tx);border:1px solid var(--bd);border-radius:10px;padding:7px 10px;font-size:.8rem'></select>"
"<button class='sm' onclick='inviteSel()'>Invitar</button></div></div>"
"<div class='card'><h2>Participantes en el Grupo</h2>"
"<p class='hint'>Miembros en la sala y volumen individual en tiempo real.</p>"
"<div id='gmembers' class='list' style='max-height:170px'><p class='hint' style='margin-top:8px'>Sin grupo activo</p></div>"
"<h2 style='margin-top:12px'>Audio por Participante</h2>"
"<div id='vpeers' class='list' style='max-height:150px'></div></div>"
"</div>"
"<div class='col'>"
"<div class='card'><h2>Pantalla Compartida <span id='shbadge' class='tag'>Inactiva</span></h2>"
"<p class='hint'>Mira en grande o en mini-ventana flotante la pantalla que comparta un amigo.</p>"
"<div class='row'>"
"<button id='bshbig' class='sm' onclick='toggleBigShare()'>⛶ Pantalla grande</button>"
"<button id='bshpip' class='sm' onclick='togglePip(true)'>🗗 Imagen en pequeña</button>"
"<button id='bstopsh' class='danger sm' style='display:none' onclick='stopShare()'>Detener Pantalla</button>"
"</div>"
"<div id='shstage' class='shstage'>"
"<canvas id='shcan' style='width:100%;max-height:100%;border-radius:10px;display:none;background:#000'></canvas>"
"<div id='shph' style='width:100%'><svg viewBox='0 0 360 120' style='width:100%;max-width:340px;height:110px;opacity:.9'>"
"<defs><linearGradient id='g1' x1='0' y1='0' x2='1' y2='0'><stop offset='0' stop-color='#38bdf8'/><stop offset='1' stop-color='#a855f7'/></linearGradient></defs>"
"<path d='M20 110 L90 25 L270 25 L340 110 M60 110 L110 25 M120 110 L145 25 M180 110 L180 25 M240 110 L215 25 M300 110 L250 25 M45 80 L315 80 M72 52 L288 52' stroke='url(#g1)' stroke-width='1.1' fill='none' opacity='.45'/>"
"<circle cx='180' cy='62' r='26' fill='rgba(56,189,248,.12)' stroke='url(#g1)' stroke-width='1.6'/>"
"<path d='M168 62 h24 M174 56 v12 M186 58 a2 2 0 1 0 0 .1' stroke='#e0f2fe' stroke-width='2' stroke-linecap='round' fill='none'/></svg>"
"<div><b id='shwho'>Ninguna pantalla compartida</b></div>"
"<p id='shst' class='hint' style='margin:6px 0 0'>Cuando alguien comparta pantalla en el grupo aparecerá aquí.</p></div></div>"
"</div>"
"</div>"
"<div class='col'>"
"<div class='card'><h2>Audio Rápido del Grupo</h2>"
"<p class='hint'>Control rápido de tu micro y del volumen del chat.</p>"
"<div id='eq2' class='eq'></div>"
"<div class='row'><span style='font-size:.82rem'>Grupo <b id='volv2'>85</b>%</span>"
"<input id='vol2' type='range' min='0' max='200' value='85' oninput=\"document.getElementById('volv2').textContent=this.value\" onchange='setVol(this.value)'></div>"
"<div class='row'><span style='font-size:.82rem'>Micro <b id='mvolv2'>100</b>%</span>"
"<input id='mvol2' type='range' min='0' max='200' value='100' oninput=\"document.getElementById('mvolv2').textContent=this.value\" onchange='setMicVol(this.value)'></div>"
"<div class='row' style='margin-bottom:0'>"
"<button id='bmute2' class='sm' onclick='toggleMute()'>Silenciar mi micro</button>"
"<button id='bdeaf2' class='sm' onclick='toggleDeaf()'>No oír grupo</button>"
"</div></div>"
"<div class='card'><h2>Estadísticas de Sesión <button class='sm' onclick='resetStats()'>Limpiar</button></h2>"
"<p class='hint'>Métricas locales en tiempo real (sin carga extra en la PS5).</p>"
"<div class='metrics'>"
"<div class='m'>Duración voz<b id='sdur'>00:00:00</b></div>"
"<div class='m'>TX / RX pkts<b id='spkt'>0 / 0</b></div>"
"<div class='m'>Ping medio / Cortes<b id='sping'>-- / 0</b></div>"
"</div></div>"
"</div>"
"</div>"
"<div class='card' style='margin-top:14px'><h2>Voice Changer &amp; Soundboard <span id='fxtag' class='tag'>Normal</span></h2>"
"<p class='hint'>Cambia tu voz en directo (48 kHz) o lanza sonidos en el grupo desde el móvil sin salir del juego.</p>"
"<div id='fxpre' class='row' style='margin-bottom:10px'></div>"
"<div class='row' style='gap:12px;align-items:center'>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Tono (Pitch): <b id='fxpv'>0.0 st</b><input id='fxp' type='range' min='-1200' max='1200' step='50' value='0' oninput='sendFx()'></label>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Robot Hz: <b id='fxrhv'>0 Hz</b><input id='fxrh' type='range' min='0' max='200' step='5' value='0' oninput='sendFx()'></label>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Robot Mix: <b id='fxrmv'>0%</b><input id='fxrm' type='range' min='0' max='100' step='5' value='0' oninput='sendFx()'></label>"
"</div>"
"<div class='row' style='gap:12px;align-items:center;margin-top:6px'>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Radio: <b id='fxradv'>0%</b><input id='fxrad' type='range' min='0' max='100' step='5' value='0' oninput='sendFx()'></label>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Eco ms: <b id='fxemv'>120 ms</b><input id='fxem' type='range' min='20' max='350' step='10' value='120' oninput='sendFx()'></label>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Eco Mix: <b id='fxexv'>0%</b><input id='fxex' type='range' min='0' max='100' step='5' value='0' oninput='sendFx()'></label>"
"<label style='flex:1;min-width:140px;font-size:.78rem'>Drive: <b id='fxdrv'>0%</b><input id='fxdr' type='range' min='0' max='100' step='5' value='0' oninput='sendFx()'></label>"
"</div>"
"<div class='row' style='margin-top:10px'>"
"<input id='fxname' type='text' placeholder='Nombre para tu perfil propio...' style='max-width:220px'>"
"<button class='ok sm' onclick='saveFxProf()'>Guardar perfil</button>"
"<button id='fxprev' class='sm' onclick='toggleFxPrev()'>Escuchar mi voz</button>"
"<label><input id='fxrn' type='checkbox' onchange='setFxRN(this.checked)'> RNNoise</label>"
"<label>Puerta de ruido <select id='fxgate' onchange='setFxGate(this.value)'><option value='0'>Desactivada</option>"
"<option>-54</option><option>-51</option><option>-48</option><option>-45</option><option>-42</option>"
"<option>-39</option><option>-36</option><option>-33</option><option>-30</option></select> dBFS</label>"
"</div>"
"<hr style='border:0;border-top:1px solid rgba(148,163,184,.16);margin:14px 0'>"
"<div class='row' style='justify-content:space-between;align-items:center;margin-bottom:8px'>"
"<b style='font-size:.88rem'>Panel de Sonidos (Soundboard)</b>"
"<div class='row' style='gap:8px;align-items:center'>"
"<label style='font-size:.75rem'>Vol: <b id='sbvv'>85%</b> <input id='sbv' type='range' min='0' max='200' step='5' value='85' style='width:90px' onchange='saveSbCfg()'></label>"
"<label style='font-size:.75rem'><input id='sbm' type='checkbox' checked onchange='saveSbCfg()'> Oír yo</label>"
"<button class='sm danger' onclick='stopSb()'>Parar</button>"
"<button class='sm' onclick='loadFx()'>Actualizar</button>"
"</div></div>"
"<div id='sblist' class='row' style='gap:8px;margin-bottom:10px'></div>"
"<div class='row' style='gap:8px;align-items:center'>"
"<input id='sbfile' type='file' accept='.wav,audio/wav' style='max-width:240px;font-size:.76rem'>"
"<button class='sm' onclick='uploadSb()'>Subir .WAV propio</button>"
"<span id='sbmsg' class='hint' style='margin:0'></span>"
"</div></div>"
"</div>"
"<div id='pn_ajustes' class='pane'><div class='grid'>"
"<div class='card'><h2>Audio y Micrófono <span id='hwm' class='tag'>Micro: --</span></h2>"
"<p class='hint'>Controla cómo circula tu voz entre el mando DualSense y los auriculares.</p>"
"<div class='seg'>"
"<button id='m0' onclick='setMode(0)'>En espera<br><small style='font-weight:400;opacity:.8'>Reposo</small></button>"
"<button id='m1' onclick='setMode(1)'>Eco local<br><small style='font-weight:400;opacity:.8'>Probar</small></button>"
"<button id='m2' onclick='setMode(2)'>Puente PSN<br><small style='font-weight:400;opacity:.8'>Grupo</small></button>"
"</div>"
"<div class='row'><span style='font-size:.84rem'>Volumen grupo <b id='volv'>85</b>%</span>"
"<input id='vol' type='range' min='0' max='200' value='85' oninput=\"document.getElementById('volv').textContent=this.value\" onchange='setVol(this.value)'>"
"<button class='sm' onclick='chime()'>Probar tono</button></div>"
"<div class='row'><span style='font-size:.84rem'>Mi micro <b id='mvolv'>100</b>%</span>"
"<input id='mvol' type='range' min='0' max='200' value='100' oninput=\"document.getElementById('mvolv').textContent=this.value\" onchange='setMicVol(this.value)'></div>"
"<div class='row'>"
"<button id='bmute' onclick='toggleMute()'>Silenciar micro</button>"
"<button id='bdeaf' onclick='toggleDeaf()'>No oír grupo</button></div>"
"<div class='row'><span style='font-size:.78rem;color:var(--mut)'>Perfiles:</span>"
"<button class='sm' onclick=\"applyProfile(90,100,'Juego')\">🎮 Juego</button>"
"<button class='sm' onclick=\"applyProfile(120,110,'Chat')\">💬 Chat</button>"
"<button class='sm' onclick=\"applyProfile(60,85,'Suave')\">🌙 Suave</button></div>"
"<div class='row'><span style='font-size:.78rem;color:var(--mut)'>Salida voz:</span>"
"<button id='op2' class='sm' onclick='setOutPort(2)'>Mando / Cascos</button>"
"<button id='op0' class='sm' onclick='setOutPort(0)'>TV</button></div>"
"<div id='eq' class='eq'></div>"
"<div class='vu'><div id='vu' class='vuf'></div></div>"
"<div class='metrics'>"
"<div class='m'>Muestreo<b id='mr'>--</b></div>"
"<div class='m'>Tramas / Cortes<b id='mf'>0 / 0</b></div>"
"<div class='m'>Nivel micro<b id='mdb'>-96 dB</b></div>"
"</div></div>"
"<div class='card'><h2>Cuenta PSN <span id='psnbadge' class='tag'>Sin sesión</span></h2>"
"<p class='hint'>Solo se configura una vez cada ~2 meses. La sesión se renueva sola cada hora sin desconectarte.</p>"
"<div class='row'>"
"<a class='btn sm' href='https://www.playstation.com/' target='_blank' rel='noopener'>1. Abrir PlayStation</a>"
"<a class='btn sm' href='https://ca.account.sony.com/api/v1/ssocookie' target='_blank' rel='noopener'>2. Obtener NPSSO</a>"
"</div>"
"<div class='row'><input id='npsso' type='password' placeholder='3. Pega aquí el código npsso (64 chars)...'>"
"<button class='ok' onclick='loginPsn()'>Conectar</button></div>"
"<div class='metrics'>"
"<div class='m'>Usuario PSN<b id='puser'>--</b></div>"
"<div class='m'>Auto-renovación<b id='pacc'>--</b></div>"
"<div class='m'>ID Dispositivo<b id='pduid'>--</b></div>"
"</div><p id='perr' class='hint' style='color:#fca5a5;margin-top:8px'></p></div>"
"<div class='card' style='grid-column:1/-1'><h2>Apariencia y Color de Detalles</h2>"
"<p class='hint'>Elige el color de acento de bordes, pestañas, espectro y controles (se guarda en tu navegador).</p>"
"<div class='swatches'>"
"<button class='sw' data-ac='#ff00ae' data-sec='#bbe000' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='VICE CITY' onclick=\"setTheme('#ff00ae','#bbe000')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#ff00ae,#bbe000);flex-shrink:0'></span>VICE CITY</button>"
"<button class='sw' data-ac='#009dff' data-sec='#000000' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='ELECTRIC BLUE' onclick=\"setTheme('#009dff','#000000')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#009dff,#000000);flex-shrink:0'></span>ELECTRIC BLUE</button>"
"<button class='sw' data-ac='#131d4e' data-sec='#000014' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='MIDNIGHT' onclick=\"setTheme('#131d4e','#000014')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#131d4e,#000014);border:1px solid rgba(255,255,255,.2);flex-shrink:0'></span>MIDNIGHT</button>"
"<button class='sw' data-ac='#22c55e' data-sec='#06b6d4' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='AQUAMARINE' onclick=\"setTheme('#22c55e','#06b6d4')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#22c55e,#06b6d4);flex-shrink:0'></span>AQUAMARINE</button>"
"<button class='sw' data-ac='#8cff00' data-sec='#8cff00' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='LIME' onclick=\"setTheme('#8cff00','#8cff00')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#8cff00,#8cff00);flex-shrink:0'></span>LIME</button>"
"<button class='sw' data-ac='#000000' data-sec='#000000' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='VOID' onclick=\"setTheme('#000000','#000000')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#000000,#000000);border:1px solid rgba(255,255,255,.25);flex-shrink:0'></span>VOID</button>"
"<button class='sw' data-ac='#ff0000' data-sec='#d10000' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='FULL RED' onclick=\"setTheme('#ff0000','#d10000')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#ff0000,#d10000);flex-shrink:0'></span>FULL RED</button>"
"<button class='sw' data-ac='#ff00f7' data-sec='#ff00ea' style='width:auto;padding:3px 10px 3px 4px;display:inline-flex;align-items:center;gap:6px;background:rgba(15,23,42,.65);font-size:.72rem;color:var(--tx)' title='PINK' onclick=\"setTheme('#ff00f7','#ff00ea')\"><span style='width:18px;height:18px;border-radius:50%;background:linear-gradient(135deg,#ff00f7,#ff00ea);flex-shrink:0'></span>PINK</button>"
"<label style='display:inline-flex;align-items:center;gap:5px;font-size:.78rem;color:var(--mut);margin-left:6px;cursor:pointer'>Color 1 <input id='acpick' type='color' value='#38bdf8' oninput=\"setTheme(this.value,document.getElementById('secpick').value)\" style='width:28px;height:26px;padding:0;border:none;background:none;cursor:pointer'></label>"
"<label style='display:inline-flex;align-items:center;gap:5px;font-size:.78rem;color:var(--mut);cursor:pointer'>Color 2 <input id='secpick' type='color' value='#a855f7' oninput=\"setTheme(document.getElementById('acpick').value,this.value)\" style='width:28px;height:26px;padding:0;border:none;background:none;cursor:pointer'></label>"
"<input id='thname' type='text' placeholder='Nombre del tema...' style='max-width:140px;padding:5px 9px;font-size:.76rem'>"
"<button class='sm' onclick='saveCustomTheme()'>+ Guardar tema</button>"
"</div><div id='savedSw' class='swatches' style='margin-top:4px'></div></div>"
"<div class='card' style='grid-column:1/-1'><h2>Acceso Móvil y Sistema</h2>"
"<p class='hint'>Abre PartyLink desde tu móvil o configura avisos en la TV de la PS5.</p>"
"<div class='row'><code id='moburl' style='padding:6px 10px;border-radius:9px;background:rgba(4,7,17,.75);border:1px solid var(--bd);font-size:.78rem;color:var(--ps2)'></code>"
"<button class='sm' onclick=\"navigator.clipboard&&navigator.clipboard.writeText(location.origin).then(()=>toast('URL copiada'))\">Copiar URL</button></div>"
"<div class='row'><label style='display:flex;align-items:center;gap:8px;font-size:.86rem;cursor:pointer'>"
"<input id='tvchk' type='checkbox' checked> Mostrar notificaciones nativas en la TV de la PS5</label>"
"<label style='display:flex;align-items:center;gap:8px;font-size:.86rem;cursor:pointer'>"
"<input id='tvfav' type='checkbox' onchange=\"localStorage.setItem('tvfav',this.checked?'1':'0')\"> Solo amigos favoritos en TV</label>"
"<label style='display:flex;align-items:center;gap:8px;font-size:.86rem;cursor:pointer'>"
"<input id='nsndchk' type='checkbox' checked onchange=\"localStorage.setItem('psng_nsnd',this.checked?'1':'0')\"> Sonido en notificaciones</label>"
"<label style='display:inline-flex;align-items:center;gap:6px;font-size:.84rem'>Idioma "
"<select id='langsel' onchange='setLang(this.value)' style='background:rgba(6,9,19,.8);color:var(--tx);border:1px solid var(--bd);border-radius:9px;padding:5px 8px;font-size:.8rem'>"
"<option value='auto'>Auto (sistema)</option><option value='es'>Español</option><option value='en'>English</option>"
"<option value='fr'>Français</option><option value='de'>Deutsch</option><option value='pt'>Português</option><option value='zh'>中文</option></select></label>"
"<button class='sm' onclick=\"psnNotify('Prueba de notificación','PartyLink funcionando en tu PS5','🔔',true)\">Probar notificación</button>"
"<button class='sm' onclick='exportFavs()'>Exportar favoritos</button>"
"<button class='sm' onclick=\"document.getElementById('impf').click()\">Importar favoritos</button>"
"<input id='impf' type='file' accept='application/json' style='display:none' onchange='importFavs(this)'>"
"<button class='danger sm' onclick='stopApp()'>Detener PartyLink</button>"
"</div></div></div></div>"
"</div><div id='notifs' class='notifs'></div>"
"<div id='pmodal' class='modalbg' onclick=\"if(event.target===this)this.className='modalbg'\"><div class='modal'>"
"<div style='display:flex;justify-content:space-between;align-items:center;margin-bottom:10px'>"
"<b style='font-size:1rem'>Perfil PSN</b><button class='sm' onclick=\"document.getElementById('pmodal').className='modalbg'\">✕</button></div>"
"<div id='pmbody'><p class='hint'>Cargando perfil...</p></div></div></div>"
"<div id='pip' class='pip br'><div id='piphdr' class='piphdr'>"
"<b style='font-size:.78rem'>📺 Pantalla Compartida</b>"
"<div class='row' style='margin:0;gap:4px'><button class='sm' onclick=\"togglePip(false);setTab('grupo')\">⤢ Grande</button>"
"<button class='sm danger' onclick='togglePip(false)'>✕</button></div></div>"
"<canvas id='pipcan' style='width:100%;border-radius:8px;display:none;background:#000'></canvas>"
"<div class='pipctl'>"
"<div style='display:flex;gap:3px'>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Arriba izq.' onclick=\"setPipPos('tl')\">↖</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Arriba der.' onclick=\"setPipPos('tr')\">↗</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Abajo izq.' onclick=\"setPipPos('bl')\">↙</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Abajo der.' onclick=\"setPipPos('br')\">↘</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Fijar izquierda' onclick=\"setPipPos('side-l')\">◧</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' title='Fijar derecha' onclick=\"setPipPos('side-r')\">◨</button>"
"</div><div style='display:flex;gap:3px'>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' onclick='setPipSize(240)'>S</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' onclick='setPipSize(340)'>M</button>"
"<button class='sm' style='padding:2px 6px;font-size:.68rem' onclick='setPipSize(480)'>L</button>"
"</div></div>"
"<p id='pipst' class='hint' style='margin:0'>Inactiva</p></div>"
"<script>"
"let st={muted:0,deafened:0},allFriends=[],allGroups=[],favs={friends:[],groups:[],hidden_groups:[]},showHidden=false,didAuto=false,curChat={gid:'',tid:'',name:''};"
"let prevFriends=null,prevParties=null,prevReqs=null,prevVState=0,curSid='',allParties=[],curTab='social';"
"function scrollMsgsTop(){const el=document.getElementById('msgs');if(el)el.scrollTop=0;}"
"function setTab(t){curTab=t;['social','chats','grupo','ajustes'].forEach(k=>{document.getElementById('tb_'+k).className='tab'+(k===t?' on':'');"
"document.getElementById('pn_'+k).className='pane'+(k===t?' on':'');});if(t==='chats'){scrollMsgsTop();if(curChat.gid)loadMsgs();}restartLive();}"
"let onlineOnly=false;"
"function toggleOnlineOnly(){onlineOnly=!onlineOnly;const b=document.getElementById('bonly');if(b)b.className='sm'+(onlineOnly?' active':'');renderFriends();}"
"function toggleBigShare(){document.getElementById('shstage').classList.toggle('big');}"
"function togglePip(on){const el=document.getElementById('pip');if(!el)return;if(on){el.classList.add('on');const pm=localStorage.getItem('psng_pip_mode')||'br';const ps=Number(localStorage.getItem('psng_pip_sz')||340);setPipPos(pm);if(pm!=='side-l'&&pm!=='side-r')setPipSize(ps);}else{el.classList.remove('on');}}"
"function setPipPos(m){const el=document.getElementById('pip');if(!el)return;const on=el.classList.contains('on');el.style.left='';el.style.top='';el.style.right='';el.style.bottom='';el.className='pip'+(on?' on':'')+' '+m;if(m==='side-l'||m==='side-r'){el.style.width='';}else{el.style.width=(localStorage.getItem('psng_pip_sz')||340)+'px';}localStorage.setItem('psng_pip_mode',m);}"
"function setPipSize(w){const el=document.getElementById('pip');if(!el)return;localStorage.setItem('psng_pip_sz',String(w));if(!el.classList.contains('side-l')&&!el.classList.contains('side-r'))el.style.width=w+'px';}"
"(function(){const h=document.getElementById('piphdr'),p=document.getElementById('pip');if(!h||!p)return;let dx=0,dy=0,drag=false;"
"h.addEventListener('pointerdown',e=>{if(e.target.tagName==='BUTTON')return;drag=true;const r=p.getBoundingClientRect();dx=e.clientX-r.left;dy=e.clientY-r.top;p.classList.remove('tl','tr','bl','br','side-l','side-r');p.style.right='auto';p.style.bottom='auto';p.style.left=r.left+'px';p.style.top=r.top+'px';h.setPointerCapture(e.pointerId);});"
"h.addEventListener('pointermove',e=>{if(!drag)return;const x=Math.max(4,Math.min(window.innerWidth-p.offsetWidth-4,e.clientX-dx));const y=Math.max(4,Math.min(window.innerHeight-p.offsetHeight-4,e.clientY-dy));p.style.left=x+'px';p.style.top=y+'px';});"
"h.addEventListener('pointerup',()=>{drag=false;});})();"
"function avatarOf(nm){const f=allFriends.find(x=>(x.onlineId||'').toLowerCase()===(nm||'').toLowerCase());return (f&&f.avatarUrl)||'';}"
"let _nactx=null,_nrev=null,prevPsnOn=null;"
"function getNotifReverb(ctx){if(_nrev)return _nrev;const len=Math.floor(ctx.sampleRate*0.55),buf=ctx.createBuffer(2,len,ctx.sampleRate);"
"for(let c=0;c<2;c++){const d=buf.getChannelData(c);for(let i=0;i<len;i++){d[i]=(Math.random()*2-1)*Math.pow(1-i/len,2.8);}}"
"const conv=ctx.createConvolver();conv.buffer=buf;_nrev=conv;return conv;}"
"function playNotifSound(){const sc=document.getElementById('nsndchk');if((sc&&!sc.checked)||localStorage.getItem('psng_nsnd')==='0')return;"
"try{const AC=window.AudioContext||window.webkitAudioContext;if(!AC)return;if(!_nactx)_nactx=new AC();if(_nactx.state==='suspended')_nactx.resume();"
"const t=_nactx.currentTime,g=_nactx.createGain(),o=_nactx.createOscillator(),wg=_nactx.createGain(),rv=getNotifReverb(_nactx);"
"o.type='sine';o.frequency.setValueAtTime(660,t);o.frequency.setValueAtTime(880,t+0.09);"
"g.gain.setValueAtTime(0.0001,t);g.gain.exponentialRampToValueAtTime(0.16,t+0.014);g.gain.exponentialRampToValueAtTime(0.0001,t+0.26);"
"wg.gain.value=0.22;o.connect(g);g.connect(_nactx.destination);g.connect(rv);rv.connect(wg);wg.connect(_nactx.destination);"
"o.start(t);o.stop(t+0.27);}catch(e){}}"
"function psnNotify(title,sub,ico,tv,av){playNotifSound();const tT=tr(title),tS=sub?tr(sub):'';const box=document.getElementById('notifs');"
"const el=document.createElement('div');el.className='notif';"
"const iconHtml=av?`<img src='${esc(av)}' style='width:34px;height:34px;border-radius:50%;object-fit:cover;border:1px solid rgba(56,189,248,.5)'>`:`${ico||'🔔'}`;"
"el.innerHTML=`<div class='nico'>${iconHtml}</div><div><div class='nttl'>${esc(tT)}</div>${tS?`<div class='nsub'>${esc(tS)}</div>`:''}</div>`;"
"box.prepend(el);while(box.children.length>4)box.lastChild.remove();"
"setTimeout(()=>{el.style.opacity='0';el.style.transition='.25s';setTimeout(()=>el.remove(),260);},4200);"
"const chk=document.getElementById('tvchk'),fchk=document.getElementById('tvfav');"
"if(tv&&(!chk||chk.checked)){fetch('/api/ps5/notify',{method:'POST',headers:{'Content-Type':'application/json'},"
"body:JSON.stringify({text:tS?(tT+' — '+tS):tT})}).catch(()=>{});}}"
"function isFavName(nm){const f=allFriends.find(x=>(x.onlineId||'').toLowerCase()===(nm||'').toLowerCase());return !!(f&&favs.friends.includes(f.accountId));}"
"function shouldTvFor(nm){const fchk=document.getElementById('tvfav');return (!fchk||!fchk.checked)||isFavName(nm);}"
"function exportFavs(){const blob=new Blob([JSON.stringify(favs,null,2)],{type:'application/json'});const a=document.createElement('a');a.href=URL.createObjectURL(blob);a.download='partylink-favorites.json';a.click();}"
"async function importFavs(inp){const f=inp.files&&inp.files[0];if(!f)return;try{const j=JSON.parse(await f.text());favs={friends:j.friends||[],groups:j.groups||[],hidden_groups:j.hidden_groups||[]};await req('/api/psn/favorites','POST',favs);renderFriends();renderGroups();toast('Favoritos importados');}catch(e){toast('JSON inválido');}inp.value='';}"
"async function addFriend(){const inp=document.getElementById('fadd');const v=inp.value.trim();if(!v)return;const d=await req('/api/psn/friends/add','POST',{id:v});if(d.ok){inp.value='';toast('Solicitud enviada a '+v);}else toast(d.error||'Error enviando solicitud');}"
"async function removeFriend(id,nm){if(!confirm('¿Eliminar a '+nm+' de tus amigos?'))return;const d=await req('/api/psn/friends/remove','POST',{accountId:id});toast(d.ok?'Amigo eliminado':(d.error||'Error'));if(d.ok)loadFriends();}"
"async function blockUser(id,nm){if(!confirm('¿Bloquear a '+nm+' en PSN?'))return;const d=await req('/api/psn/friends/block','POST',{accountId:id});toast(d.ok?'Usuario bloqueado':(d.error||'Error'));if(d.ok)loadFriends();}"
"async function openProfile(aid){const m=document.getElementById('pmodal'),b=document.getElementById('pmbody');m.className='modalbg on';b.innerHTML='<p class=hint>Cargando perfil...</p>';"
"try{const d=await req('/api/psn/profile?accountId='+encodeURIComponent(aid),'GET');if(!d||!d.ok){b.innerHTML='<p class=hint>'+esc((d&&d.error)||'No disponible')+'</p>';return;}"
"const p=d.profile||{},t=d.trophies||{},ec=t.earnedTrophies||{};"
"const av=(p.avatars&&p.avatars.length)?p.avatars[p.avatars.length-1].url:'';"
"const rn=p.personalDetail?([p.personalDetail.firstName||'',p.personalDetail.lastName||''].join(' ').trim()):'';"
"const fr=allFriends.find(x=>x.accountId===aid);"
"b.innerHTML=`<div style='display:flex;align-items:center;gap:12px;margin-bottom:10px'>`+"
"`${av?`<img src='${esc(av)}' style='width:64px;height:64px;border-radius:50%;object-fit:cover;border:2px solid var(--ps2)'>`:''}`+"
"`<div><b style='font-size:1.1rem'>${esc(p.onlineId||aid)}</b>${p.isPlus?` <span class='tag' style='color:#facc15'>PS Plus</span>`:''}`+"
"`${rn?`<div class='hint' style='margin:2px 0'>${esc(rn)}</div>`:''}`+"
"`${fr&&fr.gameTitle?`<div class='hint' style='margin:2px 0;color:var(--ps2)'>🎮 ${esc(fr.gameTitle)}</div>`:''}</div></div>`+"
"`${p.aboutMe?`<p class='hint' style='margin:8px 0'>${esc(p.aboutMe)}</p>`:''}`+"
"`${t.trophyLevel?`<div class='hint' style='margin:8px 0 4px'>Nivel de trofeos: <b style='color:#fff'>${t.trophyLevel}</b> (${t.progress||0}%)</div>`+"
"`<div class='trow'><div class='tbox'>🏆<b>${ec.platinum||0}</b></div><div class='tbox'>🥇<b>${ec.gold||0}</b></div><div class='tbox'>🥈<b>${ec.silver||0}</b></div><div class='tbox'>🥉<b>${ec.bronze||0}</b></div></div>`:''}`+"
"`<div class='row' style='margin-top:14px;justify-content:flex-end'><button class='sm danger' onclick=\"removeFriend('${esc(aid)}','${esc(p.onlineId||aid)}')\">Eliminar amigo</button>`+"
"`<button class='sm danger' onclick=\"blockUser('${esc(aid)}','${esc(p.onlineId||aid)}')\">Bloquear</button></div>`;"
"}catch(e){b.innerHTML='<p class=hint>Error cargando perfil</p>';}}"
"function toast(t){psnNotify('PartyLink',t,'ℹ️',false);}"
"async function req(u,m,b,to){const ac=typeof AbortController!=='undefined'?new AbortController():null;"
"const tm=ac?setTimeout(()=>ac.abort(),to||(u.startsWith('/api/live')?4000:12000)):null;"
"try{const o={method:m};if(ac)o.signal=ac.signal;if(b!==undefined){o.headers={'Content-Type':'application/json'};"
"o.body=JSON.stringify(b);}const r=await fetch(u,o);return await r.json();}finally{if(tm)clearTimeout(tm);}}"
"async function post(u,b,msg){const d=await req(u,'POST',b);if(msg&&d.ok)toast(msg);refresh();return d;}"
"function setMode(m){post('/api/audio',{mode:m},'Modo de audio actualizado');}"
"function setOutPort(p){post('/api/audio',{out_port_type:p},'Salida de voz actualizada');}"
"function setVol(v){document.getElementById('volv').textContent=v;post('/api/audio',{volume_pct:Number(v)});}"
"function setMicVol(v){document.getElementById('mvolv').textContent=v;post('/api/audio',{mic_gain_pct:Number(v)});}"
"function toggleMute(){post('/api/audio',{muted:st.muted?0:1},st.muted?'Micrófono activado':'Micrófono silenciado');}"
"function toggleDeaf(){post('/api/audio',{deafened:st.deafened?0:1},st.deafened?'Audio de grupo activado':'Audio de grupo silenciado');}"
"function applyProfile(v,m,nm){post('/api/audio',{volume_pct:v,mic_gain_pct:m},'Perfil '+nm+' aplicado');}"
"let vStartMs=0,pingSum=0,pingCnt=0;"
"function resetStats(){vStartMs=prevVState===3?Date.now():0;pingSum=0;pingCnt=0;}"
"function fmtDur(ms){const s=Math.max(0,Math.floor(ms/1000)),h=Math.floor(s/3600),m=Math.floor((s%3600)/60),ss=s%60;"
"return [h,m,ss].map(x=>String(x).padStart(2,'0')).join(':');}"
"function chime(){post('/api/audio',{test_chime:1},'Tono de prueba enviado');}"
"async function loadFavs(){try{const d=await req('/api/psn/favorites','GET');if(d){favs={friends:d.friends||[],groups:d.groups||[],hidden_groups:d.hidden_groups||[]};}}catch(e){}}"
"async function toggleFav(kind,id){const arr=favs[kind]||(favs[kind]=[]);const i=arr.indexOf(id);"
"if(i>=0)arr.splice(i,1);else arr.push(id);await req('/api/psn/favorites','POST',favs);"
"if(kind==='friends')renderFriends();else renderGroups();}"
"let busyParties=false,busyMsgs=false,busyFriends=false,busyGroups=false,lastMsgKey='';"
"function esc(s){return String(s==null?'':s).replace(/[&<>\"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','\"':'&quot;',\"'\":'&#39;'}[c]));}"
"function toggleShowHidden(){showHidden=!showHidden;document.getElementById('bhid').className='sm'+(showHidden?' active':'');"
"document.getElementById('bhid').textContent=showHidden?'Solo visibles':'Ver todos';renderGroups();}"
"async function loginPsn(){const v=document.getElementById('npsso').value.trim();toast('Conectando con PSN...');"
"const d=await req('/api/psn/login','POST',v?{npsso:v}:{});if(v)document.getElementById('npsso').value='';"
"refresh();toast(d.ok?('Conectado: '+(d.online_id||d.account_id)):(d.error||'Error de login'));}"
"async function loadFriendReqs(){const el=document.getElementById('freq');"
"try{const d=await req('/api/psn/friends/requests','GET');const arr=d.requests||[];"
"if(prevReqs!==null){arr.forEach(r=>{if(!prevReqs.has(r.accountId))psnNotify('Solicitud de amistad',r.onlineId+' quiere ser tu amigo','📩',true,'');});}"
"prevReqs=new Set(arr.map(r=>r.accountId));"
"if(!arr.length){el.style.display='none';el.innerHTML='';return;}"
"el.style.display='block';el.innerHTML=arr.map(r=>`<div class='item'><div><b>📩 ${r.onlineId}</b>`+"
"`<div style='font-size:.72rem;color:#94a3b8'>Solicitud de amistad</div></div>`+"
"`<div class='row' style='margin:0'><button class='sm ok' onclick=\"acceptReq('${r.accountId}')\">Aceptar</button>`+"
"`<button class='sm danger' onclick=\"declineReq('${r.accountId}')\">Rechazar</button></div></div>`).join('');}catch(e){}}"
"async function acceptReq(id){const d=await req('/api/psn/friends/requests/accept','POST',{accountId:id});"
"toast(d.ok?'Solicitud aceptada':(d.error||'Error'));loadFriendReqs();loadFriends();}"
"async function declineReq(id){const d=await req('/api/psn/friends/requests/decline','POST',{accountId:id});"
"toast(d.ok?'Solicitud rechazada':(d.error||'Error'));loadFriendReqs();}"
"async function loadFriends(){if(busyFriends)return;busyFriends=true;try{const el=document.getElementById('friends');if(!allFriends.length)el.innerHTML='<p class=hint>Cargando...</p>';"
"const d=await req('/api/psn/friends','GET');if(!d||!d.ok||!Array.isArray(d.friends)){if(d&&d.error==='Servidor ocupado')return;if(!allFriends.length)el.innerHTML='<p class=hint>'+esc((d&&d.error)||'Error')+'</p>';return;}"
"allFriends=d.friends;const on=allFriends.filter(f=>f.onlineStatus==='online').length;"
"const curMap=new Map();"
"allFriends.forEach(f=>{curMap.set(f.accountId,f.onlineStatus);"
"if(prevFriends!==null){const old=prevFriends.get(f.accountId);"
"if(old&&old!=='online'&&f.onlineStatus==='online'){psnNotify(f.onlineId+' se ha conectado',f.gameTitle?('Jugando a '+f.gameTitle):(f.platform||'PlayStation'),'🟢',shouldTvFor(f.onlineId),f.avatarUrl||'');}"
"else if(old==='online'&&f.onlineStatus!=='online'){psnNotify(f.onlineId+' se ha desconectado','Offline','⚫',false,f.avatarUrl||'');}}});"
"prevFriends=curMap;"
"const ginv=document.getElementById('ginv');if(ginv){ginv.innerHTML=allFriends.map(f=>`<option value='${esc(f.accountId)}'>${esc(f.onlineId)}</option>`).join('');}"
"document.getElementById('fcnt').textContent=on+' / '+allFriends.length;renderFriends();renderGroups();}catch(e){}finally{busyFriends=false;}}"
"function hexToRgb(h){h=(h||'#38bdf8').replace('#','');if(h.length!==6)return '56,189,248';const n=parseInt(h,16);return ((n>>16)&255)+','+((n>>8)&255)+','+(n&255);}"
"function loadSavedThemes(){try{return JSON.parse(localStorage.getItem('psng_saved_themes')||'[]').map(x=>typeof x==='string'?{ac:x,sec:'#a855f7',name:''}:{ac:x.ac||'#38bdf8',sec:x.sec||'#a855f7',name:x.name||''});}catch(e){return [];}}"
"function renderSavedThemes(){const box=document.getElementById('savedSw');if(!box)return;const arr=loadSavedThemes(),ca=(localStorage.getItem('psng_ac')||'').toLowerCase(),cs=(localStorage.getItem('psng_sec')||'').toLowerCase();"
"if(!arr.length){box.innerHTML='';return;}"
"box.innerHTML='<span style=\"font-size:.72rem;color:var(--mut);margin-right:2px\">Temas guardados:</span>'+arr.map((t,i)=>{const act=(ca===t.ac.toLowerCase()&&cs===t.sec.toLowerCase());const lbl=t.name?(esc(t.name)):'';const ttl=t.name?(t.name+' ('+t.ac+' → '+t.sec+')'):(t.ac+' → '+t.sec);return `<span style='display:inline-flex;align-items:center;gap:4px;padding:2px 6px 2px 3px;border-radius:999px;background:rgba(15,23,42,.55);border:1px solid ${act?'rgba(var(--ac-rgb),.65)':'var(--bd)'}'><button class='sw${act?' on':''}' style='width:22px;height:22px;background:linear-gradient(135deg,${esc(t.ac)},${esc(t.sec)})' title='${esc(ttl)}' onclick=\"setTheme('${esc(t.ac)}','${esc(t.sec)}')\"></button>${lbl?`<span style='font-size:.72rem;cursor:pointer' onclick=\"setTheme('${esc(t.ac)}','${esc(t.sec)}')\">${lbl}</span>`:''}<button class='sm' style='padding:0 5px;font-size:.64rem;border-radius:999px' title='Borrar tema' onclick='delCustomTheme(${i})'>×</button></span>`;}).join('');}"
"function saveCustomTheme(){const pk=document.getElementById('acpick'),sk=document.getElementById('secpick'),nm=document.getElementById('thname');if(!pk||!sk)return;const ac=pk.value.toLowerCase(),sec=sk.value.toLowerCase(),name=(nm?nm.value.trim():'').slice(0,24);let arr=loadSavedThemes();"
"arr=arr.filter(x=>!(x.ac.toLowerCase()===ac&&x.sec.toLowerCase()===sec));arr.unshift({ac,sec,name});if(arr.length>8)arr.length=8;localStorage.setItem('psng_saved_themes',JSON.stringify(arr));if(nm)nm.value='';toast('Tema '+(name||(ac+' → '+sec))+' guardado');renderSavedThemes();}"
"function delCustomTheme(i){const arr=loadSavedThemes();arr.splice(i,1);localStorage.setItem('psng_saved_themes',JSON.stringify(arr));renderSavedThemes();}"
"function setTheme(ac,sec){sec=sec||'#a855f7';const r=document.documentElement.style;r.setProperty('--ps2',ac);r.setProperty('--vio',sec);r.setProperty('--ac-rgb',hexToRgb(ac));"
"localStorage.setItem('psng_ac',ac);localStorage.setItem('psng_sec',sec);const pk=document.getElementById('acpick'),sk=document.getElementById('secpick');if(pk)pk.value=ac;if(sk)sk.value=sec;"
"document.querySelectorAll('.sw[data-ac]').forEach(b=>b.classList.toggle('on',b.dataset.ac===ac&&(b.dataset.sec||'#a855f7')===sec));renderSavedThemes();}"
"document.addEventListener('keydown',e=>{const tg=(e.target&&e.target.tagName)||'';if(tg==='INPUT'||tg==='TEXTAREA'||tg==='SELECT'){if(e.key==='Escape')document.getElementById('pmodal').className='modalbg';return;}"
"const k=e.key.toLowerCase();if(k==='m')toggleMute();else if(k==='d')toggleDeaf();else if(k==='escape')document.getElementById('pmodal').className='modalbg';});"
"function renderFriends(){const q=(document.getElementById('fsearch').value||'').toLowerCase();"
"const el=document.getElementById('friends');const arr=allFriends.filter(f=>(!onlineOnly||f.onlineStatus==='online')&&(f.onlineId||'').toLowerCase().includes(q))"
".sort((a,b)=>((b.onlineStatus==='online')-(a.onlineStatus==='online'))||(favs.friends.includes(b.accountId)-favs.friends.includes(a.accountId)));"
"const onArr=arr.filter(f=>f.onlineStatus==='online'),offArr=arr.filter(f=>f.onlineStatus!=='online');"
"const card=f=>{const on=f.onlineStatus==='online',fv=favs.friends.includes(f.accountId);"
"const av=f.avatarUrl?`<img src='${esc(f.avatarUrl)}' style='width:34px;height:34px;border-radius:50%;object-fit:cover;border:1px solid var(--bd)'>`:"
"`<div style='width:34px;height:34px;border-radius:50%;background:var(--card2);display:grid;place-items:center;font-weight:700'>${esc((f.onlineId||'?')[0])}</div>`;"
"return `<div class='item${on?' onf':''}'><div class='fclick' title='Ver perfil' onclick=\"openProfile('${esc(f.accountId)}')\" style='display:flex;align-items:center;gap:9px;min-width:0;flex:1'>${av}<div style='min-width:0'>`+"
"`<div style='white-space:nowrap;overflow:hidden;text-overflow:ellipsis'><span class='dot ${on?'on':''}' style='display:inline-block;margin-right:5px'></span><b>${esc(f.onlineId)}</b></div>`+"
"`<div style='font-size:.71rem;color:#94a3b8;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>${on?esc(f.gameTitle||(f.platform||'Online')):'Offline'}</div></div></div>`+"
"`<div class='row' style='margin:0;gap:4px;flex-shrink:0'><button class='sm fav ${fv?'on':''}' title='Favorito' onclick=\"toggleFav('friends','${esc(f.accountId)}')\">${fv?'★':'☆'}</button>`+"
"`<button class='sm' onclick=\"openDm('${esc(f.accountId)}','${esc(f.onlineId)}')\">Chat</button>`+"
"`<button class='sm' onclick=\"createParty('${esc(f.accountId)}')\">Invitar</button></div></div>`;};"
"el.innerHTML=(onArr.length?`<div class='sec'>Conectados · ${onArr.length}</div>`+onArr.map(card).join(''):'')+(offArr.length?`<div class='sec'>Desconectados · ${offArr.length}</div>`+offArr.map(card).join(''):'')||'<p class=hint>Sin resultados</p>';}"
"async function loadGroups(){if(busyGroups)return;busyGroups=true;try{await loadFavs();const el=document.getElementById('groups');if(!allGroups.length)el.innerHTML='<p class=hint>Cargando...</p>';"
"const d=await req('/api/psn/groups','GET');if(!d.ok){if(d.error==='Servidor ocupado')return;if(!allGroups.length)el.innerHTML='<p class=hint>'+esc(d.error||'Error')+'</p>';return;}"
"allGroups=d.groups||[];renderGroups();"
"if(!curChat.gid){const hid=favs.hidden_groups||[];const v=allGroups.find(g=>!hid.includes(g.groupId)&&g.threadId)||allGroups.find(g=>g.threadId);"
"if(v)openChat(v.groupId,v.threadId,v.name||'Grupo');}}catch(e){}finally{busyGroups=false;}}"
"let lastPreviewByGroup=new Map();"
"function renderGroups(){const el=document.getElementById('groups');const hid=favs.hidden_groups||[];"
"const vis=allGroups.filter(g=>showHidden||!hid.includes(g.groupId));"
"document.getElementById('gcnt').textContent=vis.length+' / '+allGroups.length;"
"const arr=[...vis].sort((a,b)=>((b.isFavorite||favs.groups.includes(b.groupId))-(a.isFavorite||favs.groups.includes(a.groupId))));"
"el.innerHTML=arr.map(g=>{const fv=g.isFavorite||favs.groups.includes(g.groupId),isH=hid.includes(g.groupId);"
"const ms=[...(g.members||[])].sort((a,b)=>(favs.friends.includes(b.accountId)-favs.friends.includes(a.accountId)));"
"const topNames=ms.slice(0,3).map(m=>favs.friends.includes(m.accountId)?('★'+esc(m.onlineId)):esc(m.onlineId)).join(', ');"
"const more=ms.length>3?(' +'+(ms.length-3)+' más'):'';"
"const nm=g.name||((ms.map(m=>m.onlineId).slice(0,3).join(', '))||g.groupId);"
"const pv=lastPreviewByGroup.get(g.groupId);"
"const pvHtml=pv?`<div style='font-size:.73rem;color:#cbd5e1;margin-top:3px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:250px'>💬 <b>${esc(pv.snd)}:</b> ${esc(pv.txt)}${pv.ts?` <span style='opacity:.6'>· ${pv.ts}</span>`:''}</div>`:'';"
"return `<div class='item${fv?' gfav':''}' style='flex-direction:column;align-items:stretch;gap:6px'><div><b>${fv?'<span style=\"color:#facc15\">★</span> ':''}${g.unread?'<span class=\"dot on\" style=\"display:inline-block;margin-right:5px;width:7px;height:7px\"></span>':''}${esc(nm)}</b>`+"
"`<div style='font-size:.73rem;color:#94a3b8;margin-top:2px'>${topNames}${more}</div>${pvHtml}</div>`+"
"`<div class='row' style='margin:0;gap:5px'><button class='sm fav ${fv?'on':''}' onclick=\"toggleFav('groups','${g.groupId}')\">${fv?'★':'☆'}</button>`+"
"`<button class='sm' onclick=\"openChat('${g.groupId}','${g.threadId||''}','${nm.replace(/'/g,'')}',true)\">Chat</button>`+"
"`<button class='sm' onclick=\"toggleFav('hidden_groups','${g.groupId}')\">${isH?'Mostrar':'Ocultar'}</button>`+"
"`<button class='sm ok' onclick=\"startGroup('${g.groupId}','${nm.replace(/'/g,'')}')\">Iniciar</button></div></div>`;}).join('')||'<p class=hint>No hay grupos visibles</p>';"
"const cl=document.getElementById('chatlist'),cc=document.getElementById('ccnt');"
"const isFavG=g=>g.isFavorite||favs.groups.includes(g.groupId);"
"const allSorted=[...allGroups].sort((a,b)=>(isFavG(b)-isFavG(a)));"
"const favGs=allSorted.filter(isFavG);"
"const recGs=allSorted.filter(g=>!isFavG(g)&&g.threadId).slice(0,4);"
"const dmFriends=[...allFriends].sort((a,b)=>((b.onlineStatus==='online')-(a.onlineStatus==='online'))||(favs.friends.includes(b.accountId)-favs.friends.includes(a.accountId))).slice(0,6);"
"if(cc)cc.textContent=favGs.length+recGs.length+dmFriends.length;"
"const gRow=g=>{const fv=isFavG(g);const nm=g.name||((g.members||[]).map(m=>m.onlineId).slice(0,2).join(', ')||g.groupId);"
"const pv=lastPreviewByGroup.get(g.groupId);const act=(curChat.gid===g.groupId);"
"return `<div class='citem${act?' on':''}' onclick=\"openChat('${g.groupId}','${g.threadId||''}','${nm.replace(/'/g,'')}',true)\">`+"
"`<div style='width:34px;height:34px;border-radius:50%;background:${fv?'rgba(250,204,21,.16)':'rgba(var(--ac-rgb),.18)'};color:${fv?'#facc15':'inherit'};border:1px solid ${fv?'rgba(250,204,21,.45)':'transparent'};display:grid;place-items:center;font-weight:700;flex-shrink:0'>${fv?'★':esc((nm||'?')[0])}</div>`+"
"`<div style='min-width:0;flex:1'><div style='font-size:.82rem;font-weight:700;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>${g.unread?'<span class=\"dot on\" style=\"display:inline-block;margin-right:4px;width:6px;height:6px\"></span>':''}${esc(nm)}</div>`+"
"`<div style='font-size:.7rem;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>${pv?esc(pv.snd+': '+pv.txt):'Pulsa para ver mensajes'}</div></div></div>`;};"
"const fRow=f=>{const on=f.onlineStatus==='online',fv=favs.friends.includes(f.accountId);"
"const av=f.avatarUrl?`<img src='${esc(f.avatarUrl)}' style='width:34px;height:34px;border-radius:50%;object-fit:cover;border:1px solid var(--bd);flex-shrink:0'>`:`<div style='width:34px;height:34px;border-radius:50%;background:var(--card2);display:grid;place-items:center;font-weight:700;flex-shrink:0'>${esc((f.onlineId||'?')[0])}</div>`;"
"const act=(curChat.name===f.onlineId);"
"return `<div class='citem${act?' on':''}' onclick=\"openDm('${esc(f.accountId)}','${esc(f.onlineId)}')\">${av}<div style='min-width:0;flex:1'>`+"
"`<div style='font-size:.82rem;font-weight:700;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'><span class='dot ${on?'on':''}' style='display:inline-block;margin-right:4px;width:6px;height:6px'></span>${fv?'<span style=\"color:#facc15\">★</span> ':''}${esc(f.onlineId)}</div>`+"
"`<div style='font-size:.7rem;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>${on?esc(f.gameTitle||(f.platform||'Online')):'Mensaje directo'}</div></div></div>`;};"
"if(cl){cl.innerHTML=(favGs.length?`<div class='sec'>Favoritos · ${favGs.length}</div>`+favGs.map(gRow).join(''):'')+(recGs.length?`<div class='sec'>Recientes · ${recGs.length}</div>`+recGs.map(gRow).join(''):'')+(dmFriends.length?`<div class='sec'>Mensajes directos · ${dmFriends.length}</div>`+dmFriends.map(fRow).join(''):'')||'<p class=hint>Sin chats</p>';}}"
"async function openChat(gid,tid,nm,go){curChat={gid,tid,name:nm};lastMsgKey='';document.getElementById('chatTitle').textContent=nm||'Chat';"
"const av=document.getElementById('chatAv'),cs=document.getElementById('chatSub'),url=avatarOf(nm);"
"if(av){if(url){av.src=url;av.style.display='block';}else av.style.display='none';}"
"if(cs){const fr=allFriends.find(x=>(x.onlineId||'').toLowerCase()===(nm||'').toLowerCase());cs.textContent=fr?(fr.onlineStatus==='online'?'Online':'Offline'):'Grupo';}"
"renderGroups();if(go)setTab('chats');else loadMsgs();}"
"async function openDm(aid,nm){const d=await req('/api/psn/dm','POST',{accountId:aid});if(d.ok&&d.groupId)openChat(d.groupId,d.threadId,nm,true);else toast(d.error||'Error abriendo chat');}"
"let prevMsgByChat=new Map();"
"async function loadMsgs(){if(!curChat.gid||!curChat.tid||busyMsgs)return;busyMsgs=true;try{const gidNow=curChat.gid,el=document.getElementById('msgs');"
"const nearBottom=(el.scrollHeight-el.scrollTop-el.clientHeight)<60;"
"const d=await req(`/api/psn/messages?groupId=${encodeURIComponent(curChat.gid)}&threadId=${encodeURIComponent(curChat.tid)}`,'GET');"
"if(!d||d.ok===false||!Array.isArray(d.messages))return;"
"if(curChat.gid!==gidNow)return;"
"const arr=d.messages.slice();"
"const me=(document.getElementById('puser').textContent||'').trim();"
"const last=arr.length?arr[0]:null;"
"const lkey=last?(((last.sender&&last.sender.onlineId)||'')+':'+(last.body||'')):'';"
"const oldKey=prevMsgByChat.get(gidNow);"
"if(oldKey!==undefined&&lkey&&lkey!==oldKey&&last){const snd=(last.sender&&last.sender.onlineId)||'PSN';"
"if(!me||snd!==me)psnNotify('Mensaje de '+snd,(last.body||'').slice(0,90),'💬',true,avatarOf(snd));}"
"prevMsgByChat.set(gidNow,lkey);"
"if(last){const ptxt=(last.body||(last.messageDetail&&last.messageDetail.imageMessageDetail?'📷 Imagen':'')).slice(0,48);"
"const pts=last.createdTimestamp?new Date(Number(last.createdTimestamp)).toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'}):'';"
"const oldPv=lastPreviewByGroup.get(gidNow);const pnew={snd:(last.sender&&last.sender.onlineId)||'PSN',txt:ptxt,ts:pts};"
"if(!oldPv||oldPv.txt!==pnew.txt||oldPv.snd!==pnew.snd){lastPreviewByGroup.set(gidNow,pnew);renderGroups();}}"
"const mkey=gidNow+'|'+arr.map(m=>((m.sender&&m.sender.onlineId)||'')+':'+(m.body||'')).join('|');"
"if(mkey===lastMsgKey)return;lastMsgKey=mkey;"
"el.className='list msgs';let prevDay='',prevSnd='';el.innerHTML=arr.map(m=>{const s=(m.sender&&m.sender.onlineId)||'PSN';const isMe=(me&&s===me);const md=m.messageDetail||{};"
"const dt=m.createdTimestamp?new Date(Number(m.createdTimestamp)):null;"
"const dayLbl=dt?((dt.toDateString()===new Date().toDateString())?'Hoy':dt.toLocaleDateString([],{day:'2-digit',month:'2-digit'})):''"
";const sep=(dayLbl&&dayLbl!==prevDay)?`<div class='daysep'>${dayLbl}</div>`:'';prevDay=dayLbl;"
"const same=(prevSnd===s&&!sep);prevSnd=s;"
"let extra='';"
"if(md.imageMessageDetail&&md.imageMessageDetail.resourceId){const u='/api/psn/media?groupId='+encodeURIComponent(gidNow)+'&resourceId='+encodeURIComponent(md.imageMessageDetail.resourceId);"
"extra=`<div style='margin-top:6px'><img src='${u}' data-rt='0' onerror=\"if((+this.dataset.rt)<2){this.dataset.rt=(+this.dataset.rt)+1;const _u=this.src;setTimeout(()=>{this.src=_u+'&_r='+this.dataset.rt},500*(+this.dataset.rt));}\" style='max-width:260px;max-height:220px;border-radius:10px;border:1px solid var(--bd);cursor:pointer' onclick=\"window.open('${u}','_blank')\"></div>`;}"
"else if(md.voiceMessageDetail&&md.voiceMessageDetail.resourceId){const u='/api/psn/media?groupId='+encodeURIComponent(gidNow)+'&resourceId='+encodeURIComponent(md.voiceMessageDetail.resourceId);"
"extra=`<div style='margin-top:6px'><audio src='${u}' controls preload='none' style='max-width:240px;height:32px'></audio></div>`;}"
"else if(md.videoMessageDetail&&md.videoMessageDetail.ugcId){const uid=esc(md.videoMessageDetail.ugcId);"
"extra=`<div style='margin-top:6px'><button class='sm' onclick=\"loadUgc(this,'${esc(gidNow)}','${uid}')\">Ver videoclip</button></div>`;}"
"const tsStr=dt?dt.toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'}):'';"
"const av=!isMe&&!same?avatarOf(s):'';"
"const avHtml=!isMe?(av?`<img class='mav' src='${esc(av)}'>`:`<div style='width:24px;flex-shrink:0'></div>`):'';"
"return `${sep}<div class='mrow${isMe?' me':''}'>${avHtml}<div class='msg${isMe?' me':''}'>${!same?`<b>${esc(s)}${tsStr?` <span style='font-weight:400;opacity:.6;font-size:.65rem'>${tsStr}</span>`:''}</b>`:''}${esc(m.body||'')}${extra}</div></div>`;}).join('')||'<p class=hint>Sin mensajes</p>';"
"if(el.scrollTop<80||arr.length<12){scrollMsgsTop();}}catch(e){}finally{busyMsgs=false;}}"
"async function loadUgc(btn,gid,uid){btn.disabled=true;btn.textContent='Buscando...';try{const d=await req('/api/psn/ugc?groupId='+encodeURIComponent(gid)+'&ugcId='+encodeURIComponent(uid),'GET');"
"const s=JSON.stringify(d||{});const m=s.match(/https:\\/\\/[^\"\\\\]+\\.(mp4|m3u8|jpg|jpeg|png)[^\"\\\\]*/i);"
"if(m){const url=m[0];btn.outerHTML=/\\.(mp4|m3u8)/i.test(m[1])?`<video src='${esc(url)}' controls playsinline style='max-width:280px;border-radius:10px;margin-top:4px'></video>`:`<img src='${esc(url)}' style='max-width:260px;border-radius:10px;cursor:pointer' onclick=\"window.open('${esc(url)}','_blank')\">`;}"
"else{btn.textContent='Sin acceso directo al vídeo';toast('Sony no devolvió URL pública del clip');}}catch(e){btn.textContent='Error cargando clip';}}"
"async function sendMsg(){const inp=document.getElementById('mtxt');const txt=inp.value.trim();if(!txt||!curChat.gid||!curChat.tid)return;"
"const d=await req('/api/psn/messages/send','POST',{groupId:curChat.gid,threadId:curChat.tid,body:txt});if(d.ok){inp.value='';loadMsgs();}else toast(d.error||'Error enviando');}"
"async function setPeer(ssrc,vol,mut){await req('/api/psn/voice/peer','POST',{ssrc:ssrc,vol_pct:Number(vol),muted:mut?1:0});refresh();}"
"async function startGroup(gid,gnm){toast('Iniciando grupo y conectando voz...');const d=await req('/api/psn/parties/create','POST',{groupId:gid,groupName:gnm||''});"
"if(!d.ok)toast(d.error||'Error iniciando grupo');else{curSid=d.sessionId||'';document.getElementById('sid').value=curSid;await loadParties();setTab('grupo');if(curSid)await voiceId(curSid);}}"
"async function loadParties(){if(busyParties)return;busyParties=true;try{const el=document.getElementById('parties');if(!el.children.length)el.innerHTML='<p class=hint>Cargando...</p>';"
"const d=await req('/api/psn/parties','GET');if(d.ok===false){if(d.error==='Servidor ocupado')return;el.innerHTML='<p class=hint>'+esc(d.error||'Error')+'</p>';return;}"
"const arr=d.v2PartySessions||[];allParties=arr;"
"const pMap=new Map();"
"arr.forEach(p=>{const mnames=(p.members||[]).map(m=>(m.onlineId||m.accountId));"
"const pname=p.sessionName||('Sala de '+(mnames.slice(0,3).join(', ')||'voz'));"
"const mset=new Map((p.members||[]).map(m=>[m.accountId,{name:m.onlineId||m.accountId,sh:!!m.isOnShareScreen}]));"
"pMap.set(p.sessionId,{pname,mset});"
"if(prevParties!==null){const oldP=prevParties.get(p.sessionId);"
"if(!oldP){mset.forEach(v=>psnNotify(v.name+' en grupo activo',pname,'🎮',true,avatarOf(v.name)));}"
"else{mset.forEach((v,k)=>{if(!oldP.mset.has(k))psnNotify(v.name+' se ha unido al grupo',pname,'🎮',true,avatarOf(v.name));"
"else if(!oldP.mset.get(k).sh&&v.sh)psnNotify(v.name+' comparte pantalla',pname,'📺',true,avatarOf(v.name));});"
"oldP.mset.forEach((v,k)=>{if(!mset.has(k))psnNotify(v.name+' salió del grupo',pname,'👋',false,avatarOf(v.name));});}}});"
"prevParties=pMap;"
"if(!curSid&&arr.length)curSid=arr[0].sessionId;"
"const curP=arr.find(x=>x.sessionId===curSid)||arr[0]||null;"
"document.getElementById('gbadge').textContent=curP?((curP.members||[]).length+' en sala'):'Inactivo';"
"const gm=document.getElementById('gmembers');if(gm){if(curP){"
"const pn=curP.sessionName||('Sala de '+(curP.members||[]).map(m=>m.onlineId).slice(0,3).join(', '));"
"document.getElementById('gtitle').textContent=pn;curSid=curP.sessionId;"
"gm.innerHTML=(curP.members||[]).map(m=>`<div class='item'><div><b>${m.isOnShareScreen?'📺 ':''}${m.onlineId||m.accountId}</b>`+"
"`<div style='font-size:.73rem;color:#94a3b8'>${m.platform||'PSN'}</div></div>`+"
"`<div class='row' style='margin:0'>${m.isOnShareScreen?`<button class='sm ok' onclick=\"watchShare('${curP.sessionId}','${m.accountId}','${m.platform||''}')\">Ver Pantalla</button>`:''}`+"
"`<button class='sm' onclick=\"openDm('${m.accountId}','${m.onlineId||''}');setTab('social')\">Chat</button></div></div>`).join('');"
"}else{document.getElementById('gtitle').textContent='Sala de Grupo';const favG=allGroups.filter(g=>g.isFavorite||favs.groups.includes(g.groupId)).slice(0,2);"
"gm.innerHTML='<p class=hint>No estás en ningún grupo activo</p>'+(favG.length?favG.map(g=>`<div class='item'><b>★ ${esc(g.name||'Grupo')}</b><button class='sm ok' onclick=\"startGroup('${g.groupId}','${esc(g.name||'')}')\">Iniciar</button></div>`).join(''):'');}}"
"el.innerHTML=arr.map(p=>{const sh=(p.members||[]).find(m=>m.isOnShareScreen);"
"const mnames=(p.members||[]).map(m=>(m.isOnShareScreen?'📺 ':'')+(m.onlineId||m.accountId));"
"const pname=p.sessionName||('Sala de '+(mnames.slice(0,3).join(', ')||'voz'));"
"return `<div class='item'><div><b>${pname}</b>`+"
"`<div style='font-size:.75rem;color:#94a3b8'>${mnames.join(', ')}</div></div>`+"
"`<div class='row' style='margin:0'><button class='sm ok' onclick=\"openParty('${p.sessionId}')\">Entrar</button>`+"
"`${sh?`<button class='sm' onclick=\"watchShare('${p.sessionId}','${sh.accountId}','${sh.platform||''}');setTab('grupo')\">Ver Pantalla</button>`:''}`+"
"`<button class='sm danger' onclick=\"leaveId('${p.sessionId}')\">Salir</button></div></div>`;}).join('')||'<p class=hint>No hay grupos activos</p>';}catch(e){}finally{busyParties=false;}}"
"async function openParty(id){curSid=id;setTab('grupo');if(prevVState!==3)await voiceId(id,true);}"
"async function connectCurVoice(){if(!curSid){toast('No hay grupo seleccionado');return;}await voiceId(curSid,true);}"
"async function leaveCurParty(){if(!curSid)return;const id=curSid;curSid='';await leaveId(id);}"
"async function inviteSel(){const sel=document.getElementById('ginv');if(!curSid||!sel||!sel.value){toast('Selecciona grupo y amigo');return;}"
"const d=await req('/api/psn/parties/invite','POST',{sessionId:curSid,accountId:sel.value});toast(d.ok?'Invitación enviada':(d.error||'Error'));}"
"async function watchShare(sid,aid,plat){toast('Conectando pantalla compartida...');const d=await req('/api/psn/share/start','POST',{sessionId:sid,accountId:aid,platform:plat});toast(d.ok?'Pantalla conectada':(d.error||'Error'));refresh();}"
"async function stopShare(){await req('/api/psn/share/stop','POST',{});toast('Pantalla detenida');refresh();}"
"async function voiceId(id,doJoin){toast('Conectando al grupo...');const d=await req('/api/psn/voice/connect_async','POST',{sessionId:id,join:doJoin?1:0});if(!d.ok){const d2=await req('/api/psn/voice/connect','POST',{sessionId:id});toast(d2.ok?'Voz conectada al grupo':(d2.error||'Error de voz'));}else toast('Conectando voz al grupo...');setTimeout(()=>{loadParties();refresh();},1200);}"
"async function disconnectVoice(){await req('/api/psn/voice/disconnect','POST',{});toast('Voz desconectada');refresh();}"
"async function createParty(id){toast('Creando grupo...');const d=await req('/api/psn/parties/create','POST',id?{invitee_account_id:id}:{});"
"if(!d.ok)toast(d.error||'Error creando grupo');else{curSid=d.sessionId||'';document.getElementById('sid').value=curSid;await loadParties();setTab('grupo');if(curSid)await voiceId(curSid,false);}}"
"async function joinId(id){if(!id)return;curSid=id;setTab('grupo');await voiceId(id,true);}"
"async function leaveId(id){if(!id)return;toast('Saliendo del grupo...');const d=await req('/api/psn/parties/leave_async','POST',{sessionId:id});if(curSid===id)curSid='';document.getElementById('gmembers').innerHTML='<p class=hint>Sin grupo activo</p>';document.getElementById('vpeers').innerHTML='';toast(d.ok?'Has salido del grupo':(d.error||'Error'));setTimeout(()=>{loadParties();refresh();},900);}"
"function joinParty(){joinId(document.getElementById('sid').value.trim());}"
"function leaveParty(){leaveId(document.getElementById('sid').value.trim());}"
"async function stopApp(){if(!confirm('¿Detener PartyLink en la PS5?'))return;await req('/api/stop','POST',{});toast('PartyLink detenido');}"
"let liveBusy=false,liveTimer=null,lastPingUi=0;"
"function needEq(){return !document.hidden&&(curTab==='grupo'||curTab==='ajustes');}"
"function scheduleLive(){clearTimeout(liveTimer);liveTimer=null;if(!document.hidden){liveTimer=setTimeout(refresh,needEq()?220:1200);}}"
"function restartLive(){clearTimeout(liveTimer);liveTimer=null;if(!document.hidden){refresh();}}"
"async function refresh(){if(liveBusy||document.hidden)return;liveBusy=true;try{const t0=performance.now();const L=await req('/api/live?bands='+(needEq()?1:0),'GET');const nowP=performance.now(),curPing=Math.max(1,Math.round(nowP-t0));pingSum+=curPing;pingCnt++;if(nowP-lastPingUi>=1000){lastPingUi=nowP;const pms=document.getElementById('pingms');if(pms)pms.textContent=curPing+' ms';}const d=L.audio;st=d;"
"for(let i=0;i<3;i++)document.getElementById('m'+i).className=(d.mode===i?'active':'');"
"[2,0].forEach(p=>{const b=document.getElementById('op'+p);if(b)b.className='sm'+(d.out_port_type===p?' active':'');});"
"const v1=document.getElementById('vol');if(document.activeElement!==v1){v1.value=d.volume_pct;document.getElementById('volv').textContent=d.volume_pct;}"
"const v2=document.getElementById('vol2'),vv2=document.getElementById('volv2');if(v2&&document.activeElement!==v2){v2.value=d.volume_pct;if(vv2)vv2.textContent=d.volume_pct;}"
"document.getElementById('bmute').className=d.muted?'active':'';document.getElementById('bdeaf').className=d.deafened?'active':'';"
"document.getElementById('bmute2').className='sm'+(d.muted?' active':'');"
"document.getElementById('bdeaf2').className='sm'+(d.deafened?' active':'');"
"const qm=document.getElementById('qmute'),qmt=document.getElementById('qmt'),qd=document.getElementById('qdeaf'),qdt=document.getElementById('qdt');"
"if(qm){qm.className='qbtn'+(d.muted?' off':'');if(qmt)qmt.textContent=d.muted?'Mute':'Micro';}"
"if(qd){qd.className='qbtn'+(d.deafened?' off':'');if(qdt)qdt.textContent=d.deafened?'Sordo':'Audio';}"
"document.getElementById('hwm').textContent=d.hw_muted?'Micro mando: Mute':'Micro mando: Activo';"
"document.getElementById('vu').style.width=Math.min(100,Math.round(d.mic_peak*100/32767))+'%';"
"if(needEq()){['eq','eq2'].forEach(eid=>{const eq=document.getElementById(eid);if(eq&&eq.offsetParent!==null){if(!eq.children.length){for(let k=0;k<16;k++){const b=document.createElement('div');b.className='eqb';eq.appendChild(b);}}"
"const bs=d.bands||[];for(let k=0;k<16;k++){const v=bs[k]||4;eq.children[k].style.height=v+'%';}}});}"
"document.getElementById('mr').textContent=(d.in_rate?Math.round(d.in_rate/1000)+' kHz':'--');"
"document.getElementById('mf').textContent=d.frames_ok+' / '+d.underruns;"
"document.getElementById('mdb').textContent=d.mic_rms_db.toFixed(1)+' dB';"
"const p=L.psn;const dot=document.getElementById('pdot');"
"dot.className='dot '+(p.logged_in?'on':'');document.getElementById('ptxt').textContent=p.logged_in?('Conectado: '+p.online_id):'PSN Desconectado';"
"document.getElementById('psnbadge').textContent=p.logged_in?'Activa (Auto-renovable)':(p.has_refresh?'Reconectando...':'Sin sesión');"
"document.getElementById('puser').textContent=p.online_id||'--';"
"document.getElementById('pacc').textContent=p.logged_in?('En '+Math.round(p.expires_in_sec/60)+' min'):(p.has_refresh?'Automática':'--');"
"const pu2=document.getElementById('puser2'),pa2=document.getElementById('pacc2'),pb2=document.getElementById('psnbadge2');"
"if(pu2)pu2.textContent=p.online_id||'--';if(pa2)pa2.textContent=document.getElementById('pacc').textContent;"
"if(pb2)pb2.textContent=p.logged_in?'Activa':'Sin sesión';"
"document.getElementById('pduid').textContent=p.duid_prefix+' ('+p.duid_len+')';"
"document.getElementById('perr').textContent=p.last_error||'';"
"async function initLoad(){await loadGroups();await loadParties();await loadFriends();await loadFriendReqs();scheduleSocial();}"
"if(prevPsnOn===false&&p.logged_in){playNotifSound();}prevPsnOn=!!p.logged_in;"
"if(p.logged_in&&!didAuto){didAuto=true;initLoad();}"
"const v=L.voice;"
"if(prevVState!==3&&v.state===3){vStartMs=Date.now();psnNotify('Voz conectada',v.remote||'Audio WebRTC activo','🟢',false);}"
"else if(prevVState===3&&v.state===0){vStartMs=0;psnNotify('Voz desconectada','','🔇',false);}"
"else if(prevVState!==4&&v.state===4)psnNotify('Error de voz',v.last_error||'Fallo de conexión','🔴',false);"
"prevVState=v.state;"
"const sd=document.getElementById('sdur'),sp=document.getElementById('spkt'),spi=document.getElementById('sping');"
"if(sd)sd.textContent=vStartMs?fmtDur(Date.now()-vStartMs):'00:00:00';"
"if(sp)sp.textContent=(v.tx_packets||0)+' / '+(v.rx_packets||0);"
"if(spi)spi.textContent=(pingCnt?Math.round(pingSum/pingCnt)+' ms':'--')+' / '+(d.underruns||0);"
"const vc=v.state===3?'on':((v.state===1||v.state===2)?'wait':(v.state===4?'err':''));"
"const vt=v.state===3?'Voz conectada':(v.state===1?'Conectando (ICE)...':(v.state===2?'Conectando (DTLS)...':(v.state===4?('Error: '+(v.last_error||'fallo')):'Voz desconectada')));"
"[['vtop','vtopd','vtopt'],['vbadge','vbd1','vbt1'],['vbadge2','vbd2','vbt2']].forEach(([p,d,t])=>{"
"const pe=document.getElementById(p),de=document.getElementById(d),te=document.getElementById(t);"
"if(pe)pe.className='vpill'+(vc?' '+vc:'');if(de)de.className='dot'+(vc?' '+vc:'');if(te)te.textContent=vt;});"
"const bc=document.getElementById('bconn'),bd=document.getElementById('bdisc'),bl=document.getElementById('bleave');"
"if(bc)bc.disabled=(!curSid||v.state===1||v.state===2||v.state===3);"
"if(bd)bd.disabled=(v.state===0);"
"if(bl)bl.disabled=(!curSid);"
"if(v.mic_gain_pct!==undefined){const mv1=document.getElementById('mvol');if(document.activeElement!==mv1){mv1.value=v.mic_gain_pct;document.getElementById('mvolv').textContent=v.mic_gain_pct;}"
"const mv2=document.getElementById('mvol2'),mvv2=document.getElementById('mvolv2');if(mv2&&document.activeElement!==mv2){mv2.value=v.mic_gain_pct;if(mvv2)mvv2.textContent=v.mic_gain_pct;}}"
"document.getElementById('vst').textContent=v.active?('WebRTC '+v.remote+' | TX='+v.tx_packets+' RX='+v.rx_packets+(v.last_error?' | '+v.last_error:'')):'';"
"const pkey=JSON.stringify(v.peers||[]);if(window._pkey!==pkey){window._pkey=pkey;"
"document.getElementById('vpeers').innerHTML=(v.peers||[]).map(x=>`<div class='item'><span>${x.speaking?'🔊 ':''}ID ${x.ssrc}</span>`+"
"`<input type='range' min='0' max='200' value='${x.vol_pct}' onchange=\"setPeer(${x.ssrc},this.value,${x.muted})\" style='max-width:110px'>`+"
"`<button class='sm ${x.muted?'danger':''}' onclick=\"setPeer(${x.ssrc},${x.vol_pct},${x.muted?0:1})\">${x.muted?'Silenciado':'Silenciar'}</button></div>`).join('');}"
"const sh=L.share;const shn=['Inactiva','Señalización','ICE','DTLS','Recibiendo','Error'];"
"document.getElementById('shbadge').textContent=shn[sh.state]||'Inactiva';"
"document.getElementById('bstopsh').style.display=(sh.state>0)?'inline-flex':'none';"
"const shTxt=sh.state>0?('Estado: '+(shn[sh.state]||'')+' | Capa='+sh.layer+' | Video='+sh.video_bytes+' B'+(sh.last_error?' | '+sh.last_error:'')):'Cuando alguien comparta pantalla en el grupo aparecerá aquí.';"
"document.getElementById('shwho').textContent=sh.state>0?('Pantalla compartida ('+(shn[sh.state]||'')+')'):'Ninguna pantalla compartida';"
"document.getElementById('shst').textContent=shTxt;"
"document.getElementById('pipst').textContent=sh.state>0?shTxt:'Sin transmisión activa';"
"if(sh.state===4&&!window._shPump){startShareVideo();}"
"if(sh.state!==4&&window._shPump){window._shPump=false;}"
"}catch(e){}finally{liveBusy=false;scheduleLive();}}"
"let shCursor=0n,vdec=null;"
"function drawVFrame(fr){['shcan','pipcan'].forEach(id=>{const c=document.getElementById(id);if(!c)return;"
"c.style.display='block';if(c.width!==fr.displayWidth)c.width=fr.displayWidth;if(c.height!==fr.displayHeight)c.height=fr.displayHeight;"
"c.getContext('2d').drawImage(fr,0,0);});const ph=document.getElementById('shph');if(ph)ph.style.display='none';fr.close();}"
"function isH264Key(nal){for(let i=0;i+4<nal.length;i++){if(nal[i]===0&&nal[i+1]===0){let o=0;if(nal[i+2]===1)o=i+3;else if(nal[i+2]===0&&nal[i+3]===1)o=i+4;"
"if(o&&o<nal.length){const t=nal[o]&0x1f;if(t===5||t===7)return true;i=o;}}}return false;}"
"async function startShareVideo(){if(window._shPump)return;window._shPump=true;let gotKey=false,lastTs=0;"
"if(typeof VideoDecoder==='undefined'){return;}"
"if(!vdec){vdec=new VideoDecoder({output:drawVFrame,error:()=>{gotKey=false;}});vdec.configure({codec:'avc1.42e01f'});}"
"while(window._shPump){try{const r=await fetch('/api/psn/share/video?cursor='+shCursor.toString());"
"const ab=await r.arrayBuffer();if(ab.byteLength>8){shCursor=new DataView(ab).getBigUint64(0,true);"
"const nal=new Uint8Array(ab,8);const isKey=isH264Key(nal);if(isKey)gotKey=true;"
"if(gotKey&&vdec&&vdec.state==='configured'){const ts=Math.max(lastTs+1,Math.round(performance.now()*1000));lastTs=ts;"
"vdec.decode(new EncodedVideoChunk({type:isKey?'key':'delta',timestamp:ts,data:nal}));}}"
"}catch(e){}await new Promise(ok=>setTimeout(ok,33));}}"
"let socialTimer=null,socialTickN=0,socialBusy=false;"
"function scheduleSocial(){clearTimeout(socialTimer);socialTimer=null;if(!document.hidden&&didAuto){socialTimer=setTimeout(socialTick,7000);}}"
"async function socialTick(){if(socialBusy||document.hidden||!didAuto){scheduleSocial();return;}socialBusy=true;socialTickN++;"
"try{await loadParties();if(curTab==='chats'&&curChat.gid&&curChat.tid)await loadMsgs();"
"if(socialTickN%3===0)await loadFriends();"
"if(socialTickN%8===0){await loadGroups();await loadFriendReqs();}}catch(e){}finally{socialBusy=false;scheduleSocial();}}"
"const mu=document.getElementById('moburl');if(mu)mu.textContent=location.origin;"
"if(localStorage.getItem('psng_ac'))setTheme(localStorage.getItem('psng_ac'),localStorage.getItem('psng_sec')||'#a855f7');else renderSavedThemes();"
"if(localStorage.getItem('tvfav')==='1'){const fc=document.getElementById('tvfav');if(fc)fc.checked=true;}"
"if(localStorage.getItem('psng_nsnd')==='0'){const sc=document.getElementById('nsndchk');if(sc)sc.checked=false;}"
"const I18N_K=["
"'Grupos, voz, chat y amigos reales de PSN sin vincular tu cuenta a la consola',"
"'Micro','Audio','Voz desconectada','Voz conectada','PSN Desconectado','Detener','Social','Chats','Grupo','Inactivo','Ajustes',"
"'Grupos de Voz Activos','Actualizar','Unirse','Salir','Cargando grupos activos...','Mis Grupos (PSN)',"
"'Favoritos arriba, vista limpia y último mensaje.','Cargar','Ver todos','+ Nuevo vacío','Amigos PSN',"
"'Conectados primero; pulsa en un amigo para ver su perfil.','Buscar amigo...','Solo online','Añadir amigo (onlineId)...','+ Añadir',"
"'Conversaciones','Tus grupos y mensajes recientes.','Mensajes PSN','Selecciona chat','Selecciona una conversación o pulsa Chat en un amigo',"
"'Escribe un mensaje...','Enviar','Sala de Grupo','Entra o inicia un grupo desde Social para hablar y ver pantalla compartida.',"
"'🎙️ Conectar Voz','🔇 Desconectar','Invitar','Participantes en el Grupo','Miembros en la sala y volumen individual en tiempo real.',"
"'Sin grupo activo','Audio por Participante','Pantalla Compartida','Inactiva','Mira en grande o en mini-ventana flotante la pantalla que comparta un amigo.',"
"'⛶ Pantalla grande','🗗 Imagen en pequeña','Detener Pantalla','Ninguna pantalla compartida',"
"'Cuando alguien comparta pantalla en el grupo aparecerá aquí.','Audio Rápido del Grupo','Control rápido de tu micro y del volumen del chat.',"
"'Silenciar mi micro','No oír grupo','Estadísticas de Sesión','Limpiar','Métricas locales en tiempo real (sin carga extra en la PS5).',"
"'Duración voz','Ping medio / Cortes','Audio y Micrófono','Controla cómo circula tu voz entre el mando DualSense y los auriculares.',"
"'En espera','Reposo','Eco local','Probar','Puente PSN','Volumen grupo','Probar tono','Mi micro','Silenciar micro',"
"'Perfiles:','🎮 Juego','💬 Chat','🌙 Suave','Salida voz:','Mando / Cascos','Muestreo','Tramas / Cortes','Nivel micro',"
"'Cuenta PSN','Sin sesión','Solo se configura una vez cada ~2 meses. La sesión se renueva sola cada hora sin desconectarte.',"
"'1. Abrir PlayStation','2. Obtener NPSSO','3. Pega aquí el código npsso (64 chars)...','Conectar','Usuario PSN','Auto-renovación','ID Dispositivo',"
"'Apariencia y Color de Detalles','Elige el color de acento de bordes, pestañas, espectro y controles (se guarda en tu navegador).',"
"'Color 1','Color 2','Nombre del tema...','+ Guardar tema','Acceso Móvil y Sistema','Abre PartyLink desde tu móvil o configura avisos en la TV de la PS5.',"
"'Copiar URL','Mostrar notificaciones nativas en la TV de la PS5','Solo amigos favoritos en TV','Sonido en notificaciones','Idioma',"
"'Probar notificación','Exportar favoritos','Importar favoritos','Detener PartyLink','Perfil PSN','Cargando perfil...','⤢ Grande',"
"'Prueba de notificación','PartyLink funcionando en tu PS5','Silenciar micro (M)','No oír grupo (D)','URL copiada','Auto (sistema)'"
"];"
"const I18N_D={"
"en:['Real PSN parties, voice, chat and friends without linking your account to the console',"
"'Mic','Audio','Voice disconnected','Voice connected','PSN Disconnected','Stop','Social','Chats','Party','Idle','Settings',"
"'Active Voice Parties','Refresh','Join','Leave','Loading active parties...','My Groups (PSN)',"
"'Favorites on top, clean view and latest message.','Load','Show all','+ New empty','PSN Friends',"
"'Online first; click a friend to view their profile.','Search friend...','Online only','Add friend (onlineId)...','+ Add',"
"'Conversations','Your recent groups and messages.','PSN Messages','Select chat','Select a conversation or click Chat on a friend',"
"'Type a message...','Send','Party Room','Join or start a party from Social to talk and view shared screens.',"
"'🎙️ Connect Voice','🔇 Disconnect','Invite','Party Members','Members in the room and live per-user volume.',"
"'No active party','Per-Member Audio','Screen Share','Inactive','Watch a friend\\'s shared screen fullscreen or in a floating mini-window.',"
"'⛶ Full view','🗗 Mini player','Stop Share','No shared screen',"
"'When someone shares their screen in the party it will appear here.','Quick Party Audio','Quick controls for your mic and chat volume.',"
"'Mute my mic','Deafen party','Session Stats','Reset','Live local metrics (zero extra load on PS5).',"
"'Voice time','Avg ping / Drops','Audio & Microphone','Control how your voice routes between DualSense and headset.',"
"'Standby','Idle','Local echo','Test','PSN Bridge','Party volume','Test tone','My mic','Mute mic',"
"'Presets:','🎮 Game','💬 Chat','🌙 Soft','Voice output:','Controller / Headset','Sample rate','Frames / Drops','Mic level',"
"'PSN Account','Signed out','Set up only once every ~2 months. Session auto-renews hourly without disconnecting.',"
"'1. Open PlayStation','2. Get NPSSO','3. Paste npsso code here (64 chars)...','Connect','PSN User','Auto-renew','Device ID',"
"'Appearance & Accent Colors','Pick accent colors for borders, tabs, spectrum and controls (saved in browser).',"
"'Color 1','Color 2','Theme name...','+ Save theme','Mobile Access & System','Open PartyLink on your phone or configure PS5 TV notifications.',"
"'Copy URL','Show native notifications on PS5 TV','Favorite friends only on TV','Notification sound','Language',"
"'Test notification','Export favorites','Import favorites','Stop PartyLink','PSN Profile','Loading profile...','⤢ Large',"
"'Test notification','PartyLink running on your PS5','Mute mic (M)','Deafen party (D)','URL copied','Auto (system)'],"
"fr:['Groupes, vocal, chat et amis PSN réels sans lier votre compte à la console',"
"'Micro','Audio','Vocal déconnecté','Vocal connecté','PSN Déconnecté','Arrêter','Social','Chats','Groupe','Inactif','Réglages',"
"'Groupes vocaux actifs','Actualiser','Rejoindre','Quitter','Chargement des groupes actifs...','Mes groupes (PSN)',"
"'Favoris en haut, vue épurée et dernier message.','Charger','Tout voir','+ Nouveau vide','Amis PSN',"
"'En ligne d\\'abord ; cliquez sur un ami pour voir son profil.','Rechercher...','En ligne uniquement','Ajouter un ami (onlineId)...','+ Ajouter',"
"'Conversations','Vos groupes et messages récents.','Messages PSN','Choisir un chat','Sélectionnez une conversation ou cliquez sur Chat',"
"'Écrire un message...','Envoyer','Salon de groupe','Rejoignez ou créez un groupe depuis Social pour parler et voir le partage d\\'écran.',"
"'🎙️ Connecter le vocal','🔇 Déconnecter','Inviter','Membres du groupe','Membres et volume individuel en temps réel.',"
"'Aucun groupe actif','Audio par membre','Partage d\\'écran','Inactif','Regardez l\\'écran partagé en grand ou en mini-fenêtre.',"
"'⛶ Grand écran','🗗 Mini-fenêtre','Arrêter le partage','Aucun écran partagé',"
"'Quand quelqu\\'un partage son écran, il apparaîtra ici.','Audio rapide','Contrôle rapide du micro et du chat.',"
"'Couper mon micro','Couper le groupe','Statistiques de session','Réinitialiser','Métriques locales en direct (sans charge sur la PS5).',"
"'Durée vocal','Ping moy. / Coupures','Audio et microphone','Gérez le routage vocal entre DualSense et casque.',"
"'En veille','Repos','Écho local','Tester','Pont PSN','Volume groupe','Tester le son','Mon micro','Couper micro',"
"'Profils :','🎮 Jeu','💬 Chat','🌙 Doux','Sortie vocale :','Manette / Casque','Fréquence','Trames / Pertes','Niveau micro',"
"'Compte PSN','Déconnecté','Configuration tous les ~2 mois. Renouvellement auto chaque heure.',"
"'1. Ouvrir PlayStation','2. Obtenir NPSSO','3. Collez le code npsso (64 car.)...','Connecter','Utilisateur PSN','Renouvellement','ID Appareil',"
"'Apparence et couleurs','Choisissez le dégradé des bordures, onglets, spectre et contrôles.',"
"'Couleur 1','Couleur 2','Nom du thème...','+ Enregistrer','Accès mobile et système','Ouvrez PartyLink sur mobile ou réglez les alertes TV PS5.',"
"'Copier l\\'URL','Afficher les notifications natives sur la TV PS5','Amis favoris uniquement sur TV','Son des notifications','Langue',"
"'Tester la notif','Exporter favoris','Importer favoris','Arrêter PartyLink','Profil PSN','Chargement...','⤢ Agrandir',"
"'Test de notification','PartyLink actif sur votre PS5','Couper micro (M)','Couper groupe (D)','URL copiée','Auto (système)'],"
"de:['Echte PSN-Partys, Sprache, Chat und Freunde ohne Kontoverknüpfung auf der Konsole',"
"'Mikro','Audio','Sprache getrennt','Sprache verbunden','PSN Getrennt','Stoppen','Sozial','Chats','Party','Inaktiv','Einstellungen',"
"'Aktive Sprach-Partys','Aktualisieren','Beitreten','Verlassen','Lade aktive Partys...','Meine Gruppen (PSN)',"
"'Favoriten oben, klare Ansicht und letzte Nachricht.','Laden','Alle zeigen','+ Neue leere','PSN-Freunde',"
"'Online zuerst; klicke auf einen Freund für sein Profil.','Freund suchen...','Nur online','Freund hinzufügen (onlineId)...','+ Hinzufügen',"
"'Unterhaltungen','Deine letzten Gruppen und Nachrichten.','PSN-Nachrichten','Chat wählen','Wähle einen Chat oder klicke auf Chat bei einem Freund',"
"'Nachricht schreiben...','Senden','Party-Raum','Tritt einer Party über Sozial bei, um zu sprechen und Bildschirme zu sehen.',"
"'🎙️ Sprache verbinden','🔇 Trennen','Einladen','Party-Mitglieder','Mitglieder und Einzellautstärke in Echtzeit.',"
"'Keine aktive Party','Audio pro Mitglied','Bildschirmfreigabe','Inaktiv','Sieh geteilte Bildschirme groß oder im Mini-Fenster.',"
"'⛶ Großbild','🗗 Mini-Fenster','Freigabe stoppen','Kein geteilter Bildschirm',"
"'Sobald jemand seinen Bildschirm teilt, erscheint er hier.','Schnell-Audio','Schnellzugriff auf Mikro und Chat-Lautstärke.',"
"'Mikro stumm','Party stumm','Sitzungsstatistik','Zurücksetzen','Lokale Live-Werte (keine Zusatzlast auf der PS5).',"
"'Sprachdauer','Ø Ping / Aussetzer','Audio & Mikrofon','Steuere das Audio-Routing zwischen DualSense und Headset.',"
"'Bereit','Ruhe','Lokales Echo','Testen','PSN-Brücke','Party-Lautstärke','Testton','Mein Mikro','Mikro stumm',"
"'Profile:','🎮 Spiel','💬 Chat','🌙 Sanft','Sprachausgabe:','Controller / Headset','Abtastrate','Frames / Verluste','Mikro-Pegel',"
"'PSN-Konto','Abgemeldet','Nur alle ~2 Monate einrichten. Erneuert sich stündlich automatisch.',"
"'1. PlayStation öffnen','2. NPSSO holen','3. npsso-Code hier einfügen (64 Zeichen)...','Verbinden','PSN-Nutzer','Auto-Erneuerung','Geräte-ID',"
"'Design & Akzentfarben','Wähle die Verlaufsfarben für Rahmen, Tabs, Spektrum und Regler.',"
"'Farbe 1','Farbe 2','Themenname...','+ Speichern','Mobilzugriff & System','Öffne PartyLink auf dem Handy oder konfiguriere TV-Hinweise.',"
"'URL kopieren','Native Benachrichtigungen auf PS5-TV anzeigen','Nur Favoriten auf TV','Benachrichtigungston','Sprache',"
"'Hinweis testen','Favoriten exportieren','Favoriten importieren','PartyLink stoppen','PSN-Profil','Lade Profil...','⤢ Groß',"
"'Test-Hinweis','PartyLink läuft auf deiner PS5','Mikro stumm (M)','Party stumm (D)','URL kopiert','Auto (System)'],"
"pt:['Grupos, voz, chat e amigos reais da PSN sem vincular sua conta ao console',"
"'Micro','Áudio','Voz desconectada','Voz conectada','PSN Desconectado','Parar','Social','Chats','Grupo','Inativo','Ajustes',"
"'Grupos de voz ativos','Atualizar','Entrar','Sair','Carregando grupos ativos...','Meus grupos (PSN)',"
"'Favoritos no topo, visual limpo e última mensagem.','Carregar','Ver todos','+ Novo vazio','Amigos PSN',"
"'Online primeiro; clique num amigo para ver o perfil.','Buscar amigo...','Só online','Adicionar amigo (onlineId)...','+ Adicionar',"
"'Conversas','Seus grupos e mensagens recentes.','Mensagens PSN','Selecionar chat','Selecione uma conversa ou clique em Chat num amigo',"
"'Escreva uma mensagem...','Enviar','Sala do grupo','Entre ou crie um grupo em Social para falar e ver tela compartilhada.',"
"'🎙️ Conectar voz','🔇 Desconectar','Convidar','Participantes no grupo','Membros na sala e volume individual em tempo real.',"
"'Sem grupo ativo','Áudio por participante','Tela compartilhada','Inativa','Assista em tela cheia ou mini-janela flutuante.',"
"'⛶ Tela grande','🗗 Mini-janela','Parar tela','Nenhuma tela compartilhada',"
"'Quando alguém compartilhar a tela no grupo ela aparecerá aqui.','Áudio rápido do grupo','Controle rápido do micro e do chat.',"
"'Silenciar meu micro','Não ouvir grupo','Estatísticas da sessão','Limpar','Métricas locais em tempo real (sem peso extra no PS5).',"
"'Tempo de voz','Ping médio / Cortes','Áudio e microfone','Controle como sua voz passa entre o DualSense e o headset.',"
"'Em espera','Repouso','Eco local','Testar','Ponte PSN','Volume grupo','Testar som','Meu micro','Silenciar micro',"
"'Perfis:','🎮 Jogo','💬 Chat','🌙 Suave','Saída de voz:','Controle / Headset','Amostragem','Frames / Cortes','Nível micro',"
"'Conta PSN','Sem sessão','Configure só uma vez a cada ~2 meses. Renova sozinho a cada hora.',"
"'1. Abrir PlayStation','2. Obter NPSSO','3. Cole o código npsso aqui (64 chars)...','Conectar','Usuário PSN','Auto-renovação','ID Dispositivo',"
"'Aparência e cores','Escolha as cores do degradê de bordas, abas, espectro e controles.',"
"'Cor 1','Cor 2','Nome do tema...','+ Salvar tema','Acesso móvel e sistema','Abra o PartyLink no celular ou configure avisos na TV do PS5.',"
"'Copiar URL','Mostrar notificações nativas na TV do PS5','Só amigos favoritos na TV','Som nas notificações','Idioma',"
"'Testar notificação','Exportar favoritos','Importar favoritos','Parar PartyLink','Perfil PSN','Carregando perfil...','⤢ Grande',"
"'Teste de notificação','PartyLink funcionando no seu PS5','Silenciar micro (M)','Não ouvir grupo (D)','URL copiada','Auto (sistema)'],"
"zh:['无需在主机绑定账号即可使用真实的 PSN 派对、语音、聊天与好友',"
"'麦克风','音频','语音已断开','语音已连接','PSN 未连接','停止','社交','聊天','派对','空闲','设置',"
"'活跃语音派对','刷新','加入','退出','正在加载活跃派对...','我的群组 (PSN)',"
"'收藏置顶，简洁视图与最新消息。','加载','查看全部','+ 新建空派对','PSN 好友',"
"'在线优先；点击好友查看个人资料。','搜索好友...','仅在线','添加好友 (onlineId)...','+ 添加',"
"'对话列表','最近的群组与消息。','PSN 消息','选择对话','选择一个对话或点击好友旁的聊天',"
"'输入消息...','发送','派对房间','在社交页加入或创建派对即可语音和查看屏幕共享。',"
"'🎙️ 连接语音','🔇 断开语音','邀请','派对成员','房间成员与实时独立音量。',"
"'无活跃派对','成员音量','屏幕共享','未开启','全屏或悬浮小窗观看好友的屏幕共享。',"
"'⛶ 全屏查看','🗗 小窗播放','停止共享','暂无屏幕共享',"
"'当有人在派对中共享屏幕时会显示在这里。','快捷音频','快速控制麦克风与聊天音量。',"
"'静音麦克风','屏蔽派对语音','会话统计','重置','本地实时指标（不增加 PS5 负担）。',"
"'语音时长','平均延迟 / 丢帧','音频与麦克风','控制语音在 DualSense 手柄与耳机间的路由。',"
"'待机','休眠','本地回声','测试','PSN 桥接','派对音量','测试提示音','我的麦克风','静音麦克风',"
"'预设：','🎮 游戏','💬 聊天','🌙 柔和','语音输出：','手柄 / 耳机','采样率','帧数 / 丢帧','麦克风电平',"
"'PSN 账号','未登录','每约 2 个月仅需配置一次，每小时自动续期。',"
"'1. 打开 PlayStation','2. 获取 NPSSO','3. 粘贴 64 位 npsso 代码...','连接','PSN 用户名','自动续期','设备 ID',"
"'外观与主题配色','选择边框、标签、频谱与控件的渐变色（保存在浏览器中）。',"
"'颜色 1','颜色 2','主题名称...','+ 保存主题','手机访问与系统','在手机打开 PartyLink 或设置 PS5 电视通知。',"
"'复制链接','在 PS5 电视上显示原生通知','仅收藏好友显示电视通知','通知提示音','语言',"
"'测试通知','导出收藏','导入收藏','停止 PartyLink','PSN 资料','正在加载资料...','⤢ 放大',"
"'测试通知','PartyLink 已在你的 PS5 上运行','静音麦克风 (M)','屏蔽语音 (D)','链接已复制','自动（系统）']"
"};"
"let curLang='es',I18N_MAP=new Map();"
"function buildLangMap(l){I18N_MAP=new Map();if(l==='es'||!I18N_D[l])return;const a=I18N_D[l];for(let i=0;i<I18N_K.length;i++){if(a[i])I18N_MAP.set(I18N_K[i],a[i]);}}"
"function tr(s){if(!s||curLang==='es')return s;const k=s.trim();return I18N_MAP.get(k)||s;}"
"function resolveLang(m){if(m&&m!=='auto'&&m!=='es'&&I18N_D[m])return m;if(m==='es')return 'es';"
"const nav=((navigator.language||'en').slice(0,2)).toLowerCase();return (nav==='es'||I18N_D[nav])?nav:'en';}"
"function applyI18n(){buildLangMap(curLang);document.documentElement.lang=curLang;"
"const w=document.createTreeWalker(document.body,NodeFilter.SHOW_TEXT);let n;"
"while((n=w.nextNode())){const raw=n._es!==undefined?n._es:n.nodeValue;if(n._es===undefined)n._es=raw;"
"const t=raw.trim();if(!t)continue;const mapped=(curLang==='es')?t:(I18N_MAP.get(t)||t);"
"const lead=raw.match(/^\\s*/)[0],trail=raw.match(/\\s*$/)[0];if(n.nodeValue!==lead+mapped+trail)n.nodeValue=lead+mapped+trail;}"
"document.querySelectorAll('[placeholder]').forEach(el=>{if(el.dataset._esPh===undefined)el.dataset._esPh=el.placeholder;el.placeholder=tr(el.dataset._esPh);});"
"document.querySelectorAll('[title]').forEach(el=>{if(el.dataset._esTl===undefined)el.dataset._esTl=el.title;el.title=tr(el.dataset._esTl);});}"
"function setLang(m){localStorage.setItem('psng_lang',m);curLang=resolveLang(m);const s=document.getElementById('langsel');if(s)s.value=m;applyI18n();}"
"setLang(localStorage.getItem('psng_lang')||'auto');"
"let _ambCtx=null,_ambSrc=null,_ambOn=false;"
"async function toggleAmb(){const a=document.getElementById('amba'),b=document.getElementById('qamb');"
"if(_ambOn){_ambOn=false;try{if(a)a.pause();}catch(e){}try{if(_ambSrc){_ambSrc.stop();_ambSrc=null;}}catch(e){}if(b)b.className='qbtn';localStorage.setItem('psng_amb','0');return;}"
"if(a){try{a.volume=0.35;await a.play();_ambOn=true;if(b)b.className='qbtn active';localStorage.setItem('psng_amb','1');return;}catch(err){toast('Audio HTML: '+(err&&err.message||err)+' -> usando WebAudio');}}"
"try{const AC=window.AudioContext||window.webkitAudioContext;if(!AC){toast('Sin soporte WebAudio');return;}if(!_ambCtx)_ambCtx=new AC();if(_ambCtx.state==='suspended')await _ambCtx.resume();"
"const r=await fetch('/ambient.mp3');const ab=await r.arrayBuffer();const buf=await _ambCtx.decodeAudioData(ab);"
"const src=_ambCtx.createBufferSource(),g=_ambCtx.createGain();src.buffer=buf;src.loop=true;g.gain.value=0.35;src.connect(g);g.connect(_ambCtx.destination);src.start(0);_ambSrc=src;_ambOn=true;"
"if(b)b.className='qbtn active';localStorage.setItem('psng_amb','1');}catch(err){toast('Error música: '+(err&&err.message||err));}}"
"if(localStorage.getItem('psng_amb')==='1'){const _ua=()=>{document.removeEventListener('pointerdown',_ua);if(!_ambOn)toggleAmb();};document.addEventListener('pointerdown',_ua,{once:true});}"
"const _THS=[['#ff00ae','#bbe000'],['#009dff','#000000'],['#131d4e','#000014'],['#22c55e','#06b6d4'],['#8cff00','#8cff00'],['#000000','#000000'],['#ff0000','#d10000'],['#ff00f7','#ff00ea']];"
"let _gpPrev=[],_gpTimer=null,_gpTh=1;"
"function pollGp(){const gps=navigator.getGamepads?navigator.getGamepads():[];let any=false;"
"for(let i=0;i<gps.length;i++){const g=gps[i];if(!g)continue;any=true;const pr=_gpPrev[i]||[];const cur=g.buttons.map(x=>!!x.pressed);"
"const hit=n=>cur[n]&&!pr[n];const tabs=['social','chats','grupo','ajustes'];let ti=tabs.indexOf(curTab);if(ti<0)ti=0;"
"if(hit(4))setTab(tabs[(ti+3)%4]);"
"if(hit(5))setTab(tabs[(ti+1)%4]);"
"if(hit(6)){_gpTh=(_gpTh+7)%8;setTheme(_THS[_gpTh][0],_THS[_gpTh][1]);}"
"if(hit(7)){_gpTh=(_gpTh+1)%8;setTheme(_THS[_gpTh][0],_THS[_gpTh][1]);}"
"if(hit(2))toggleMute();"
"if(hit(3))toggleDeaf();"
"_gpPrev[i]=cur;}_gpTimer=any?setTimeout(pollGp,90):null;}"
"window.addEventListener('gamepadconnected',()=>{if(!_gpTimer)pollGp();});"
"if(navigator.getGamepads&&navigator.getGamepads()[0])pollGp();"
"restartLive();"
"document.addEventListener('visibilitychange',()=>{if(document.hidden){clearTimeout(liveTimer);liveTimer=null;clearTimeout(socialTimer);socialTimer=null;}else{restartLive();scheduleSocial();}});"
"const $=id=>document.getElementById(id);"
"async function api(url,opt){if(opt&&opt.method==='POST'){const b=opt.body?JSON.parse(opt.body):{};return req(url,'POST',b);}return req(url,'GET');}"
"let _fxPrev=0;"
"function updFxLbls(){"
"const p=+$('fxp').value;$('fxpv').textContent=(p/100).toFixed(1)+' st';"
"$('fxrhv').textContent=$('fxrh').value+' Hz';"
"$('fxrmv').textContent=$('fxrm').value+'%';"
"$('fxradv').textContent=$('fxrad').value+'%';"
"$('fxemv').textContent=$('fxem').value+' ms';"
"$('fxexv').textContent=$('fxex').value+'%';"
"$('fxdrv').textContent=$('fxdr').value+'%';"
"}"
"async function loadFx(){"
"try{const d=await api('/api/fx/state');if(!d||!d.current)return;"
"const c=d.current;$('fxtag').textContent=c.enabled?(c.name||'Activo'):'Normal';"
"$('fxp').value=c.pitch||0;$('fxrh').value=c.robot_hz||0;$('fxrm').value=c.robot_mix||0;"
"$('fxrad').value=c.radio||0;$('fxem').value=c.echo_ms||120;$('fxex').value=c.echo_mix||0;$('fxdr').value=c.drive||0;"
"updFxLbls();"
"$('fxrn').checked=!!d.rnnoise;"
"$('fxgate').value=d.gate_db==null?-42:d.gate_db;$('fxprev').textContent=d.preview?'Dejar de escucharme':'Escuchar mi voz';"
"_fxPrev=d.preview?1:0;$('fxprev').classList.toggle('ok',!!_fxPrev);"
"$('sbv').value=d.sb_vol!=null?d.sb_vol:85;$('sbvv').textContent=$('sbv').value+'%';"
"$('sbm').checked=d.sb_monitor!==0;"
"$('fxpre').innerHTML=(d.presets||[]).map(pr=>{"
"const act=(c.name&&c.name.toLowerCase()===pr.name.toLowerCase()&&c.enabled===pr.enabled);"
"const del=pr.custom?\"<span onclick=\\\"event.stopPropagation();delFxProf('\"+esc(pr.name)+\"')\\\" style='margin-left:6px;opacity:.75'>×</span>\":'';"
"return \"<button class='sm \"+(act?'ok':'')+\"' onclick=\\\"applyFxPre('\"+esc(pr.name)+\"')\\\">\"+esc(pr.name)+del+\"</button>\";"
"}).join('');"
"$('sblist').innerHTML=(d.sounds||[]).map(s=>{"
"const del=s.custom?\"<span onclick=\\\"event.stopPropagation();delSb('\"+esc(s.id)+\"')\\\" style='margin-left:6px;opacity:.75'>×</span>\":'';"
"return \"<button class='sm' onclick=\\\"playSb('\"+esc(s.id)+\"')\\\">🔊 \"+esc(s.label)+del+\"</button>\";"
"}).join('')||\"<span class='hint'>Sin sonidos cargados</span>\";"
"}catch(e){}}"
"let _fxTmr=null;"
"function sendFx(){updFxLbls();clearTimeout(_fxTmr);_fxTmr=setTimeout(async()=>{"
"const p={enabled:1,name:'Personalizado',pitch:+$('fxp').value,robot_hz:+$('fxrh').value,robot_mix:+$('fxrm').value,"
"radio:+$('fxrad').value,echo_ms:+$('fxem').value,echo_mix:+$('fxex').value,drive:+$('fxdr').value};"
"if(!p.pitch&&!p.robot_mix&&!p.radio&&!p.echo_mix&&!p.drive){p.enabled=0;p.name='Normal';}"
"await api('/api/fx/params',{method:'POST',body:JSON.stringify(p)});$('fxtag').textContent=p.name;"
"},90);}"
"async function applyFxPre(n){await api('/api/fx/params',{method:'POST',body:JSON.stringify({preset:n})});loadFx();}"
"async function saveFxProf(){const n=($('fxname').value||'').trim();if(!n)return;"
"const p={name:n,enabled:1,pitch:+$('fxp').value,robot_hz:+$('fxrh').value,robot_mix:+$('fxrm').value,"
"radio:+$('fxrad').value,echo_ms:+$('fxem').value,echo_mix:+$('fxex').value,drive:+$('fxdr').value};"
"await api('/api/fx/profile/save',{method:'POST',body:JSON.stringify(p)});$('fxname').value='';loadFx();}"
"async function delFxProf(n){await api('/api/fx/profile/delete',{method:'POST',body:JSON.stringify({name:n})});loadFx();}"
"async function setFxRN(v){try{await api('/api/fx/params',{method:'POST',body:JSON.stringify({rnnoise:v?1:0})});}finally{loadFx();}}"
"async function setFxGate(v){await api('/api/fx/params',{method:'POST',body:JSON.stringify({gate_db:Number(v)})});loadFx();}"
"async function toggleFxPrev(){_fxPrev=_fxPrev?0:1;"
"await api('/api/fx/params',{method:'POST',body:JSON.stringify({preview:_fxPrev})});loadFx();}"
"async function playSb(id){await api('/api/fx/sound/play',{method:'POST',body:JSON.stringify({id})});}"
"async function stopSb(){await api('/api/fx/sound/stop',{method:'POST',body:'{}'});}"
"async function saveSbCfg(){$('sbvv').textContent=$('sbv').value+'%';"
"await api('/api/fx/params',{method:'POST',body:JSON.stringify({sb_vol:+$('sbv').value,sb_monitor:$('sbm').checked?1:0})});}"
"async function delSb(id){await api('/api/fx/sound/delete',{method:'POST',body:JSON.stringify({id})});loadFx();}"
"async function uploadSb(){const f=$('sbfile').files&&$('sbfile').files[0];if(!f){$('sbmsg').textContent='Elige un .wav';return;}"
"$('sbmsg').textContent='Subiendo...';try{const buf=await f.arrayBuffer();"
"const nm=f.name.replace(/\\.wav$/i,'');"
"const r=await fetch('/api/fx/sound/upload?name='+encodeURIComponent(nm),{method:'POST',body:buf});"
"const j=await r.json();$('sbmsg').textContent=j.ok?'Sonido añadido':'Error: '+(j.error||'WAV inválido');"
"$('sbfile').value='';loadFx();}catch(e){$('sbmsg').textContent='Error de red';}}"
"setTimeout(loadFx,600);"
"</script></body></html>";

#endif
static int yt_id_valid(const char *id) {
    if (!id || strlen(id) != 11) return 0;
    for (int i = 0; i < 11; ++i) {
        unsigned char c = (unsigned char)id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
              (c >= 'a' && c <= 'z') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

static int find_json_str_val(const char *json, const char *key, char *out, size_t cap);

static int yt_get_info(const char *id, char *title_out, size_t title_cap, char *author_out, size_t author_cap) {
    typedef struct { char id[12]; char title[160]; char author[80]; } yt_cache_t;
    static yt_cache_t cache[16];
    static int next_slot = 0;
    static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lk);
    for (int i = 0; i < 16; ++i) {
        if (cache[i].id[0] && strcmp(cache[i].id, id) == 0) {
            snprintf(title_out, title_cap, "%s", cache[i].title);
            snprintf(author_out, author_cap, "%s", cache[i].author);
            pthread_mutex_unlock(&lk);
            return 0;
        }
    }
    pthread_mutex_unlock(&lk);
    char url[192];
    snprintf(url, sizeof(url), "https://www.youtube.com/oembed?url=https://www.youtube.com/watch?v=%s&format=json", id);
    psn_http_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int rc = psn_http_request("GET", url, "User-Agent: Mozilla/5.0\r\n", NULL, 0, &resp);
    if (rc != 0 || resp.status_code != 200 || !resp.body || resp.body_len == 0) {
        psn_http_free_response(&resp);
        return -1;
    }
    char t[160] = "", a[80] = "";
    (void)find_json_str_val(resp.body, "title", t, sizeof(t));
    (void)find_json_str_val(resp.body, "author_name", a, sizeof(a));
    psn_http_free_response(&resp);
    if (!t[0]) return -1;
    pthread_mutex_lock(&lk);
    yt_cache_t *slot = &cache[next_slot & 15];
    next_slot = (next_slot + 1) & 15;
    snprintf(slot->id, sizeof(slot->id), "%s", id);
    snprintf(slot->title, sizeof(slot->title), "%s", t);
    snprintf(slot->author, sizeof(slot->author), "%s", a);
    pthread_mutex_unlock(&lk);
    snprintf(title_out, title_cap, "%s", t);
    snprintf(author_out, author_cap, "%s", a);
    return 0;
}

static int find_json_int_val(const char *json, const char *key, int *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return 0;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return 0;
    *out = (int)v;
    return 1;
}

static int find_json_str_val(const char *json, const char *key, char *out, size_t cap) {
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
        if (*p == '\\' && p[1] != '\0') p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return 1;
}

static void send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, buf + sent, len - sent, 0);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        sent += (size_t)w;
    }
}

static void send_response_ext(int fd, const char *status, const char *ctype, const char *body, size_t blen, const char *cache_ctrl) {
    char hdr[320];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n"
                        "Cache-Control: %s\r\n\r\n",
                        status, ctype, blen, cache_ctrl ? cache_ctrl : "no-store");
    if (hlen > 0 && (size_t)hlen + blen <= 4096u) {
        char pkt[4096];
        memcpy(pkt, hdr, (size_t)hlen);
        if (blen > 0) memcpy(pkt + hlen, body, blen);
        send_all(fd, pkt, (size_t)hlen + blen);
    } else {
        if (hlen > 0) send_all(fd, hdr, (size_t)hlen);
        if (blen > 0) send_all(fd, body, blen);
    }
}

static void send_response(int fd, const char *status, const char *ctype, const char *body, size_t blen) {
    send_response_ext(fd, status, ctype, body, blen, "no-store");
}

static void json_escape(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0' && j + 2 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 3 >= cap) break;
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c == '\n') {
            if (j + 3 >= cap) break;
            dst[j++] = '\\'; dst[j++] = 'n';
        } else if (c == '\r') {
            if (j + 3 >= cap) break;
            dst[j++] = '\\'; dst[j++] = 'r';
        } else if (c == '\t') {
            if (j + 3 >= cap) break;
            dst[j++] = '\\'; dst[j++] = 't';
        } else if (c < 0x20) {
            dst[j++] = ' ';
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void send_psn_err(int fd, const char *fallback) {
    psn_status_t st;
    psn_api_get_status(&st);
    char emsg[256];
    char json[384];
    const char *msg = st.last_error[0] ? st.last_error : fallback;
    json_escape(msg, emsg, sizeof(emsg));
    int n = snprintf(json, sizeof(json), "{\"ok\":false,\"error\":\"%s\"}", emsg);
    send_response(fd, "502 Bad Gateway", "application/json", json, (size_t)n);
}

typedef struct {
    char sid[96];
    int do_join;
} voice_async_arg_t;

static volatile int g_voice_async_busy = 0;

static void *voice_connect_async_thread(void *arg) {
    voice_async_arg_t *a = (voice_async_arg_t *)arg;
    if (a) {
        int ok = 1;
        if (a->do_join) {
            if (psn_api_join_party(a->sid) != 0) ok = 0;
        }
        if (ok) (void)psn_api_voice_connect(a->sid);
        free(a);
    }
    g_voice_async_busy = 0;
    return NULL;
}

static void *party_leave_async_thread(void *arg) {
    char *sid = (char *)arg;
    psn_api_voice_disconnect();
    if (sid && sid[0]) {
        (void)psn_api_leave_party(sid);
    }
    free(sid);
    return NULL;
}

static void handle_client(int cfd) {
    int one = 1;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct timeval stv;
    stv.tv_sec = 3;
    stv.tv_usec = 0;
    (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));

    char req[8192];
    size_t total = 0;
    char *hdr_end = NULL;
    int content_len = 0;
    int raw_content_len = 0;

    while (total < sizeof(req) - 1) {
        ssize_t r = recv(cfd, req + total, sizeof(req) - 1 - total, 0);
        if (r <= 0) break;
        total += (size_t)r;
        req[total] = '\0';
        if (!hdr_end) {
            hdr_end = strstr(req, "\r\n\r\n");
            if (hdr_end) {
                const char *cl = strstr(req, "Content-Length:");
                if (!cl) cl = strstr(req, "content-length:");
                if (cl && cl < hdr_end) {
                    raw_content_len = atoi(cl + 15);
                    content_len = raw_content_len;
                    if (content_len < 0) content_len = 0;
                    if (content_len > 6144) content_len = 6144;
                }
            }
        }
        if (hdr_end) {
            size_t body_have = total - (size_t)((hdr_end + 4) - req);
            if ((int)body_have >= content_len) break;
        }
    }

    if (total == 0) {
        close(cfd);
        return;
    }

    char method[16] = {0};
    char path[512] = {0};
    if (sscanf(req, "%15s %511s", method, path) != 2) {
        static const char bad[] = "{\"ok\":false}";
        send_response(cfd, "400 Bad Request", "application/json", bad, sizeof(bad) - 1);
        close(cfd);
        return;
    }

    const char *body = hdr_end ? (hdr_end + 4) : "";

    int is_slow = (strncmp(path, "/api/psn/", 9) == 0 &&
                   strcmp(path, "/api/psn/status") != 0 &&
                   strcmp(path, "/api/psn/favorites") != 0 &&
                   strncmp(path, "/api/psn/voice/", 15) != 0 &&
                   strncmp(path, "/api/psn/share/video", 20) != 0 &&
                   strncmp(path, "/api/psn/media?", 15) != 0 &&
                   strncmp(path, "/api/psn/avatar/", 16) != 0 &&
                   strncmp(path, "/api/psn/clip/", 14) != 0 &&
                   strncmp(path, "/api/psn/clip_stream/", 21) != 0);
    if (is_slow) {
        if (__sync_fetch_and_add(&g_slow_inflight, 1) >= 2) {
            __sync_sub_and_fetch(&g_slow_inflight, 1);
            static const char busyj[] = "{\"ok\":false,\"error\":\"Servidor ocupado\"}";
            send_response(cfd, "429 Too Many Requests", "application/json", busyj, sizeof(busyj) - 1);
            close(cfd);
            return;
        }
    }

#ifdef PLNK_EMBEDDED
    if (0) {
#else
    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
        send_response(cfd, "200 OK", "text/html; charset=utf-8", INDEX_HTML, sizeof(INDEX_HTML) - 1);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/bg.jpg") == 0) {
        send_response_ext(cfd, "200 OK", "image/jpeg", (const char *)PSN_BG_JPG, PSN_BG_JPG_LEN, "public, max-age=86400");
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/icon.png") == 0) {
        send_response_ext(cfd, "200 OK", "image/png", (const char *)PSN_ICON_PNG, PSN_ICON_PNG_LEN, "public, max-age=86400");
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/ambient.mp3") == 0) {
        send_response_ext(cfd, "200 OK", "audio/mpeg", (const char *)PSN_AMBIENT_MP3, PSN_AMBIENT_MP3_LEN, "public, max-age=86400");
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/manifest.json") == 0) {
        static const char man[] =
            "{\"name\":\"PartyLink\",\"short_name\":\"PartyLink\","
            "\"start_url\":\"/\",\"display\":\"standalone\","
            "\"background_color\":\"#050814\",\"theme_color\":\"#38bdf8\","
            "\"icons\":[{\"src\":\"/icon.png\",\"sizes\":\"512x512\",\"type\":\"image/png\"}]}";
        send_response_ext(cfd, "200 OK", "application/manifest+json", man, sizeof(man) - 1, "public, max-age=86400");
#endif
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/live", 9) == 0) {
        int want_bands = (strstr(path, "bands=1") != NULL);
        ps5_audio_stats_t st;
        uint8_t bands[16];
        ps5_audio_get_stats_and_bands(&st, bands, want_bands);
        psn_status_t p;
        psn_api_get_status(&p);
        int active = 0;
        char vsid[96] = "";
        psn_api_voice_status(&active, vsid, sizeof(vsid));
        psn_webrtc_stats_t w;
        psn_webrtc_get_stats(&w);
        if (strstr(path, "fg=1") != NULL) {
            pthread_mutex_lock(&g_notif_lock);
            g_ui_fg_ms = web_now_ms();
            g_ui_app_seen_ms = g_ui_fg_ms;
            pthread_mutex_unlock(&g_notif_lock);
        } else if (strstr(path, "fg=0") != NULL) {
            pthread_mutex_lock(&g_notif_lock);
            g_ui_fg_ms = 0;
            g_ui_app_seen_ms = web_now_ms();
            pthread_mutex_unlock(&g_notif_lock);
        }
        psn_share_stats_t sh;
        psn_share_get_stats(&sh);
        char e_oid[128], e_aid[64], e_perr[256], e_werr[256], e_layer[64], e_sherr[256];
        json_escape(p.online_id, e_oid, sizeof(e_oid));
        json_escape(p.account_id, e_aid, sizeof(e_aid));
        json_escape(p.last_error, e_perr, sizeof(e_perr));
        json_escape(w.last_error, e_werr, sizeof(e_werr));
        json_escape(sh.layer, e_layer, sizeof(e_layer));
        json_escape(sh.last_error, e_sherr, sizeof(e_sherr));
        char json[6144];
        size_t pos = 0;
        pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                                "{\"audio\":{\"mode\":%d,\"fx_preview\":%d,\"rnnoise\":%d,\"gate_db\":%d,\"out_port_type\":%d,\"volume_pct\":%d,\"muted\":%d,\"deafened\":%d,"
                                "\"in_rate\":%u,\"frames_ok\":%llu,\"underruns\":%llu,"
                                "\"mic_peak\":%d,\"mic_rms_db\":%.1f,\"hw_muted\":%d,\"bands\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]},"
                                "\"psn\":{\"logged_in\":%d,\"has_refresh\":%d,\"online_id\":\"%s\",\"account_id\":\"%s\","
                                "\"duid_prefix\":\"%s\",\"duid_len\":%zu,\"expires_in_sec\":%lld,\"last_error\":\"%s\"},"
                                "\"voice\":{\"active\":%d,\"state\":%d,\"mic_gain_pct\":%d,"
                                "\"tx_packets\":%llu,\"rx_packets\":%llu,"
                                "\"tx_errors\":%llu,\"rx_rtp\":%llu,\"rx_decoded\":%llu,\"can_send\":%d,\"can_receive\":%d,\"dcep_state\":%d,"
                                "\"rx_udp\":%llu,\"rx_stun\":%llu,\"rx_rtcp\":%llu,\"rx_srtp_err\":%llu,\"rx_opus_err\":%llu,"
                                "\"last_rx_b0\":%u,\"last_rx_pt\":%u,\"last_rx_len\":%u,"
                                "\"remote\":\"%s:%u\",\"last_error\":\"%s\",\"peers\":[",
                                st.mode, psn_voice_fx_get_preview(), psn_voice_fx_get_rnnoise(), psn_voice_fx_get_gate(), st.out_port_type, st.volume_pct, st.muted, st.deafened,
                                st.in_rate, (unsigned long long)st.out_frames, (unsigned long long)st.underruns,
                                st.mic_peak, (double)st.mic_rms_db, st.hw_muted,
                                bands[0], bands[1], bands[2], bands[3], bands[4], bands[5], bands[6], bands[7],
                                bands[8], bands[9], bands[10], bands[11], bands[12], bands[13], bands[14], bands[15],
                                p.logged_in, p.has_refresh, e_oid, e_aid,
                                p.duid_prefix, p.duid_len, (long long)p.expires_in_sec, e_perr,
                                active, w.state, w.mic_gain_pct,
                                (unsigned long long)w.tx_packets, (unsigned long long)w.rx_packets,
                                (unsigned long long)w.tx_errors, (unsigned long long)w.rx_rtp,
                                (unsigned long long)w.rx_decoded, w.can_send, w.can_receive, w.dcep_state,
                                (unsigned long long)w.rx_udp, (unsigned long long)w.rx_stun,
                                (unsigned long long)w.rx_rtcp, (unsigned long long)w.rx_srtp_err,
                                (unsigned long long)w.rx_opus_err,
                                (unsigned)w.last_rx_b0, (unsigned)w.last_rx_pt, (unsigned)w.last_rx_len,
                                w.remote_ip, (unsigned)w.remote_port, e_werr);
        for (int i = 0; i < w.peer_count && pos + 128 < sizeof(json); ++i) {
            pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                                    "%s{\"ssrc\":%u,\"vol_pct\":%d,\"muted\":%d,\"speaking\":%d}",
                                    (i > 0) ? "," : "", w.peers[i].ssrc, w.peers[i].vol_pct,
                                    w.peers[i].muted, w.peers[i].speaking);
        }
        pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                                "]},\"share\":{\"state\":%d,\"video_bytes\":%llu,\"layer\":\"%s\",\"last_error\":\"%s\"},\"notifs\":[",
                                sh.state, (unsigned long long)sh.video_bytes, e_layer, e_sherr);
        pthread_mutex_lock(&g_notif_lock);
        uint32_t seq = g_ui_notif_seq;
        uint32_t start_id = (seq > 4u) ? (seq - 3u) : 1u;
        int nc = 0;
        for (uint32_t nid = start_id; nid <= seq && pos + 360 < sizeof(json); ++nid) {
            const ui_notif_item_t *it = &g_ui_notifs[nid & 7u];
            if (it->id != nid || !it->msg[0]) continue;
            char em[220], ea[48], et[140];
            json_escape(it->msg, em, sizeof(em));
            json_escape(it->action, ea, sizeof(ea));
            json_escape(it->target, et, sizeof(et));
            pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                                    "%s{\"id\":%u,\"kind\":%d,\"msg\":\"%s\",\"action\":\"%s\",\"target\":\"%s\"}",
                                    nc++ ? "," : "", it->id, it->kind, em, ea, et);
        }
        pthread_mutex_unlock(&g_notif_lock);
        pos += (size_t)snprintf(json + pos, sizeof(json) - pos, "]}");
        send_response(cfd, "200 OK", "application/json", json, pos);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/log") == 0) {
        char *lbuf = (char *)malloc(26000u);
        if (lbuf) {
            ps5_audio_stats_t ast;
            psn_status_t pst;
            psn_webrtc_stats_t wst;
            ps5_audio_get_stats(&ast);
            psn_api_get_status(&pst);
            psn_webrtc_get_stats(&wst);
            int h = snprintf(lbuf, 1024u,
                             "=== PartyLink Live Log ===\n"
                             "psn: logged_in=%d user=%s err='%s'\n"
                             "voice: state=%d tx=%llu rx=%llu rx_rtp=%llu rx_dec=%llu stun=%llu rtcp=%llu tx_err=%llu srtp_err=%llu dcep=%d send=%d recv=%d err='%s'\n"
                             "audio: mode=%d rate=%u frames=%llu underruns=%llu trims=%llu peak=%d rms=%.1fdB\n"
                             "--- recent ---\n",
                             pst.logged_in, pst.online_id, pst.last_error,
                             wst.state, (unsigned long long)wst.tx_packets, (unsigned long long)wst.rx_packets,
                             (unsigned long long)wst.rx_rtp, (unsigned long long)wst.rx_decoded,
                             (unsigned long long)wst.rx_stun, (unsigned long long)wst.rx_rtcp,
                             (unsigned long long)wst.tx_errors, (unsigned long long)wst.rx_srtp_err,
                             wst.dcep_state, wst.can_send, wst.can_receive, wst.last_error,
                             ast.mode, ast.in_rate, (unsigned long long)ast.out_frames,
                             (unsigned long long)ast.underruns, (unsigned long long)ast.trims,
                             ast.mic_peak, (double)ast.mic_rms_db);
            if (h < 0) h = 0;
#ifndef PLNK_EMBEDDED
            size_t rlen = net_log_copy_recent(lbuf + h, 26000u - (size_t)h);
#else
            size_t rlen = 0;
#endif
            send_response(cfd, "200 OK", "text/plain; charset=utf-8", lbuf, (size_t)h + rlen);
            free(lbuf);
        } else {
            send_response(cfd, "500 Internal Server Error", "text/plain", "oom", 3);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/client_log") == 0) {
        char msg[256] = "";
        (void)find_json_str_val(body, "msg", msg, sizeof(msg));
        if (msg[0]) net_log_printf("[ui] %s", msg);
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        ps5_audio_stats_t st;
        psn_config_t cfg;
        ps5_audio_get_stats(&st);
        psn_config_snapshot(&cfg);
        char json[512];
        int n = snprintf(json, sizeof(json),
                         "{\"ok\":true,\"mode\":%d,\"volume_pct\":%d,\"muted\":%d,\"deafened\":%d,"
                         "\"npsso_set\":%d,\"duid_prefix\":\"%.8s\","
                         "\"out_handle\":%d,\"out_port_type\":%d,\"in_handle\":%d,\"in_rate\":%u,"
                         "\"frames_ok\":%llu,\"underruns\":%llu,\"trims\":%llu,"
                         "\"mic_peak\":%d,\"mic_rms_db\":%.1f,\"hw_muted\":%d,\"ring_queued_ms\":%u}",
                         st.mode, st.volume_pct, st.muted, st.deafened,
                         cfg.npsso[0] != '\0' ? 1 : 0, cfg.duid,
                         st.out_handle, st.out_port_type, st.in_handle, st.in_rate,
                         (unsigned long long)st.out_frames,
                         (unsigned long long)st.underruns,
                         (unsigned long long)st.trims,
                         st.mic_peak, (double)st.mic_rms_db, st.hw_muted, st.ring_queued_ms);
        send_response(cfd, "200 OK", "application/json", json, (size_t)n);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/status") == 0) {
        psn_status_t p;
        psn_api_get_status(&p);
        char json[512];
        int n = snprintf(json, sizeof(json),
                         "{\"ok\":true,\"logged_in\":%d,\"has_npsso\":%d,\"has_refresh\":%d,"
                         "\"account_id\":\"%s\",\"online_id\":\"%s\","
                         "\"duid_prefix\":\"%s\",\"duid_len\":%zu,"
                         "\"expires_in_sec\":%lld,\"last_error\":\"%s\"}",
                         p.logged_in, p.has_npsso, p.has_refresh,
                         p.account_id, p.online_id,
                         p.duid_prefix, p.duid_len,
                         (long long)p.expires_in_sec, p.last_error);
        send_response(cfd, "200 OK", "application/json", json, (size_t)n);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/login") == 0) {
        char npsso[256] = "";
        (void)find_json_str_val(body, "npsso", npsso, sizeof(npsso));
        int login_rc=psn_api_login_npsso(npsso[0] ? npsso : NULL);
#ifdef PLNK_EMBEDDED
        extern void plnk_event(const char *,int);
        plnk_event("manual_login",login_rc);
#endif
        if (!login_rc) {
            psn_status_t p;
            psn_api_get_status(&p);
            char json[256];
            int n = snprintf(json, sizeof(json),
                             "{\"ok\":true,\"account_id\":\"%s\",\"online_id\":\"%s\"}",
                             p.account_id, p.online_id);
            send_response(cfd, "200 OK", "application/json", json, (size_t)n);
        } else {
            send_psn_err(cfd, "Login PSN fallido");
        }
    } else if (strcmp(method, "GET") == 0 && (strcmp(path, "/api/psn/friends") == 0 || strcmp(path, "/api/psn/friends?cached=1") == 0)) {
        char *fjson = NULL;
        size_t flen = 0;
        int rc = (strstr(path, "cached=1") != NULL) ? psn_api_get_friends_cached_json(&fjson, &flen)
                                                    : psn_api_get_friends_json(&fjson, &flen);
        if (rc == 0 && fjson) {
            send_response(cfd, "200 OK", "application/json", fjson, flen);
            free(fjson);
        } else {
            send_psn_err(cfd, "Error obteniendo amigos");
        }
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/friends/requests") == 0) {
        char *rjson = NULL;
        size_t rlen = 0;
        if (psn_api_get_friend_requests_json(&rjson, &rlen) == 0 && rjson) {
            send_response(cfd, "200 OK", "application/json", rjson, rlen);
            free(rjson);
        } else {
            send_psn_err(cfd, "Error obteniendo solicitudes");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/friends/requests/accept") == 0) {
        char aid[64] = "";
        (void)find_json_str_val(body, "accountId", aid, sizeof(aid));
        if (psn_api_accept_friend_request(aid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error aceptando solicitud");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/friends/requests/decline") == 0) {
        char aid[64] = "";
        (void)find_json_str_val(body, "accountId", aid, sizeof(aid));
        if (psn_api_decline_friend_request(aid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error rechazando solicitud");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/friends/add") == 0) {
        char id[64] = "";
        (void)find_json_str_val(body, "id", id, sizeof(id));
        if (psn_api_send_friend_request(id) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error enviando solicitud");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/friends/remove") == 0) {
        char aid[64] = "";
        (void)find_json_str_val(body, "accountId", aid, sizeof(aid));
        if (psn_api_remove_friend(aid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error eliminando amigo");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/friends/block") == 0) {
        char aid[64] = "";
        (void)find_json_str_val(body, "accountId", aid, sizeof(aid));
        if (psn_api_block_user(aid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error bloqueando usuario");
        }
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/psn/profile?", 17) == 0) {
        char aid[64] = "";
        const char *a = strstr(path, "accountId=");
        if (a) { a += 10; size_t i = 0; while (a[i] && a[i] != '&' && i + 1 < sizeof(aid)) { aid[i] = a[i]; i++; } aid[i] = '\0'; }
        char *pjson = NULL;
        size_t plen = 0;
        if (psn_api_get_profile_json(aid, &pjson, &plen) == 0 && pjson) {
            send_response(cfd, "200 OK", "application/json", pjson, plen);
            free(pjson);
        } else {
            send_psn_err(cfd, "Error obteniendo perfil");
        }
    } else if (strcmp(method, "GET") == 0 && (strcmp(path, "/api/psn/groups") == 0 || strcmp(path, "/api/psn/groups?cached=1") == 0)) {
        char *gjson = NULL;
        size_t glen = 0;
        int rc = (strstr(path, "cached=1") != NULL) ? psn_api_get_groups_cached_json(&gjson, &glen)
                                                    : psn_api_get_groups_json(&gjson, &glen);
        if (rc == 0 && gjson) {
            send_response(cfd, "200 OK", "application/json", gjson, glen);
            free(gjson);
        } else {
            send_psn_err(cfd, "Error obteniendo grupos guardados");
        }
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/favorites") == 0) {
        char fbuf[8192];
        int fn = psn_favorites_get_json(fbuf, sizeof(fbuf));
        if (fn > 0) {
            send_response(cfd, "200 OK", "application/json", fbuf, (size_t)fn);
        } else {
            static const char emp[] = "{\"friends\":[],\"groups\":[]}";
            send_response(cfd, "200 OK", "application/json", emp, sizeof(emp) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/favorites") == 0) {
        (void)psn_favorites_save_json(body, strlen(body));
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "GET") == 0 && (strcmp(path, "/api/psn/parties") == 0 || strncmp(path,"/api/psn/parties?groupId=",25)==0)) {
        char *pjson = NULL;
        size_t plen = 0;
        const char *group_id = strchr(path, '=');
        if (psn_api_get_parties_for_group_json(group_id ? group_id + 1 : NULL, &pjson, &plen) == 0 && pjson) {
            send_response(cfd, "200 OK", "application/json", pjson, plen);
            free(pjson);
        } else {
            send_psn_err(cfd, "Error obteniendo grupos");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/ps5/notify") == 0) {
        char txt[256] = "";
        (void)find_json_str_val(body, "text", txt, sizeof(txt));
        int nrc = ps5_send_tv_notify(txt);
        char njson[64];
        int nn = snprintf(njson, sizeof(njson), "{\"ok\":%s,\"rc\":%d}", (nrc == 0) ? "true" : "false", nrc);
        send_response(cfd, "200 OK", "application/json", njson, (size_t)nn);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/parties/create") == 0) {
        char inv[64] = "", gid[96] = "", gname[96] = "", sid[96] = "";
        (void)find_json_str_val(body, "invitee_account_id", inv, sizeof(inv));
        (void)find_json_str_val(body, "groupId", gid, sizeof(gid));
        (void)find_json_str_val(body, "groupName", gname, sizeof(gname));
        int rc = gid[0] ? psn_api_create_party_group_named(gid, gname[0] ? gname : NULL, sid, sizeof(sid))
                        : psn_api_create_party(inv[0] ? inv : NULL, sid, sizeof(sid));
        if (rc == 0) {
            char json[160];
            int n = snprintf(json, sizeof(json), "{\"ok\":true,\"sessionId\":\"%s\"}", sid);
            send_response(cfd, "200 OK", "application/json", json, (size_t)n);
        } else {
            send_psn_err(cfd, "Error creando grupo");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/parties/join") == 0) {
        char sid[96] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        if (psn_api_join_party(sid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error uniendose al grupo");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/parties/leave_async") == 0) {
        char sid[96] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        psn_api_mark_leaving(sid);
        char *sid_copy = sid[0] ? strdup(sid) : NULL;
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
        if (pthread_create(&tid, &attr, party_leave_async_thread, sid_copy) == 0) {
            pthread_detach(tid);
        } else {
            free(sid_copy);
        }
        pthread_attr_destroy(&attr);
        static const char okj[] = "{\"ok\":true,\"async\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/parties/leave") == 0) {
        char sid[96] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        if (psn_api_leave_party(sid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error saliendo del grupo");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/parties/invite") == 0) {
        char sid[96] = "", acc[64] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        (void)find_json_str_val(body, "accountId", acc, sizeof(acc));
        if (psn_api_invite_party(sid, acc) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error enviando invitacion");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/voice/connect_async") == 0) {
        char sid[96] = "";
        int do_join = 0;
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        (void)find_json_int_val(body, "join", &do_join);
        if (!sid[0]) {
            send_psn_err(cfd, "sessionId requerido");
        } else if (__sync_lock_test_and_set(&g_voice_async_busy, 1) != 0) {
            static const char bus[] = "{\"ok\":true,\"async\":true,\"busy\":true}";
            send_response(cfd, "200 OK", "application/json", bus, sizeof(bus) - 1);
        } else {
            voice_async_arg_t *a = (voice_async_arg_t *)calloc(1, sizeof(*a));
            if (a) {
                snprintf(a->sid, sizeof(a->sid), "%s", sid);
                a->do_join = do_join ? 1 : 0;
                pthread_t tid;
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
                if (pthread_create(&tid, &attr, voice_connect_async_thread, a) == 0) {
                    pthread_detach(tid);
                    pthread_attr_destroy(&attr);
                    static const char okj[] = "{\"ok\":true,\"async\":true}";
                    send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
                } else {
                    pthread_attr_destroy(&attr);
                    free(a);
                    g_voice_async_busy = 0;
                    send_psn_err(cfd, "No se pudo lanzar hilo de voz");
                }
            } else {
                g_voice_async_busy = 0;
                send_psn_err(cfd, "Sin memoria");
            }
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/voice/connect") == 0) {
        char sid[96] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        if (psn_api_voice_connect(sid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error conectando voz WebRTC");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/voice/disconnect") == 0) {
        psn_api_voice_disconnect();
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/psn/avatar/",16)) {
        const char *id=path+16;
        uint8_t *data=NULL; size_t len=0;
        if(*id && strlen(id)<=20 && strspn(id,"0123456789")==strlen(id) && !psn_api_avatar(id,&data,&len)) {
            send_response(cfd,"200 OK",data[0]==0xff?"image/jpeg":"image/png",(char*)data,len);
            free(data);
        } else send_response(cfd,"404 Not Found","text/plain","",0);
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/psn/sticker?url=",21)) {
        char surl[512]="";
        const char *q=path+21;
        size_t o=0;
        while(*q && *q!='&' && o+1<sizeof(surl)) {
            if(*q=='%' && q[1] && q[2]) {
                char hex[3]={q[1],q[2],0};
                surl[o++]=(char)strtol(hex,NULL,16);
                q+=3;
            } else {
                surl[o++]=*q++;
            }
        }
        surl[o]='\0';
        uint8_t *data=NULL; size_t len=0;
        if(surl[0] && !psn_api_sticker_image(surl,&data,&len) && data && len>0) {
            send_response(cfd,"200 OK",data[0]==0xff?"image/jpeg":"image/png",(char*)data,len);
            free(data);
        } else send_response(cfd,"404 Not Found","text/plain","",0);
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/yt/thumb/",14)) {
        const char *yid = path + 14;
        if (yt_id_valid(yid)) {
            char url[96];
            snprintf(url, sizeof(url), "https://i.ytimg.com/vi/%s/mqdefault.jpg", yid);
            psn_http_response_t resp;
            memset(&resp, 0, sizeof(resp));
            if (psn_http_request("GET", url, "User-Agent: Mozilla/5.0\r\n", NULL, 0, &resp) == 0 &&
                resp.status_code == 200 && resp.body && resp.body_len > 100) {
                send_response_ext(cfd, "200 OK", "image/jpeg", resp.body, resp.body_len, "private, max-age=3600");
                psn_http_free_response(&resp);
            } else {
                psn_http_free_response(&resp);
                send_response(cfd, "404 Not Found", "text/plain", "", 0);
            }
        } else {
            send_response(cfd, "400 Bad Request", "text/plain", "", 0);
        }
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/yt/info/",13)) {
        const char *yid = path + 13;
        char t[160] = "", a[80] = "";
        if (yt_id_valid(yid) && yt_get_info(yid, t, sizeof(t), a, sizeof(a)) == 0) {
            char et[240], ea[120], json[448];
            json_escape(t, et, sizeof(et));
            json_escape(a, ea, sizeof(ea));
            int n = snprintf(json, sizeof(json), "{\"ok\":true,\"title\":\"%s\",\"author\":\"%s\"}", et, ea);
            send_response(cfd, "200 OK", "application/json", json, (size_t)n);
        } else {
            static const char ej[] = "{\"ok\":false}";
            send_response(cfd, "404 Not Found", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/psn/clip_thumb/",20)) {
        char *gid=path+20,*uid=strchr(gid,'/');
        const char *valid="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-~.:=%";
        uint8_t *data=NULL;size_t len=0;
        if(uid) *uid++=0;
        if(uid && *uid && *gid && strlen(gid)<96 && strlen(uid)<128 &&
           !strstr(gid,"..") && !strstr(uid,"..") && !strchr(uid,'/') &&
           strspn(gid,valid)==strlen(gid) && strspn(uid,valid)==strlen(uid)) {
            int crc=psn_api_clip_thumb(gid,uid,&data,&len);
            if(crc==0 && data && len>0) {
                send_response_ext(cfd,"200 OK",data[0]==0xff?"image/jpeg":"image/png",(char*)data,len,"private, no-store");
                free(data);
            } else {
                send_response(cfd,"404 Not Found","text/plain","",0);
            }
        } else {
            send_response(cfd,"400 Bad Request","text/plain","",0);
        }
    } else if (!strcmp(method,"GET") && !strcmp(path,"/api/psn/sticker_packs")) {
        char *sjson=NULL; size_t slen=0;
        if(psn_api_get_sticker_packs_json(&sjson,&slen)==0 && sjson) {
            send_response(cfd,"200 OK","application/json",sjson,slen);
            free(sjson);
        } else {
            static const char fb[]="{\"ok\":true,\"packages\":[]}";
            send_response(cfd,"200 OK","application/json",fb,sizeof(fb)-1);
        }
    } else if (!strcmp(method,"POST") && !strcmp(path,"/api/psn/clip_stream/start")) {
        char gid[96]="", uid[128]="";
        (void)find_json_str_val(body,"groupId",gid,sizeof(gid));
        (void)find_json_str_val(body,"ugcId",uid,sizeof(uid));
        uint64_t dur_ms = 0;
        if (psn_api_clip_stream_start(gid, uid, &dur_ms) == 0) {
            char okj[96];
            int n = snprintf(okj, sizeof(okj), "{\"ok\":true,\"duration_ms\":%llu}", (unsigned long long)dur_ms);
            send_response(cfd, "200 OK", "application/json", okj, (size_t)n);
        } else {
            static const char errj[] = "{\"ok\":false,\"error\":\"stream no disponible\"}";
            send_response(cfd, "404 Not Found", "application/json", errj, sizeof(errj) - 1);
        }
    } else if (!strcmp(method,"POST") && !strcmp(path,"/api/psn/clip_stream/seek")) {
        int ms_i = 0;
        (void)find_json_int_val(body, "ms", &ms_i);
        if (ms_i < 0) ms_i = 0;
        uint64_t actual_ms = 0;
        if (psn_api_clip_stream_seek((uint64_t)ms_i, &actual_ms) == 0) {
            char okj[96];
            int n = snprintf(okj, sizeof(okj), "{\"ok\":true,\"actual_ms\":%llu}", (unsigned long long)actual_ms);
            send_response(cfd, "200 OK", "application/json", okj, (size_t)n);
        } else {
            static const char errj[] = "{\"ok\":false}";
            send_response(cfd, "400 Bad Request", "application/json", errj, sizeof(errj) - 1);
        }
    } else if (!strcmp(method,"POST") && !strcmp(path,"/api/psn/clip_stream/stop")) {
        psn_api_clip_stream_stop();
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/psn/clip_stream/read",25)) {
        struct timeval stv10 = { 10, 0 };
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv10, sizeof(stv10));
        uint64_t cur = 0;
        const char *qp = strstr(path, "cursor=");
        if (qp) cur = strtoull(qp + 7, NULL, 10);
        const size_t kChunkMax = 65424u; /* 348 * 188 B: exact MPEG-TS multiple, fits cleanly in 64KB loopback buf */
        uint8_t *cbuf = (uint8_t *)malloc(12u + kChunkMax);
        if (cbuf) {
            int flags = 0;
            size_t cn = psn_api_clip_stream_read(cbuf + 12, kChunkMax, &cur, &flags);
            uint32_t fl32 = (uint32_t)flags;
            memcpy(cbuf, &cur, 8);
            memcpy(cbuf + 8, &fl32, 4);
            send_response(cfd, "200 OK", "application/octet-stream", (const char *)cbuf, 12u + cn);
            free(cbuf);
        } else {
            send_response(cfd, "500 Internal Server Error", "text/plain", "oom", 3);
        }
    } else if (!strcmp(method,"GET") && !strncmp(path,"/api/psn/clip/",14)) {
        struct timeval big_stv = { 30, 0 };
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &big_stv, sizeof(big_stv));
        char *gid=path+14,*uid=strchr(gid,'/');
        const char *valid="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-~.:=%";
        uint8_t *data=NULL;size_t len=0;
        if(uid) *uid++=0;
        if(uid && *uid && *gid && strlen(gid)<96 && strlen(uid)<128 &&
           !strstr(gid,"..") && !strstr(uid,"..") && !strchr(uid,'/') &&
           strspn(gid,valid)==strlen(gid) && strspn(uid,valid)==strlen(uid)) {
            int crc=psn_api_clip(gid,uid,&data,&len);
            if(crc==0 && data && len>0) {
                const char *vct = (len >= 188u && data[0] == 0x47u) ? "video/mp2t" : "video/mp4";
                send_response_ext(cfd,"200 OK",vct,(char*)data,len,"private, no-store");
                free(data);
            } else {
                psn_status_t st; psn_api_get_status(&st);
                const char *http_s = (crc==415) ? "415 Unsupported Media Type" :
                                     (crc==502) ? "502 Bad Gateway" :
                                     (crc==400) ? "400 Bad Request" : "404 Not Found";
                send_response(cfd,http_s,"text/plain",st.last_error,strlen(st.last_error));
            }
        } else {
            static const char bad[] = "clip: id invalido";
            send_response(cfd,"400 Bad Request","text/plain",bad,sizeof(bad)-1);
        }
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/psn/media?", 15) == 0) {
        struct timeval big_stv = { 20, 0 };
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &big_stv, sizeof(big_stv));
        char gid[128] = "", rid[256] = "";
        const char *g = strstr(path, "groupId=");
        const char *r = strstr(path, "resourceId=");
        if (g) { g += 8; size_t i = 0; while (g[i] && g[i] != '&' && i + 1 < sizeof(gid)) { gid[i] = g[i]; i++; } gid[i] = '\0'; }
        if (r) { r += 11; size_t i = 0; while (r[i] && r[i] != '&' && i + 1 < sizeof(rid)) { rid[i] = r[i]; i++; } rid[i] = '\0'; }
        if (!gid[0] || !rid[0] || strstr(gid, "..") || strstr(rid, "..") || strchr(gid, '/') || strchr(rid, '/')) {
            static const char bad[] = "{\"ok\":false,\"error\":\"parametro invalido\"}";
            send_response(cfd, "400 Bad Request", "application/json", bad, sizeof(bad) - 1);
        } else {
            uint8_t *mbuf = NULL;
            size_t mlen = 0;
            char ctype[64] = "application/octet-stream";
            const int result=psn_api_get_group_resource(gid,rid,&mbuf,&mlen,ctype,sizeof(ctype));
            if(!result && mbuf) {
                send_response_ext(cfd,"200 OK",ctype,(const char *)mbuf,mlen,"private, no-store");
                free(mbuf);
            } else {
                const char *status=result==401?"401 Unauthorized":result==403?"403 Forbidden":
                    result==404?"404 Not Found":result==415?"415 Unsupported Media Type":
                    result==429?"429 Too Many Requests":"502 Bad Gateway";
                send_response(cfd,status,"text/plain","No se pudo obtener recurso",26);
            }
        }
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/psn/ugc?", 13) == 0) {
        char gid[128] = "", uid[128] = "";
        const char *g = strstr(path, "groupId=");
        const char *u = strstr(path, "ugcId=");
        if (g) { g += 8; size_t i = 0; while (g[i] && g[i] != '&' && i + 1 < sizeof(gid)) { gid[i] = g[i]; i++; } gid[i] = '\0'; }
        if (u) { u += 6; size_t i = 0; while (u[i] && u[i] != '&' && i + 1 < sizeof(uid)) { uid[i] = u[i]; i++; } uid[i] = '\0'; }
        if (!uid[0] || strstr(uid, "..") || strchr(uid, '/')) {
            static const char bad[] = "{\"ok\":false,\"error\":\"ugcId invalido\"}";
            send_response(cfd, "400 Bad Request", "application/json", bad, sizeof(bad) - 1);
        } else {
            char *uj = NULL;
            size_t ulen = 0;
            if (psn_api_get_ugc_json(gid, uid, &uj, &ulen) == 0 && uj) {
                send_response(cfd, "200 OK", "application/json", uj, ulen);
                free(uj);
            } else {
                send_psn_err(cfd, "Error resolviendo videoclip");
            }
        }
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/psn/messages?", 18) == 0) {
        char gid[96] = "", tid[96] = "";
        const char *g = strstr(path, "groupId=");
        const char *t = strstr(path, "threadId=");
        if (g) {
            g += 8; size_t i = 0;
            while (g[i] && g[i] != '&' && i + 1 < sizeof(gid)) { gid[i] = g[i]; i++; }
            gid[i] = '\0';
        }
        if (t) {
            t += 9; size_t i = 0;
            while (t[i] && t[i] != '&' && i + 1 < sizeof(tid)) { tid[i] = t[i]; i++; }
            tid[i] = '\0';
        }
        char *mjson = NULL;
        size_t mlen = 0;
        if (psn_api_get_messages_json(gid, tid, &mjson, &mlen) == 0 && mjson) {
            send_response(cfd, "200 OK", "application/json", mjson, mlen);
            free(mjson);
        } else {
            send_psn_err(cfd, "Error cargando mensajes");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/messages/send") == 0) {
        char gid[96] = "", tid[96] = "", txt[1024] = "";
        (void)find_json_str_val(body, "groupId", gid, sizeof(gid));
        (void)find_json_str_val(body, "threadId", tid, sizeof(tid));
        (void)find_json_str_val(body, "body", txt, sizeof(txt));
        if (psn_api_send_message(gid, tid, txt) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error enviando mensaje");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/messages/sticker") == 0) {
        char gid[96] = "", tid[96] = "", pkg[64] = "", num[16] = "", man[384] = "", img[384] = "";
        (void)find_json_str_val(body, "groupId", gid, sizeof(gid));
        (void)find_json_str_val(body, "threadId", tid, sizeof(tid));
        (void)find_json_str_val(body, "packageId", pkg, sizeof(pkg));
        (void)find_json_str_val(body, "number", num, sizeof(num));
        (void)find_json_str_val(body, "manifestFileUrl", man, sizeof(man));
        (void)find_json_str_val(body, "imageUrl", img, sizeof(img));
        if (psn_api_send_sticker(gid, tid, pkg, num, man, img) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error enviando sticker");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/dm") == 0) {
        char acc[64] = "", gid[96] = "", tid[96] = "";
        (void)find_json_str_val(body, "accountId", acc, sizeof(acc));
        if (psn_api_open_dm(acc, gid, sizeof(gid), tid, sizeof(tid)) == 0) {
            char json[256];
            int n = snprintf(json, sizeof(json), "{\"ok\":true,\"groupId\":\"%s\",\"threadId\":\"%s\"}", gid, tid);
            send_response(cfd, "200 OK", "application/json", json, (size_t)n);
        } else {
            send_psn_err(cfd, "Error abriendo chat");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/share/start") == 0) {
        char sid[96] = "", acc[64] = "", plat[32] = "";
        (void)find_json_str_val(body, "sessionId", sid, sizeof(sid));
        (void)find_json_str_val(body, "accountId", acc, sizeof(acc));
        (void)find_json_str_val(body, "platform", plat, sizeof(plat));
        if (psn_api_share_watch(sid, acc, plat) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error iniciando pantalla compartida");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/share/stop") == 0) {
        psn_api_share_stop();
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/psn/share/video", 20) == 0) {
        uint64_t cur = 0;
        const char *qp = strstr(path, "cursor=");
        if (qp) cur = strtoull(qp + 7, NULL, 10);
        uint8_t *vbuf = (uint8_t *)malloc(8u + 65536u);
        if (vbuf) {
            size_t vn = psn_share_read_video(vbuf + 8, 65536u, &cur);
            memcpy(vbuf, &cur, 8);
            send_response(cfd, "200 OK", "application/octet-stream", (const char *)vbuf, 8u + vn);
            free(vbuf);
        } else {
            send_response(cfd, "500 Internal Server Error", "text/plain", "oom", 3);
        }
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/share/status") == 0) {
        psn_share_stats_t sh;
        psn_share_get_stats(&sh);
        char json[384];
        int n = snprintf(json, sizeof(json),
                         "{\"ok\":true,\"state\":%d,\"layer\":\"%s\",\"video_packets\":%llu,"
                         "\"audio_packets\":%llu,\"video_bytes\":%llu,\"last_error\":\"%s\"}",
                         sh.state, sh.layer,
                         (unsigned long long)sh.video_packets,
                         (unsigned long long)sh.audio_packets,
                         (unsigned long long)sh.video_bytes,
                         sh.last_error);
        send_response(cfd, "200 OK", "application/json", json, (size_t)n);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/voice/peer_prefs") == 0) {
        char pbuf[4096];
        int pn = psn_peer_prefs_get_json(pbuf, sizeof(pbuf));
        if (pn > 0) send_response(cfd, "200 OK", "application/json", pbuf, (size_t)pn);
        else {
            static const char emp[] = "{\"peers\":[]}";
            send_response(cfd, "200 OK", "application/json", emp, sizeof(emp) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/voice/peer_prefs") == 0) {
        if (body && body[0] == '{' && psn_peer_prefs_save_json(body, strlen(body)) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            send_psn_err(cfd, "Error guardando preferencias de audio");
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/psn/voice/peer") == 0) {
        int ssrc_i = 0, vol_i = 100, mut_i = 0;
        (void)find_json_int_val(body, "ssrc", &ssrc_i);
        (void)find_json_int_val(body, "vol_pct", &vol_i);
        (void)find_json_int_val(body, "muted", &mut_i);
        psn_webrtc_set_peer_audio((uint32_t)ssrc_i, vol_i, mut_i);
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/psn/voice/status") == 0) {
        int vact = 0;
        char vsid[96] = "";
        psn_webrtc_stats_t ws;
        psn_api_voice_status(&vact, vsid, sizeof(vsid));
        psn_webrtc_get_stats(&ws);
        char json[2048];
        size_t pos = (size_t)snprintf(json, sizeof(json),
                                      "{\"ok\":true,\"active\":%d,\"sessionId\":\"%s\",\"state\":%d,"
                                      "\"mic_gain_pct\":%d,\"tx_packets\":%llu,\"rx_packets\":%llu,"
                                      "\"remote\":\"%s:%u\",\"last_error\":\"%s\",\"peers\":[",
                                      vact, vsid, ws.state, ws.mic_gain_pct,
                                      (unsigned long long)ws.tx_packets, (unsigned long long)ws.rx_packets,
                                      ws.remote_ip, (unsigned)ws.remote_port, ws.last_error);
        for (int i = 0; i < ws.peer_count && pos + 96 < sizeof(json); ++i) {
            pos += (size_t)snprintf(json + pos, sizeof(json) - pos,
                                    "%s{\"ssrc\":%u,\"vol_pct\":%d,\"muted\":%d,\"speaking\":%d}",
                                    (i > 0) ? "," : "",
                                    ws.peers[i].ssrc, ws.peers[i].vol_pct,
                                    ws.peers[i].muted, ws.peers[i].speaking);
        }
        pos += (size_t)snprintf(json + pos, sizeof(json) - pos, "]}");
        send_response(cfd, "200 OK", "application/json", json, pos);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/audio") == 0) {
        int val = 0;
        int new_mode = -1, new_vol = -1, new_mute = -1, new_deaf = -1;
        if (find_json_int_val(body, "mode", &val)) { psn_voice_fx_set_preview(0); ps5_audio_set_mode(val); new_mode = val; }
        if (find_json_int_val(body, "out_port_type", &val)) { ps5_audio_set_out_port(val); }
        if (find_json_int_val(body, "volume_pct", &val) || find_json_int_val(body, "volume", &val)) {
            ps5_audio_set_volume(val); new_vol = val;
        }
        if (find_json_int_val(body, "mic_gain_pct", &val)) {
            psn_webrtc_set_mic_gain(val);
            (void)psn_config_set_mic_gain(val);
        }
        if (find_json_int_val(body, "muted", &val)) { ps5_audio_set_muted(val); new_mute = val; }
        if (find_json_int_val(body, "deafened", &val)) { ps5_audio_set_deafened(val); new_deaf = val; }
        if (find_json_int_val(body, "test_chime", &val) && val != 0) ps5_audio_trigger_chime();
        if (find_json_int_val(body, "notifs_enabled", &val)) {
            pthread_mutex_lock(&g_notif_lock);
            g_notifs_enabled = val ? 1 : 0;
            pthread_mutex_unlock(&g_notif_lock);
        }
        if (find_json_int_val(body, "notif_sfx", &val)) {
            ps5_audio_set_sfx_enabled(val ? 1 : 0);
        }
        if (new_mode >= 0 || new_vol >= 0 || new_mute >= 0 || new_deaf >= 0) {
            (void)psn_config_set_audio(new_mode, new_vol, new_mute, new_deaf);
        }
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
#ifdef PLNK_EMBEDDED
    } else if (!strcmp(method,"POST") && !strcmp(path,"/api/sign-out")) {
        extern int plnk_sign_out(void);
        int rc=plnk_sign_out();
        const char *reply=rc?"{\"ok\":false}":"{\"ok\":true}";
        send_response(cfd,rc?"500 Save failed":"200 OK","application/json",reply,strlen(reply));
#endif
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/config") == 0) {
        char npsso[256];
        if (find_json_str_val(body, "npsso", npsso, sizeof(npsso))) {
            (void)psn_config_set_npsso(npsso);
            net_log_printf("[web] npsso actualizado (len=%zu)", strlen(npsso));
        }
        psn_config_t cfg;
        psn_config_snapshot(&cfg);
        char json[64];
        int n = snprintf(json, sizeof(json), "{\"ok\":true,\"npsso_set\":%d}",
                         cfg.npsso[0] != '\0' ? 1 : 0);
        send_response(cfd, "200 OK", "application/json", json, (size_t)n);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/fx/state") == 0) {
        char *fbuf = (char *)malloc(16384u);
        if (fbuf) {
            int fn = psn_voice_fx_state_json(fbuf, 16384u);
            if (fn > 0) send_response(cfd, "200 OK", "application/json", fbuf, (size_t)fn);
            else send_response(cfd, "500 Internal Server Error", "application/json", "{\"ok\":false}", 12);
            free(fbuf);
        } else {
            send_response(cfd, "500 Internal Server Error", "application/json", "{\"ok\":false}", 12);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/params") == 0) {
        char preset[48] = "";
        if (find_json_str_val(body, "preset", preset, sizeof(preset)) && preset[0]) {
            (void)psn_voice_fx_apply_preset_by_name(preset);
        } else {
            psn_voice_fx_params_t p;
            psn_voice_fx_get_params(&p);
            int v = 0, changed = 0;
            char nm[32] = "";
            if (find_json_str_val(body, "name", nm, sizeof(nm)) && nm[0]) { snprintf(p.name, sizeof(p.name), "%s", nm); changed = 1; }
            if (find_json_int_val(body, "enabled", &v))   { p.enabled = v; changed = 1; }
            if (find_json_int_val(body, "pitch", &v))     { p.pitch_cents = v; changed = 1; }
            if (find_json_int_val(body, "robot_hz", &v))  { p.robot_hz = v; changed = 1; }
            if (find_json_int_val(body, "robot_mix", &v)) { p.robot_mix = v; changed = 1; }
            if (find_json_int_val(body, "radio", &v))     { p.radio_mix = v; changed = 1; }
            if (find_json_int_val(body, "echo_ms", &v))   { p.echo_ms = v; changed = 1; }
            if (find_json_int_val(body, "echo_mix", &v))  { p.echo_mix = v; changed = 1; }
            if (find_json_int_val(body, "drive", &v))     { p.drive_pct = v; changed = 1; }
            if (find_json_int_val(body, "reverb", &v))    { p.reverb_mix = v; changed = 1; }
            if (changed) psn_voice_fx_set_params(&p);
        }
        int rn=0;
        if (find_json_int_val(body,"rnnoise",&rn)) psn_voice_fx_set_rnnoise(rn);
        int gate_db=0;
        if (find_json_int_val(body,"gate_db",&gate_db)) psn_voice_fx_set_gate(gate_db);
        int pv = 0;
        if (find_json_int_val(body, "preview", &pv)) psn_voice_fx_set_preview(pv);
        int sbv = -1, sbm = -1;
        int cur_v = 85, cur_m = 1;
        psn_soundboard_get_config(&cur_v, &cur_m);
        int sv_chg = 0;
        if (find_json_int_val(body, "sb_vol", &sbv))     { cur_v = sbv; sv_chg = 1; }
        if (find_json_int_val(body, "sb_monitor", &sbm)) { cur_m = sbm; sv_chg = 1; }
        if (sv_chg) psn_soundboard_set_config(cur_v, cur_m);
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/profile/save") == 0) {
        psn_voice_fx_params_t p;
        psn_voice_fx_get_params(&p);
        char nm[32] = "";
        int v = 0;
        (void)find_json_str_val(body, "name", nm, sizeof(nm));
        if (find_json_int_val(body, "enabled", &v))   p.enabled = v;
        if (find_json_int_val(body, "pitch", &v))     p.pitch_cents = v;
        if (find_json_int_val(body, "robot_hz", &v))  p.robot_hz = v;
        if (find_json_int_val(body, "robot_mix", &v)) p.robot_mix = v;
        if (find_json_int_val(body, "radio", &v))     p.radio_mix = v;
        if (find_json_int_val(body, "echo_ms", &v))   p.echo_ms = v;
        if (find_json_int_val(body, "echo_mix", &v))  p.echo_mix = v;
        if (find_json_int_val(body, "drive", &v))     p.drive_pct = v;
        if (find_json_int_val(body, "reverb", &v))    p.reverb_mix = v;
        if (nm[0] && psn_voice_fx_save_custom_profile(nm, &p) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            static const char ej[] = "{\"ok\":false,\"error\":\"nombre invalido o limite alcanzado\"}";
            send_response(cfd, "400 Bad Request", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/profile/delete") == 0) {
        char nm[32] = "";
        (void)find_json_str_val(body, "name", nm, sizeof(nm));
        if (nm[0] && psn_voice_fx_delete_custom_profile(nm) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            static const char ej[] = "{\"ok\":false}";
            send_response(cfd, "404 Not Found", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/sound/play") == 0) {
        char sid[48] = "";
        (void)find_json_str_val(body, "id", sid, sizeof(sid));
        if (sid[0] && psn_soundboard_play(sid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            static const char ej[] = "{\"ok\":false,\"error\":\"sonido no encontrado\"}";
            send_response(cfd, "404 Not Found", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/sound/stop") == 0) {
        psn_soundboard_stop();
        static const char okj[] = "{\"ok\":true}";
        send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/fx/sound/delete") == 0) {
        char sid[48] = "";
        (void)find_json_str_val(body, "id", sid, sizeof(sid));
        if (sid[0] && psn_soundboard_delete_custom_wav(sid) == 0) {
            static const char okj[] = "{\"ok\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            static const char ej[] = "{\"ok\":false}";
            send_response(cfd, "404 Not Found", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/fx/sound/upload", 20) == 0) {
        char nm[48] = "custom";
        const char *qp = strstr(path, "name=");
        if (qp) {
            qp += 5;
            size_t j = 0;
            while (*qp && *qp != '&' && j + 1 < sizeof(nm)) {
                if (*qp == '%' && qp[1] && qp[2]) {
                    char hx[3] = { qp[1], qp[2], 0 };
                    nm[j++] = (char)strtol(hx, NULL, 16);
                    qp += 3;
                } else {
                    nm[j++] = (*qp == '+') ? ' ' : *qp;
                    qp++;
                }
            }
            nm[j] = '\0';
        }
        if (raw_content_len >= 44 && raw_content_len <= 3 * 1024 * 1024 && hdr_end) {
            uint8_t *wbuf = (uint8_t *)malloc((size_t)raw_content_len);
            if (wbuf) {
                size_t already = total - (size_t)((hdr_end + 4) - req);
                if (already > (size_t)raw_content_len) already = (size_t)raw_content_len;
                memcpy(wbuf, hdr_end + 4, already);
                size_t got = already;
                struct timeval utv = { 10, 0 };
                (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &utv, sizeof(utv));
                while (got < (size_t)raw_content_len) {
                    ssize_t r = recv(cfd, wbuf + got, (size_t)raw_content_len - got, 0);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                if (got == (size_t)raw_content_len && psn_soundboard_save_custom_wav(nm, wbuf, got) == 0) {
                    static const char okj[] = "{\"ok\":true}";
                    send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
                } else {
                    static const char ej[] = "{\"ok\":false,\"error\":\"WAV PCM invalido\"}";
                    send_response(cfd, "400 Bad Request", "application/json", ej, sizeof(ej) - 1);
                }
                free(wbuf);
            } else {
                send_response(cfd, "500 Internal Server Error", "application/json", "{\"ok\":false}", 12);
            }
        } else {
            static const char ej[] = "{\"ok\":false,\"error\":\"Tamano max 3 MB\"}";
            send_response(cfd, "400 Bad Request", "application/json", ej, sizeof(ej) - 1);
        }
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/net/diag", 13) == 0) {
        int run_req = (strstr(path, "run=1") != NULL);
        pthread_mutex_lock(&g_diag_lock);
        if (run_req && !g_diag_running) {
            g_diag_running = 1;
            g_diag_done = 0;
#ifndef PLNK_EMBEDDED
            pthread_t dtid;
            pthread_attr_t dattr;
            int drc = -1;
            if (pthread_attr_init(&dattr) == 0) {
                (void)pthread_attr_setstacksize(&dattr, 128u * 1024u);
                (void)pthread_attr_setdetachstate(&dattr, PTHREAD_CREATE_DETACHED);
                drc = pthread_create(&dtid, &dattr, net_diag_thread, NULL);
                pthread_attr_destroy(&dattr);
            }
            if (drc != 0) g_diag_running = 0;
#else
            g_diag_running = 0;
#endif
        }
        int r_run = g_diag_running, r_done = g_diag_done;
        int r_elf = g_diag_elfldr, r_auth = g_diag_auth, r_psn = g_diag_psn, r_upd = g_diag_upd_blocked;
        pthread_mutex_unlock(&g_diag_lock);
        char dj[256];
        int dn = snprintf(dj, sizeof(dj),
            "{\"ok\":true,\"running\":%d,\"done\":%d,\"daemon\":1,\"elfldr\":%d,\"auth\":%d,\"psn\":%d,\"upd_blocked\":%d}",
            r_run, r_done, r_elf, r_auth, r_psn, r_upd);
        send_response(cfd, "200 OK", "application/json", dj, (size_t)(dn > 0 ? dn : 0));
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/update/check", 17) == 0) {
        int force = (strstr(path, "force=1") != NULL);
        int async_mode = (strstr(path, "async=1") != NULL);
        int ok_fetch = 1;
        int do_fetch_sync = 0;
        int is_checking = 0;
        int is_checked = 0;
        pthread_mutex_lock(&g_upd_lock);
        int need_fetch = (!g_upd_checked || force);
        int busy = (g_upd_phase == 1 || g_upd_phase == 2 || g_upd_phase == 3);
        if (need_fetch && !busy) {
            if (g_upd_checking) {
                if (async_mode) {
                    is_checking = 1;
                } else {
                    while (g_upd_checking) {
                        pthread_mutex_unlock(&g_upd_lock);
                        usleep(50000);
                        pthread_mutex_lock(&g_upd_lock);
                    }
                    ok_fetch = g_upd_last_check_ok;
                }
            } else {
                g_upd_checking = 1;
#ifndef PLNK_EMBEDDED
                if (async_mode) {
                    pthread_t ctid;
                    pthread_attr_t cattr;
                    int crc = -1;
                    if (pthread_attr_init(&cattr) == 0) {
                        (void)pthread_attr_setstacksize(&cattr, 256u * 1024u);
                        (void)pthread_attr_setdetachstate(&cattr, PTHREAD_CREATE_DETACHED);
                        crc = pthread_create(&ctid, &cattr, ota_check_thread, NULL);
                        pthread_attr_destroy(&cattr);
                    }
                    if (crc == 0) {
                        is_checking = 1;
                    } else {
                        g_upd_checking = 0;
                        ok_fetch = 0;
                    }
                } else
#endif
                {
                    do_fetch_sync = 1;
                }
            }
        } else {
            ok_fetch = g_upd_checked ? g_upd_last_check_ok : 1;
        }
        is_checked = g_upd_checked;
        pthread_mutex_unlock(&g_upd_lock);

        if (do_fetch_sync) {
            ota_run_check_sync();
            pthread_mutex_lock(&g_upd_lock);
            ok_fetch = g_upd_last_check_ok;
            is_checking = g_upd_checking;
            is_checked = g_upd_checked;
            pthread_mutex_unlock(&g_upd_lock);
        }

        size_t escaped_cap = (size_t)PSN_OTA_NOTES_CAP * 6u + 1u;
        char *notes_esc = (char *)malloc(escaped_cap);
        char *jbuf = (char *)malloc(escaped_cap + 2048u);
        if (notes_esc && jbuf) {
            char err_esc[768];
            pthread_mutex_lock(&g_upd_lock);
            json_escape_str(g_upd_notes, notes_esc, escaped_cap);
            json_escape_str(g_upd_err, err_esc, sizeof(err_esc));
            int can_ota = upd_can_ota_locked();
            int n = snprintf(jbuf, escaped_cap + 2048u,
                "{\"ok\":%s,\"checking\":%d,\"checked\":%d,\"current\":\"%s\",\"latest\":\"%s\",\"update_available\":%d,"
                "\"can_ota\":%d,\"phase\":%d,\"err\":\"%s\",\"url\":\"%s\",\"notes\":\"%s\"}",
                ok_fetch ? "true" : "false", is_checking, is_checked, PARTYLINK_VERSION, g_upd_latest, g_upd_avail,
                can_ota, g_upd_phase, err_esc, g_upd_url, notes_esc);
            size_t out_len = (n > 0 && (size_t)n < escaped_cap + 2048u) ? (size_t)n : 0;
            if (out_len == 0) {
                static const char trunc_json[] = "{\"ok\":false,\"error\":\"respuesta demasiado grande\"}";
                send_response(cfd, "500 Internal Server Error", "application/json", trunc_json, sizeof(trunc_json) - 1);
            } else {
                send_response(cfd, "200 OK", "application/json", jbuf, out_len);
            }
            pthread_mutex_unlock(&g_upd_lock);
        } else {
            send_response(cfd, "500 Internal Server Error", "application/json", "{\"ok\":false}", 12);
        }
        free(notes_esc);
        free(jbuf);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/update/status") == 0) {
        char err_esc[768];
        char json[1024];
        pthread_mutex_lock(&g_upd_lock);
        json_escape_str(g_upd_err, err_esc, sizeof(err_esc));
        int n = snprintf(json, sizeof(json), "{\"ok\":true,\"phase\":%d,\"err\":\"%s\"}", g_upd_phase, err_esc);
        pthread_mutex_unlock(&g_upd_lock);
        send_response(cfd, "200 OK", "application/json", json, (size_t)n);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/update/install") == 0) {
#ifndef PLNK_EMBEDDED
        int started = 0;
        int already = 0;
        int phase_now = 0;
        pthread_mutex_lock(&g_upd_lock);
        phase_now = g_upd_phase;
        if (g_upd_phase == 1 || g_upd_phase == 3) {
            already = 1;
        } else if (g_upd_phase == 2 && upd_can_ota_locked()) {
            already = 1;
        } else if (upd_can_ota_locked() && psn_ota_hex_valid(g_upd_eboot_sha) &&
                   psn_ota_hex_valid(g_upd_elf_sha)) {
            g_upd_phase = 1;
            g_upd_err[0] = '\0';
            g_upd_has_eboot = 0;
            g_upd_has_elf = 0;
            started = 1;
            phase_now = 1;
        }
        pthread_mutex_unlock(&g_upd_lock);
        if (started) {
            pthread_t tid;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&tid, &attr, ota_download_thread, NULL) != 0) {
                pthread_mutex_lock(&g_upd_lock);
                g_upd_phase = -1;
                snprintf(g_upd_err, sizeof(g_upd_err), "No se pudo iniciar la descarga.");
                pthread_mutex_unlock(&g_upd_lock);
                pthread_attr_destroy(&attr);
                static const char failj[] = "{\"ok\":false,\"error\":\"No se pudo iniciar la descarga.\"}";
                send_response(cfd, "500 Internal Server Error", "application/json", failj, sizeof(failj) - 1);
            } else {
                pthread_attr_destroy(&attr);
                static const char okj[] = "{\"ok\":true,\"phase\":1}";
                send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
            }
        } else if (already) {
            char okj[64];
            int n = snprintf(okj, sizeof(okj), "{\"ok\":true,\"phase\":%d}", phase_now);
            send_response(cfd, "200 OK", "application/json", okj, (size_t)n);
        } else {
            static const char ej[] = "{\"ok\":false,\"error\":\"No hay actualización verificable.\"}";
            send_response(cfd, "409 Conflict", "application/json", ej, sizeof(ej) - 1);
        }
#else
        static const char ej[] = "{\"ok\":false}";
        send_response(cfd, "501 Not Implemented", "application/json", ej, sizeof(ej) - 1);
#endif
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/update/apply") == 0) {
#ifndef PLNK_EMBEDDED
        int can_apply = 0;
        const char *root=psn_ota_active_root();
        char app_path[96], service_path[96];
        struct stat app_st, service_st;
        if (root) {
            snprintf(app_path,sizeof(app_path),"%s/eboot.bin",root);
            snprintf(service_path,sizeof(service_path),"%s/assets/partylink.elf",root);
        }
        if (!root || stat(app_path,&app_st) || !S_ISREG(app_st.st_mode) ||
            stat(service_path,&service_st) || !S_ISREG(service_st.st_mode)) {
            ota_set_error("No se pudo identificar la instalación activa de PartyLink.");
            static const char invalid[]="{\"ok\":false}";
            send_response(cfd,"409 Conflict","application/json",invalid,sizeof(invalid)-1);
            return;
        }
        int already_applying = 0;
        ota_apply_job_t *job = NULL;
        pthread_mutex_lock(&g_upd_lock);
        if (g_upd_phase == 3) {
            already_applying = 1;
        } else if (g_upd_phase == 2 && g_upd_has_eboot && g_upd_has_elf &&
                   upd_can_ota_locked() && psn_ota_hex_valid(g_upd_eboot_sha) &&
                   psn_ota_hex_valid(g_upd_elf_sha)) {
            job = (ota_apply_job_t *)calloc(1, sizeof(*job));
            if (job) {
                job->root=root;
                snprintf(job->eboot_sha, sizeof(job->eboot_sha), "%s", g_upd_eboot_sha);
                snprintf(job->elf_sha, sizeof(job->elf_sha), "%s", g_upd_elf_sha);
                g_upd_phase = 3;
                g_upd_err[0] = '\0';
                can_apply = 1;
            } else {
                g_upd_phase = -1;
                snprintf(g_upd_err, sizeof(g_upd_err), "Sin memoria para aplicar.");
            }
        }
        pthread_mutex_unlock(&g_upd_lock);
        if (can_apply && job) {
            pthread_t tid;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            (void)pthread_attr_setstacksize(&attr, 128u * 1024u);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&tid, &attr, ota_apply_thread, job) != 0) {
                free(job);
                pthread_mutex_lock(&g_upd_lock);
                g_upd_phase = -1;
                snprintf(g_upd_err, sizeof(g_upd_err), "No se pudo iniciar la instalación.");
                pthread_mutex_unlock(&g_upd_lock);
                pthread_attr_destroy(&attr);
                static const char ej[] = "{\"ok\":false}";
                send_response(cfd, "500 Internal Server Error", "application/json", ej, sizeof(ej) - 1);
            } else {
                pthread_attr_destroy(&attr);
                static const char okj[] = "{\"ok\":true,\"applying\":true}";
                send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
            }
        } else if (already_applying) {
            static const char okj[] = "{\"ok\":true,\"applying\":true}";
            send_response(cfd, "200 OK", "application/json", okj, sizeof(okj) - 1);
        } else {
            static const char ej[] = "{\"ok\":false}";
            send_response(cfd, "400 Bad Request", "application/json", ej, sizeof(ej) - 1);
        }
#else
        static const char ej[] = "{\"ok\":false}";
        send_response(cfd, "501 Not Implemented", "application/json", ej, sizeof(ej) - 1);
#endif
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/stop") == 0) {
        static const char stop_json[] = "{\"ok\":true,\"stopping\":true}";
        net_log_printf("[web] POST /api/stop recibido");
        send_response(cfd, "200 OK", "application/json", stop_json, sizeof(stop_json) - 1);
        if (g_on_stop) g_on_stop();
    } else {
        static const char nf[] = "{\"ok\":false}";
        send_response(cfd, "404 Not Found", "application/json", nf, sizeof(nf) - 1);
    }

    if (is_slow) {
        __sync_sub_and_fetch(&g_slow_inflight, 1);
    }
    close(cfd);
}

#define WEB_POOL_SIZE 6
#define WEB_Q_CAP     32
static pthread_t g_workers[WEB_POOL_SIZE];
static int g_workers_started = 0;
static int g_cfd_q[WEB_Q_CAP];
static int g_q_head = 0, g_q_tail = 0, g_q_count = 0;
static pthread_mutex_t g_q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_q_cond = PTHREAD_COND_INITIALIZER;

static void *worker_thread(void *arg) {
    (void)arg;
    for (;;) {
        int cfd = -1;
        pthread_mutex_lock(&g_q_lock);
        while (g_q_count == 0 && !g_web_stop) {
            pthread_cond_wait(&g_q_cond, &g_q_lock);
        }
        if (g_web_stop) {
            pthread_mutex_unlock(&g_q_lock);
            break;
        }
        cfd = g_cfd_q[g_q_head];
        g_q_head = (g_q_head + 1) % WEB_Q_CAP;
        g_q_count--;
        pthread_mutex_unlock(&g_q_lock);

        if (cfd >= 0) handle_client(cfd);
    }
    return NULL;
}

#ifdef PLNK_EMBEDDED
// UI thread only. No listening socket or publicly reachable web panel.
int plnk_private_open(void) {
    if (!g_workers_started) {
        pthread_attr_t attr;
        if (pthread_attr_init(&attr)) return -1;
        if (!pthread_attr_setstacksize(&attr, 1024u * 1024u)) {
            for (int i=0; i<3; ++i) {
                if (pthread_create(&g_workers[i], &attr, worker_thread, NULL)) break;
                ++g_workers_started;
            }
        }
        pthread_attr_destroy(&attr);
        if (!g_workers_started) return -1;
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) return -1;
#ifdef SO_NOSIGPIPE
    int yes=1;
    for (int i=0; i<2; ++i)
        setsockopt(pair[i],SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
#endif
    pthread_mutex_lock(&g_q_lock);
    if (g_q_count==WEB_Q_CAP) {
        pthread_mutex_unlock(&g_q_lock);
        close(pair[0]); close(pair[1]); return -1;
    }
    g_cfd_q[g_q_tail]=pair[1];
    g_q_tail=(g_q_tail+1)%WEB_Q_CAP;
    ++g_q_count;
    pthread_cond_signal(&g_q_cond);
    pthread_mutex_unlock(&g_q_lock);
    return pair[0];
}
#else
static void *web_thread(void *arg) {
    (void)arg;
    while (!g_web_stop) {
        struct pollfd pfd;
        pfd.fd = g_listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int prc = poll(&pfd, 1, 100);
        if (prc <= 0) continue;
        int cfd = accept(g_listen_fd, NULL, NULL);
        if (cfd < 0) continue;

        pthread_mutex_lock(&g_q_lock);
        if (g_q_count < WEB_Q_CAP) {
            g_cfd_q[g_q_tail] = cfd;
            g_q_tail = (g_q_tail + 1) % WEB_Q_CAP;
            g_q_count++;
            pthread_cond_signal(&g_q_cond);
            pthread_mutex_unlock(&g_q_lock);
        } else {
            pthread_mutex_unlock(&g_q_lock);
            close(cfd);
        }
    }
    return NULL;
}

int psn_web_start(uint16_t port, psn_stop_cb_t on_stop) {
    if (g_web_running) return 0;
    g_on_stop = on_stop;
    g_web_stop = 0;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        net_log_printf("[web] socket() error: %s", strerror(errno));
        return -1;
    }

    int reuse = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        net_log_printf("[web] bind(:%u) error: %s", (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, 32) < 0) {
        net_log_printf("[web] listen() error: %s", strerror(errno));
        close(fd);
        return -1;
    }

    g_listen_fd = fd;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    (void)pthread_attr_setstacksize(&attr, 256u * 1024u);
    g_workers_started = 0;
    for (int i = 0; i < WEB_POOL_SIZE; ++i) {
        if (pthread_create(&g_workers[i], &attr, worker_thread, NULL) == 0) {
            g_workers_started++;
        } else {
            break;
        }
    }
    int trc = pthread_create(&g_web_tid, &attr, web_thread, NULL);
    pthread_attr_destroy(&attr);
    if (trc != 0 || g_workers_started == 0) {
        net_log_printf("[web] pthread_create() error");
        g_web_stop = 1;
        pthread_mutex_lock(&g_q_lock);
        pthread_cond_broadcast(&g_q_cond);
        pthread_mutex_unlock(&g_q_lock);
        if (trc == 0) pthread_join(g_web_tid, NULL);
        for (int i = 0; i < g_workers_started; ++i) pthread_join(g_workers[i], NULL);
        g_workers_started = 0;
        close(g_listen_fd);
        g_listen_fd = -1;
        return -1;
    }

    g_web_running = 1;
    net_log_printf("[web] Panel HTTP escuchando en http://0.0.0.0:%u/ (pool=%d)", (unsigned)port, g_workers_started);
    return 0;
}

void psn_web_stop(void) {
    if (!g_web_running) return;
    g_web_stop = 1;
    if (g_listen_fd >= 0) {
        (void)shutdown(g_listen_fd, SHUT_RDWR);
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    pthread_mutex_lock(&g_q_lock);
    pthread_cond_broadcast(&g_q_cond);
    pthread_mutex_unlock(&g_q_lock);
    pthread_join(g_web_tid, NULL);
    for (int i = 0; i < g_workers_started; ++i) {
        pthread_join(g_workers[i], NULL);
    }
    pthread_mutex_lock(&g_q_lock);
    while (g_q_count > 0) {
        int qfd = g_cfd_q[g_q_head];
        g_q_head = (g_q_head + 1) % WEB_Q_CAP;
        g_q_count--;
        if (qfd >= 0) close(qfd);
    }
    pthread_mutex_unlock(&g_q_lock);
    g_workers_started = 0;
    g_web_running = 0;
    net_log_printf("[web] Servidor HTTP detenido");
}

#endif
