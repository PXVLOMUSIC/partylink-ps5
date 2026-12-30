#include "psn_webrtc.h"
#include "psn_voice_fx.h"
#include "audio_cave_abi.h"
#include "net_log.h"
#include "ps5_audio.h"
#include "psn_srtp.h"
#ifdef PLNK_EMBEDDED
void plnk_event(const char *,int);
#define RTC_EVENT(k,v) plnk_event(k,v)
#else
#define RTC_EVENT(k,v) ((void)0)
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/debug.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/timing.h>
#include <mbedtls/x509_crt.h>
#include <netinet/in.h>
#include <opus/opus.h>
#include <pthread.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int starts_with(const char *s, const char *p) {
    return strncmp(s, p, strlen(p)) == 0;
}

static void copy_line_val(const char *src, char *dst, size_t cap) {
    size_t i = 0;
    while (src[i] && src[i] != '\r' && src[i] != '\n' && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

int psn_webrtc_parse_offer(const char *sdp, psn_webrtc_sdp_t *out) {
    if (!sdp || !out) return -1;
    memset(out, 0, sizeof(*out));
    out->opus_pt = 111;
    out->opus_rate = 48000;
    out->remote_sctp_port = 5000;
    snprintf(out->audio_mid, sizeof(out->audio_mid), "0");
    snprintf(out->app_mid, sizeof(out->app_mid), "1");

    psn_webrtc_direction_t session_dir = WEBRTC_SENDRECV;
    int cur_audio_idx = -1;
    int sec = 0; /* 0=session, 1=audio, 2=app, 3=other */
    const char *p = sdp;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        size_t clen = (llen < sizeof(line) - 1) ? llen : (sizeof(line) - 1);
        memcpy(line, p, clen);
        line[clen] = '\0';
        if (clen > 0 && line[clen - 1] == '\r') line[clen - 1] = '\0';

        if (starts_with(line, "m=") || starts_with(line, "a=setup:") ||
            starts_with(line, "a=rtpmap:") ||
            starts_with(line, "a=fmtp:")) {
            net_log_printf("[sdp] %.180s", line);
        }
        if (starts_with(line, "m=audio ")) {
            unsigned port = 0;
            if (sscanf(line + 8, "%u", &port) != 1 || port > 65535) return -1;
            if (out->audio_count >= WEBRTC_MAX_AUDIO_SECS) {
                sec = 3;
                cur_audio_idx = -1;
            } else {
                int idx = out->audio_count++;
                psn_webrtc_audio_sec_t *as = &out->audios[idx];
                snprintf(as->mid, sizeof(as->mid), "%d", idx);
                as->opus_pt = (idx > 0) ? out->audios[0].opus_pt : 111;
                as->opus_rate = (idx > 0) ? out->audios[0].opus_rate : 48000;
                as->opus_ch = (idx > 0) ? out->audios[0].opus_ch : 2;
                as->dir = (port == 0) ? WEBRTC_INACTIVE : session_dir;
                cur_audio_idx = idx;
                sec = 1;
            }
        } else if (starts_with(line, "m=application ")) {
            unsigned port;
            char proto[24], fmt[32];
            if (out->has_app || sscanf(line+14,"%u %23s %31s",&port,proto,fmt)!=3 || !port || port>65535)
                return -1;
            if (strcmp(proto,"UDP/DTLS/SCTP")==0 && strcmp(fmt,"webrtc-datachannel")==0) {
                out->legacy_sctp=0;
            } else if (strcmp(proto,"DTLS/SCTP")==0) {
                char *end=NULL;
                unsigned long legacy_port=strtoul(fmt,&end,10);
                if (end==fmt || *end || !legacy_port || legacy_port>65535) return -1;
                out->remote_sctp_port=(uint16_t)legacy_port;
                out->legacy_sctp=1;
            } else return -1;
            sec = 2;
            cur_audio_idx = -1;
            out->has_app = 1;
            out->app_pos = out->audio_count;
        } else if (starts_with(line, "m=")) {
            sec = 3;
            cur_audio_idx = -1;
        } else if (sec==2 && !out->legacy_sctp && starts_with(line,"a=sctp-port:")) {
            char *end=NULL;
            unsigned long sctp_port=strtoul(line+12,&end,10);
            if (end==line+12 || *end || !sctp_port || sctp_port>65535) return -1;
            out->remote_sctp_port=(uint16_t)sctp_port;
        } else if (starts_with(line, "a=mid:")) {
            if (sec == 1 && cur_audio_idx >= 0) {
                copy_line_val(line + 6, out->audios[cur_audio_idx].mid, sizeof(out->audios[cur_audio_idx].mid));
                if (cur_audio_idx == 0) {
                    copy_line_val(line + 6, out->audio_mid, sizeof(out->audio_mid));
                }
            } else if (sec == 2) {
                copy_line_val(line + 6, out->app_mid, sizeof(out->app_mid));
            }
        } else if (starts_with(line, "a=ice-ufrag:") && out->remote_ufrag[0] == '\0') {
            copy_line_val(line + 12, out->remote_ufrag, sizeof(out->remote_ufrag));
        } else if (starts_with(line, "a=ice-pwd:") && out->remote_pwd[0] == '\0') {
            copy_line_val(line + 10, out->remote_pwd, sizeof(out->remote_pwd));
        } else if (starts_with(line, "a=fingerprint:sha-256 ") && out->remote_fp[0] == '\0') {
            copy_line_val(line + 22, out->remote_fp, sizeof(out->remote_fp));
        } else if (starts_with(line, "a=fingerprint:sha-1 ") && out->remote_fp[0] == '\0') {
            copy_line_val(line + 20, out->remote_fp, sizeof(out->remote_fp));
        } else if (sec == 1 && starts_with(line, "a=extmap:") &&
                   strstr(line, "ssrc-audio-level") != NULL) {
            int eid = 0;
            if (sscanf(line + 9, "%d", &eid) == 1 && eid >= 1 && eid <= 14) {
                out->audio_level_ext_id = eid;
            }
        } else if (strcmp(line, "a=sendrecv") == 0) {
            if (sec == 0) session_dir = WEBRTC_SENDRECV;
            else if (sec == 1 && cur_audio_idx >= 0) out->audios[cur_audio_idx].dir = WEBRTC_SENDRECV;
        } else if (strcmp(line, "a=recvonly") == 0) {
            if (sec == 0) session_dir = WEBRTC_RECVONLY;
            else if (sec == 1 && cur_audio_idx >= 0) out->audios[cur_audio_idx].dir = WEBRTC_RECVONLY;
        } else if (strcmp(line, "a=sendonly") == 0) {
            if (sec == 0) session_dir = WEBRTC_SENDONLY;
            else if (sec == 1 && cur_audio_idx >= 0) out->audios[cur_audio_idx].dir = WEBRTC_SENDONLY;
        } else if (strcmp(line, "a=inactive") == 0) {
            if (sec == 0) session_dir = WEBRTC_INACTIVE;
            else if (sec == 1 && cur_audio_idx >= 0) out->audios[cur_audio_idx].dir = WEBRTC_INACTIVE;
        } else if (sec == 1 && cur_audio_idx >= 0 && starts_with(line, "a=rtpmap:")) {
            int pt = 0, rate = 48000, ch = 0;
            char codec[32] = "";
            int n = sscanf(line + 9, "%d %31[^/]/%d/%d", &pt, codec, &rate, &ch);
            if (n >= 2 && pt >= 0 && pt <= 127 && strcasecmp(codec, "opus") == 0) {
                out->audios[cur_audio_idx].opus_pt = pt;
                if (rate == 16000 || rate == 48000) out->audios[cur_audio_idx].opus_rate = rate;
                out->audios[cur_audio_idx].opus_ch = (n >= 4 && (ch == 1 || ch == 2)) ? ch : ((rate == 16000) ? 1 : 2);
                if (cur_audio_idx == 0) {
                    out->opus_pt = pt;
                    if (rate == 16000 || rate == 48000) out->opus_rate = rate;
                }
            }
        } else if (starts_with(line, "a=candidate:")) {
            char comp[8] = "", proto[16] = "", ip[64] = "", typ[16] = "";
            int port = 0;
            unsigned long prio = 0;
            char found[32] = "";
            if (sscanf(line + 12, "%31s %7s %15s %lu %63s %d typ %15s",
                       found, comp, proto, &prio, ip, &port, typ) >= 7) {
                if (strcmp(comp, "1") == 0 && strcasecmp(proto, "udp") == 0 &&
                    port > 0 && port <= 65535 && strchr(ip, ':') == NULL &&
                    strcmp(ip, "0.0.0.0") != 0 && strncmp(ip, "127.", 4) != 0) {
                    int is_sr = (strcmp(typ, "srflx") == 0) ? 1 : 0;
                    int dup = 0;
                    for (int k = 0; k < out->cand_count; ++k) {
                        if (out->cands[k].port == (uint16_t)port && strcmp(out->cands[k].ip, ip) == 0) {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup && out->cand_count < WEBRTC_MAX_CANDS) {
                        int idx = out->cand_count++;
                        snprintf(out->cands[idx].ip, sizeof(out->cands[idx].ip), "%s", ip);
                        out->cands[idx].port = (uint16_t)port;
                        out->cands[idx].is_srflx = is_sr;
                    }
                    if (out->remote_ip[0] == '\0' || is_sr) {
                        snprintf(out->remote_ip, sizeof(out->remote_ip), "%s", ip);
                        out->remote_port = (uint16_t)port;
                    }
                }
            }
        }

        if (!eol) break;
        p = eol + 1;
    }

    int any_send = 0, any_recv = 0;
    for (int i = 0; i < out->audio_count; ++i) {
        if (out->audios[i].dir == WEBRTC_SENDRECV || out->audios[i].dir == WEBRTC_RECVONLY) any_send = 1;
        if (out->audios[i].dir == WEBRTC_SENDRECV || out->audios[i].dir == WEBRTC_SENDONLY) any_recv = 1;
    }
    if (any_send && any_recv) out->audio_dir = WEBRTC_SENDRECV;
    else if (any_send) out->audio_dir = WEBRTC_RECVONLY;
    else if (any_recv) out->audio_dir = WEBRTC_SENDONLY;
    else out->audio_dir = WEBRTC_INACTIVE;

    return (out->audio_count >= 1 && out->remote_ip[0] != '\0' && out->remote_port > 0 &&
            out->remote_ufrag[0] != '\0' && out->remote_pwd[0] != '\0') ? 0 : -1;
}

static int build_answer(const psn_webrtc_sdp_t *offer,
                               const char *local_ufrag,
                               const char *local_pwd,
                               const char *local_fp_colon,
                               const char *local_ip,
                               uint16_t local_port,
                               const char *pub_ip,
                               uint16_t pub_port,
                               uint32_t ssrc,
                               unsigned origin_version,
                               char *out,
                               size_t cap) {
    if (!offer || !local_ufrag || !local_pwd || !local_fp_colon || !out || cap < 512u) return -1;
    const char *lip = (local_ip && local_ip[0]) ? local_ip : "127.0.0.1";
    unsigned lport = local_port ? (unsigned)local_port : 50000u;
    char srflx_buf[160] = "";
    if (pub_ip && pub_ip[0] && pub_port > 0) {
        snprintf(srflx_buf, sizeof(srflx_buf),
                 "a=candidate:2 1 udp 1694498815 %s %u typ srflx raddr %s rport %u\r\n",
                 pub_ip, (unsigned)pub_port, lip, lport);
    }

    psn_webrtc_audio_sec_t fallback_sec;
    const psn_webrtc_audio_sec_t *secs = offer->audios;
    int n_secs = offer->audio_count;
    if (n_secs <= 0) {
        memset(&fallback_sec, 0, sizeof(fallback_sec));
        snprintf(fallback_sec.mid, sizeof(fallback_sec.mid), "%s", offer->audio_mid[0] ? offer->audio_mid : "0");
        fallback_sec.opus_pt = offer->opus_pt ? offer->opus_pt : 111;
        fallback_sec.opus_rate = (offer->opus_rate == 16000) ? 16000 : 48000;
        fallback_sec.dir = offer->audio_dir;
        secs = &fallback_sec;
        n_secs = 1;
    }

    int app_pos = offer->app_pos;
    if (app_pos < 0 || app_pos > n_secs) app_pos = n_secs;

    char bundle[320];
    size_t bpos = 0;
    bundle[0] = '\0';
    int bcnt = 0;
    for (int i = 0; i <= n_secs; ++i) {
        if (offer->has_app && i == app_pos) {
            bpos += (size_t)snprintf(bundle + bpos, sizeof(bundle) - bpos, "%s%s", bcnt++ ? " " : "", offer->app_mid);
        }
        if (i < n_secs) {
            bpos += (size_t)snprintf(bundle + bpos, sizeof(bundle) - bpos, "%s%s", bcnt++ ? " " : "", secs[i].mid);
        }
    }

    size_t pos = 0;
    int w = snprintf(out + pos, cap - pos,
                     "v=0\r\n"
                     "o=- %u %u IN IP4 127.0.0.1\r\n"
                     "s=-\r\n"
                     "t=0 0\r\n"
                     "a=group:BUNDLE %s\r\n"
                     "a=msid-semantic: WMS\r\n",
                     ssrc, origin_version, bundle);
    if (w <= 0 || (size_t)w >= cap - pos) return -1;
    pos += (size_t)w;

    char extmap_line[96] = "";
    if (offer->audio_level_ext_id >= 1 && offer->audio_level_ext_id <= 14) {
        snprintf(extmap_line, sizeof(extmap_line),
                 "a=extmap:%d urn:ietf:params:rtp-hdrext:ssrc-audio-level\r\n",
                 offer->audio_level_ext_id);
    }

    unsigned tx_idx = 0;
    int first_mline = 1;
    for (int i = 0; i <= n_secs; ++i) {
        if (offer->has_app && i == app_pos) {
            const char *app_media = offer->legacy_sctp ? "DTLS/SCTP 5000" : "UDP/DTLS/SCTP webrtc-datachannel";
            const char *app_port = offer->legacy_sctp ? "a=sctpmap:5000 webrtc-datachannel 16\r\n" : "a=sctp-port:5000\r\n";
            char acands[320] = "";
            if (first_mline) {
                snprintf(acands, sizeof(acands),
                         "a=candidate:1 1 udp 2130706431 %s %u typ host\r\n%s",
                         lip, lport, srflx_buf);
                first_mline = 0;
            }
            w = snprintf(out + pos, cap - pos,
                         "m=application 9 %s\r\n"
                         "c=IN IP4 0.0.0.0\r\n"
                         "a=ice-ufrag:%s\r\n"
                         "a=ice-pwd:%s\r\n"
                         "a=ice-options:trickle\r\n"
                         "a=fingerprint:sha-256 %s\r\n"
                         "a=setup:active\r\n"
                         "a=mid:%s\r\n"
                         "%s%s",
                         app_media, local_ufrag, local_pwd, local_fp_colon, offer->app_mid, app_port, acands);
            if (w <= 0 || (size_t)w >= cap - pos) return -1;
            pos += (size_t)w;
        }
        if (i >= n_secs) break;

        const psn_webrtc_audio_sec_t *as = &secs[i];
        const int orate = (as->opus_rate == 16000) ? 16000 : 48000;
        const int och = (as->opus_ch == 1 || as->opus_ch == 2) ? as->opus_ch : ((orate == 16000) ? 1 : 2);
        const int ptime = (orate == 16000) ? 40 : 20;
        const int opt = (as->opus_pt > 0 && as->opus_pt <= 127) ? as->opus_pt : 111;
        const char *ans_dir;
        switch (as->dir) {
            case WEBRTC_SENDRECV: ans_dir = "sendrecv"; break;
            case WEBRTC_RECVONLY: ans_dir = "sendonly"; break;
            case WEBRTC_SENDONLY: ans_dir = "recvonly"; break;
            default: ans_dir = "inactive"; break;
        }
        char sending_ssrc[256] = "";
        if (as->dir == WEBRTC_SENDRECV || as->dir == WEBRTC_RECVONLY) {
            uint32_t sec_ssrc = ssrc + tx_idx;
            unsigned uid_tail = 1u + tx_idx;
            tx_idx++;
            snprintf(sending_ssrc, sizeof(sending_ssrc),
                     "a=msid:- %08x-4153-4a20-81c3-c90dc28740%02x\r\n"
                     "a=ssrc:%u cname:webrtc-audio\r\n"
                     "a=ssrc:%u msid:- %08x-4153-4a20-81c3-c90dc28740%02x\r\n",
                     sec_ssrc, uid_tail, sec_ssrc, sec_ssrc, sec_ssrc, uid_tail);
        }
        char cands[320] = "";
        unsigned mport = 9u;
        if (first_mline) {
            mport = lport;
            snprintf(cands, sizeof(cands),
                     "a=candidate:1 1 udp 2130706431 %s %u typ host\r\n%s",
                     lip, lport, srflx_buf);
            first_mline = 0;
        }
        w = snprintf(out + pos, cap - pos,
                     "m=audio %u UDP/TLS/RTP/SAVPF %d\r\n"
                     "c=IN IP4 0.0.0.0\r\n"
                     "a=rtcp:%u IN IP4 0.0.0.0\r\n"
                     "a=ice-ufrag:%s\r\n"
                     "a=ice-pwd:%s\r\n"
                     "a=ice-options:trickle\r\n"
                     "a=fingerprint:sha-256 %s\r\n"
                     "a=setup:active\r\n"
                     "a=mid:%s\r\n"
                     "%s"
                     "a=%s\r\n"
                     "a=rtcp-mux\r\n"
                     "a=rtpmap:%d opus/%d/%d\r\n"
                     "a=ptime:%d\r\n"
                     "a=rtcp-fb:%d transport-cc\r\n"
                     "a=fmtp:%d minptime=10;stereo=0;useinbandfec=1\r\n"
                     "%s%s",
                     mport, opt,
                     mport,
                     local_ufrag, local_pwd, local_fp_colon,
                     as->mid, extmap_line, ans_dir,
                     opt, orate, och, ptime, opt, opt,
                     sending_ssrc, cands);
        if (w <= 0 || (size_t)w >= cap - pos) return -1;
        pos += (size_t)w;
    }
    return 0;
}

int psn_webrtc_build_answer(const psn_webrtc_sdp_t *offer,
                            const char *local_ufrag,
                            const char *local_pwd,
                            const char *local_fp_colon,
                            uint32_t ssrc,
                            char *out,
                            size_t cap) {
    return build_answer(offer, local_ufrag, local_pwd, local_fp_colon,
                                      "127.0.0.1", 50000u, NULL, 0, ssrc, 2u, out, cap);
}

static pthread_mutex_t g_rtc_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_rtc_api_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_rtc_tid;
static int g_rtc_running = 0;
static atomic_int g_rtc_stop = 0;
static atomic_int g_mic_gain_pct = 100;
static psn_webrtc_stats_t g_rtc_stats;
static char g_last_offer_summary[1600];
static char g_dc_rx_log[2048];
static int g_dc_rx_count = 0;
static atomic_int g_dc_remote_ready = 0;
static atomic_int g_sctp_state = 0;

#define SCTP_MAX_STREAMS 32
#define BRIDGE_MAX_PEERS 16
#define BRIDGE_MAX_PEER_DCS 16

typedef struct {
    int active;
    uint16_t sid;
    uint8_t chan_type;
    uint32_t reliability;
    int open_acked;
    int is_idx0;
    char label[112];
    char remote_peer[96];
    uint64_t last_open_ms;
    unsigned open_attempts;
} peer_dc_t;

#define SCTP_RTX_SLOTS 16
#define SCTP_RTX_MAX_LEN 1420

typedef struct {
    int used;
    uint32_t tsn;
    size_t len;
    uint64_t last_tx_ms;
    unsigned retries;
    uint8_t pkt[SCTP_RTX_MAX_LEN];
} sctp_rtx_t;

typedef struct {
    uint32_t local_tag, remote_tag;
    uint32_t next_tsn, last_in_order, open_tsn;
    uint16_t remote_port, remote_streams;
    uint32_t accepted_streams;
    uint16_t tx_ssn[SCTP_MAX_STREAMS];
    uint16_t next_even_sid;
    int open_sacked;
    unsigned open_attempts;
    uint64_t last_open_ms;
    uint64_t last_init_ms;
    unsigned init_attempts;
    int bridge_inited;
    int bridge_req_id;
    int table_seq;
    unsigned hello_tick;
    uint64_t last_tick_ms;
    peer_dc_t peer_dcs[BRIDGE_MAX_PEER_DCS];
    sctp_rtx_t *rtx;
    char *reasm;
    size_t reasm_len;
    size_t reasm_cap;
    int reasm_active;
} sctp_link_t;

static char g_bridge_own_peer[96];
static char g_bridge_account_id[32];
static char g_bridge_duid[160];
static char g_bridge_audio_mid[16];
static char g_bridge_msid[64];
static char g_bridge_remote_peers[BRIDGE_MAX_PEERS][96];
static int g_bridge_remote_count = 0;
static int g_bridge_sub_dirty = 0;
static char g_pending_offer_sdp[16384];
static int g_pending_offer_has_sdp = 0;
static int g_offer_update_pending = 0;
static atomic_int g_member_event_pending = 0;
static atomic_int g_dc_deleted_pending = 0;
static atomic_int g_rtc_need_reconnect = 0;
static atomic_int g_bridge_nudge = 0;

static void sctp_send_init(mbedtls_ssl_context *ssl, sctp_link_t *link);
static void sctp_handle_packet(mbedtls_ssl_context *ssl, const uint8_t *pkt, size_t len, sctp_link_t *link);
static void sctp_retry_open(mbedtls_ssl_context *ssl, sctp_link_t *link, uint64_t now);
static void sctp_rtx_tick(mbedtls_ssl_context *ssl, sctp_link_t *link, uint64_t now);
static void bridge_tick(mbedtls_ssl_context *ssl, sctp_link_t *link, uint64_t now, int can_receive);
static size_t rtcp_report(uint8_t *report,uint32_t ssrc,uint32_t rtp_ts,uint32_t packets,uint32_t octets,
                          const struct timeval *timestamp);
static OpusDecoder *g_peer_decs[WEBRTC_MAX_PEERS];
static uint64_t g_peer_last_rx_ms[WEBRTC_MAX_PEERS];

static void bridge_diag_reset(void) {
#ifdef PLNK_EMBEDDED
    int fd = open("/download0/plnk_bridge_diag.txt", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
#endif
}

static void bridge_diag_line(const char *line) {
#ifdef PLNK_EMBEDDED
    if (!line || !line[0]) return;
    int fd = open("/download0/plnk_bridge_diag.txt", O_CREAT | O_WRONLY | O_APPEND, 0644);
    if (fd >= 0) {
        char buf[384];
        int n = snprintf(buf, sizeof(buf), "%s\n", line);
        if (n > 0) (void)write(fd, buf, (size_t)((n < (int)sizeof(buf)) ? n : (int)sizeof(buf) - 1));
        close(fd);
    }
#else
    (void)line;
#endif
}

static void bridge_diag_sdp(const char *tag, const char *sdp) {
    if (!sdp) return;
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "--- SDP %s ---", tag ? tag : "?");
    bridge_diag_line(hdr);
    const char *p = sdp;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        char line[200];
        size_t cl = (llen < sizeof(line) - 1) ? llen : (sizeof(line) - 1);
        memcpy(line, p, cl);
        line[cl] = '\0';
        if (cl > 0 && line[cl - 1] == '\r') line[cl - 1] = '\0';
        if (starts_with(line, "m=") || starts_with(line, "a=mid:") ||
            starts_with(line, "a=rtpmap:") || starts_with(line, "a=fmtp:") ||
            starts_with(line, "a=extmap:") || starts_with(line, "a=ptime:") ||
            starts_with(line, "a=group:") || starts_with(line, "a=msid:") ||
            strcmp(line, "a=sendrecv") == 0 || strcmp(line, "a=recvonly") == 0 ||
            strcmp(line, "a=sendonly") == 0 || strcmp(line, "a=inactive") == 0) {
            bridge_diag_line(line);
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static void clear_all_audio_peers_locked(void) {
    for (int i = 0; i < WEBRTC_MAX_PEERS; ++i) {
        if (g_peer_decs[i]) {
            opus_decoder_destroy(g_peer_decs[i]);
            g_peer_decs[i] = NULL;
        }
        g_peer_last_rx_ms[i] = 0;
    }
    g_rtc_stats.peer_count = 0;
}

static void prune_audio_peers_locked(uint64_t now, int can_receive) {
    int i = 0;
    while (i < g_rtc_stats.peer_count) {
        uint64_t age = (now >= g_peer_last_rx_ms[i]) ? (now - g_peer_last_rx_ms[i]) : 0;
        if (age > 350u) {
            g_rtc_stats.peers[i].speaking = 0;
        }
        uint64_t expire_ms = can_receive ? 12000u : 1500u;
        if (g_peer_last_rx_ms[i] > 0 && age > expire_ms) {
            if (g_peer_decs[i]) {
                opus_decoder_destroy(g_peer_decs[i]);
                g_peer_decs[i] = NULL;
            }
            for (int j = i; j + 1 < g_rtc_stats.peer_count; ++j) {
                g_rtc_stats.peers[j] = g_rtc_stats.peers[j + 1];
                g_peer_decs[j] = g_peer_decs[j + 1];
                g_peer_last_rx_ms[j] = g_peer_last_rx_ms[j + 1];
            }
            g_rtc_stats.peer_count--;
            g_peer_decs[g_rtc_stats.peer_count] = NULL;
            g_peer_last_rx_ms[g_rtc_stats.peer_count] = 0;
            continue;
        }
        i++;
    }
}

static int find_or_add_peer_locked(uint32_t ssrc) {
    for (int i = 0; i < g_rtc_stats.peer_count; ++i) {
        if (g_rtc_stats.peers[i].ssrc == ssrc) return i;
    }
    if (g_rtc_stats.peer_count < WEBRTC_MAX_PEERS) {
        int idx = g_rtc_stats.peer_count++;
        g_rtc_stats.peers[idx].ssrc = ssrc;
        g_rtc_stats.peers[idx].vol_pct = 100;
        g_rtc_stats.peers[idx].muted = 0;
        g_rtc_stats.peers[idx].speaking = 0;
        int err = 0;
        g_peer_decs[idx] = opus_decoder_create(48000, 1, &err);
        return idx;
    }
    return -1;
}

static int16_t clamp_i16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

typedef struct {
    int sock_fd;
    struct sockaddr_in peer_sa;
    psn_webrtc_sdp_t offer;
    char local_ufrag[24];
    char local_pwd[40];
    char local_fp[128];
    char local_ip[64];
    uint16_t local_port;
    char pub_ip[64];
    uint16_t pub_port;
    uint32_t ssrc;
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    atomic_int answered;
    atomic_int media_format; /* payload type in the upper bits, offered direction in the low two */
    atomic_int tx_ssrc_count;
    atomic_int audio_level_ext_id;
    int pending_media_format;
    int pending_audio_count;
    int pending_tx_ssrc_count;
    int pending_audio_level_ext_id;
    unsigned origin_version;
    unsigned pending_origin_version;
} rtc_session_t;

static rtc_session_t *g_sess = NULL;

static int count_tx_ssrcs(const psn_webrtc_sdp_t *offer) {
    int n = 0;
    for (int i = 0; i < offer->audio_count; ++i) {
        if (offer->audios[i].dir == WEBRTC_SENDRECV || offer->audios[i].dir == WEBRTC_RECVONLY) {
            n++;
        }
    }
    if (n <= 0 && (offer->audio_dir == WEBRTC_SENDRECV || offer->audio_dir == WEBRTC_RECVONLY)) n = 1;
    if (n > 4) n = 4;
    return n;
}

static uint8_t pcm_audio_level_byte(const int16_t *pcm, size_t n, uint64_t now, uint64_t *last_voice_ms) {
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        int32_t v = pcm[i];
        sum += (uint64_t)(v * v);
    }
    uint64_t mean = n ? (sum / n) : 0;
    if (mean == 0u) return 0x7fu; /* V=0, -127 dBov (silencio real) */
    *last_voice_ms = now;
    int bits = 0;
    uint64_t tmp = mean;
    while (tmp > 1u) { tmp >>= 1; bits++; }
    int dbov = 90 - bits * 3;
    if (dbov < 0) dbov = 0;
    if (dbov > 42) dbov = 42;
    return (uint8_t)(0x80u | ((uint8_t)dbov & 0x7fu));
}

static int media_format(const psn_webrtc_sdp_t *offer) {
    return (offer->opus_pt << 2) | offer->audio_dir;
}

static void update_media_stats(int format) {
    const int direction = format & 3;
    g_rtc_stats.can_send = direction == WEBRTC_SENDRECV || direction == WEBRTC_RECVONLY;
    g_rtc_stats.can_receive = direction == WEBRTC_SENDRECV || direction == WEBRTC_SENDONLY;
}

static int urandom_cb(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t g = 0;
    if (fd >= 0) {
        g = read(fd, output, len);
        close(fd);
    }
    if (g <= 0) {
        uint64_t s = ((uint64_t)time(NULL) << 19) ^ (uint64_t)getpid();
        for (size_t i = 0; i < len; ++i) {
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            output[i] = (unsigned char)(s & 0xffu);
        }
        *olen = len;
        return 0;
    }
    *olen = (size_t)g;
    return 0;
}

static void random_alnum(char *dst, size_t len) {
    static const char al[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint8_t r[64];
    size_t dummy = 0;
    (void)urandom_cb(NULL, r, len, &dummy);
    for (size_t i = 0; i < len; ++i) dst[i] = al[r[i] % (sizeof(al) - 1)];
    dst[len] = '\0';
}

static int gen_ecdsa_cert(rtc_session_t *s, char *fp_out, size_t fp_cap) {
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_pk_init(&s->key);
    mbedtls_x509_crt_init(&s->cert);

    if (mbedtls_pk_setup(&s->key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0 ||
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(s->key),
                            mbedtls_ctr_drbg_random, &s->drbg) != 0) {
        mbedtls_x509write_crt_free(&crt);
        return -1;
    }

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &s->key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &s->key);
    (void)mbedtls_x509write_crt_set_subject_name(&crt, "CN=WebRTC");
    (void)mbedtls_x509write_crt_set_issuer_name(&crt, "CN=WebRTC");
    (void)mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20340101000000");

    uint8_t serial[8] = {1,2,3,4,5,6,7,8};
    (void)mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial));

    uint8_t der[2048];
    int dlen = mbedtls_x509write_crt_der(&crt, der, sizeof(der), mbedtls_ctr_drbg_random, &s->drbg);
    mbedtls_x509write_crt_free(&crt);
    if (dlen <= 0) return -1;

    const uint8_t *der_start = der + sizeof(der) - (size_t)dlen;
    if (mbedtls_x509_crt_parse_der(&s->cert, der_start, (size_t)dlen) != 0) return -1;

    uint8_t sha[32];
    mbedtls_sha256(der_start, (size_t)dlen, sha, 0);
    size_t pos = 0;
    for (int i = 0; i < 32 && pos + 4 < fp_cap; ++i) {
        pos += (size_t)snprintf(fp_out + pos, fp_cap - pos, "%s%02X", (i > 0) ? ":" : "", sha[i]);
    }
    return 0;
}

typedef struct {
    rtc_session_t *s;
    uint8_t rx_buf[2048];
    size_t rx_len;
} dtls_io_t;

static int dtls_send_cb(void *ctx, const unsigned char *buf, size_t len) {
    dtls_io_t *io = (dtls_io_t *)ctx;
    size_t off = 0;
    while (off + 13u <= len) {
        size_t rlen = 13u + (size_t)((buf[off + 11] << 8) | buf[off + 12]);
        if (off + rlen > len) break;
        ssize_t w = sendto(io->s->sock_fd, buf + off, rlen, 0,
                           (const struct sockaddr *)&io->s->peer_sa, sizeof(io->s->peer_sa));
        if (w < 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
        off += rlen;
    }
    if (off < len) {
        ssize_t w = sendto(io->s->sock_fd, buf + off, len - off, 0,
                           (const struct sockaddr *)&io->s->peer_sa, sizeof(io->s->peer_sa));
        if (w < 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return (int)len;
}

static int dtls_recv_cb(void *ctx, unsigned char *buf, size_t len) {
    dtls_io_t *io = (dtls_io_t *)ctx;
    if (io->rx_len > 0) {
        size_t n = (io->rx_len < len) ? io->rx_len : len;
        memcpy(buf, io->rx_buf, n);
        io->rx_len = 0;
        return (int)n;
    }
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    for (int tries = 0; tries < 8; ++tries) {
        uint8_t tmp[2048];
        ssize_t r = recvfrom(io->s->sock_fd, tmp, sizeof(tmp), 0, (struct sockaddr *)&from, &flen);
        if (r < 0) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        if (psn_stun_is_packet(tmp, (size_t)r)) {
            if (tmp[0] == 0x00 && tmp[1] == 0x01) {
                uint8_t sresp[96];
                size_t srlen = psn_stun_build_binding_resp(tmp + 8, from.sin_addr.s_addr,
                                                           from.sin_port, io->s->local_pwd,
                                                           sresp, sizeof(sresp));
                if (srlen > 0) {
                    (void)sendto(io->s->sock_fd, sresp, srlen, 0, (const struct sockaddr *)&from, flen);
                }
            }
            continue;
        }
        if (r > 0 && tmp[0] >= 20u && tmp[0] <= 63u) {
            size_t n = ((size_t)r < len) ? (size_t)r : len;
            memcpy(buf, tmp, n);
            return (int)n;
        }
    }
    return MBEDTLS_ERR_SSL_WANT_READ;
}

typedef struct {
    int have_secret;
    unsigned char secret[48];
    size_t secret_len;
    unsigned char randbytes[64];
    mbedtls_tls_prf_types prf_type;
} dtls_export_t;

static void dtls_export_keys_cb(void *p_expkey,
                                mbedtls_ssl_key_export_type type,
                                const unsigned char *secret,
                                size_t secret_len,
                                const unsigned char client_random[32],
                                const unsigned char server_random[32],
                                mbedtls_tls_prf_types tls_prf_type) {
    dtls_export_t *e = (dtls_export_t *)p_expkey;
    if (type == MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET && secret_len <= sizeof(e->secret)) {
        memcpy(e->secret, secret, secret_len);
        e->secret_len = secret_len;
        memcpy(e->randbytes, client_random, 32);
        memcpy(e->randbytes + 32, server_random, 32);
        e->prf_type = tls_prf_type;
        e->have_secret = 1;
    }
}

static uint64_t now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static void dtls_dbg_cb(void *ctx, int level, const char *file, int line, const char *str) {
    (void)ctx; (void)file; (void)line;
    if (level <= 3) net_log_printf("[dtls] %s", str);
}

static void *webrtc_thread(void *arg) {
    rtc_session_t *s = (rtc_session_t *)arg;

    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 8000;
    (void)setsockopt(s->sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    /* 1. ICE / STUN connectivity check (espera hasta 8s a que Sony procese Answer) */
    pthread_mutex_lock(&g_rtc_lock);
    g_rtc_stats.state = WEBRTC_STATE_ICE;
    pthread_mutex_unlock(&g_rtc_lock);
    RTC_EVENT("rtc_state", WEBRTC_STATE_ICE);

    for (int c = 0; c < s->offer.cand_count; ++c) {
        net_log_printf("[webrtc] cand[%d]: %s:%u (srflx=%d)",
                       c, s->offer.cands[c].ip, (unsigned)s->offer.cands[c].port,
                       s->offer.cands[c].is_srflx);
    }
    net_log_printf("[webrtc] rufrag='%s' rpwd='%s' lufrag='%s' lport=%u",
                   s->offer.remote_ufrag, s->offer.remote_pwd, s->local_ufrag,
                   (unsigned)s->local_port);

    char uname[128];
    snprintf(uname, sizeof(uname), "%s:%s", s->offer.remote_ufrag, s->local_ufrag);
    uint8_t txn[12];
    size_t dummy = 0;
    (void)urandom_cb(NULL, txn, sizeof(txn), &dummy);

    uint8_t stun_req[160];
    size_t req_len = psn_stun_build_binding_req(txn, uname, s->offer.remote_pwd,
                                                0x123456789abcdef0ULL, stun_req, sizeof(stun_req));

    /* Esperar a que sendAnswer termine (max 3s) antes de enviar STUN */
    for (int w = 0; w < 300 && !s->answered && !g_rtc_stop; ++w) {
        usleep(10000u);
    }
    /* Quitar stun_req_hex verbose */

    /* Drenar cualquier respuesta STUN rezagada de servidores srflx antes de iniciar ICE contra Sony */
    {
        uint8_t drain[512];
        while (recvfrom(s->sock_fd, drain, sizeof(drain), MSG_DONTWAIT, NULL, NULL) > 0) {}
    }

    int ice_ok = 0;
    for (int i = 0; i < 80 && !g_rtc_stop && !ice_ok; ++i) {
        for (int c = 0; c < s->offer.cand_count; ++c) {
            struct sockaddr_in csa;
            memset(&csa, 0, sizeof(csa));
            csa.sin_family = AF_INET;
            csa.sin_port = htons(s->offer.cands[c].port);
            if (inet_pton(AF_INET, s->offer.cands[c].ip, &csa.sin_addr) != 1) continue;
            ssize_t sw = sendto(s->sock_fd, stun_req, req_len, 0,
                                (const struct sockaddr *)&csa, sizeof(csa));
            if (i == 0) {
                net_log_printf("[webrtc] STUN tx cand[%d]=%s:%u rc=%zd err=%d len=%zu",
                               c, s->offer.cands[c].ip, (unsigned)s->offer.cands[c].port,
                               sw, (sw < 0) ? errno : 0, req_len);
            }
        }
        for (int w = 0; w < 5 && !g_rtc_stop; ++w) {
            uint8_t rx[512];
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            ssize_t r = recvfrom(s->sock_fd, rx, sizeof(rx), 0, (struct sockaddr *)&from, &flen);
            if (r >= 20 && psn_stun_is_packet(rx, (size_t)r)) {
                uint16_t mtype = (uint16_t)((rx[0] << 8) | rx[1]);
                uint16_t fport = ntohs(from.sin_port);
                char fip[64] = "";
                inet_ntop(AF_INET, &from.sin_addr, fip, sizeof(fip));
                if (mtype == 0x0101u && (memcmp(rx + 8, txn, 12) != 0 || fport == 19302u || fport == 3478u)) {
                    net_log_printf("[webrtc] Ignorando STUN srflx rezagado de %s:%u", fip, (unsigned)fport);
                    continue;
                }
                net_log_printf("[webrtc] STUN rx from=%s:%u mtype=0x%04x len=%zd",
                               fip, (unsigned)fport, (unsigned)mtype, r);
                if (mtype == 0x0101u) {
                    s->peer_sa = from;
                    pthread_mutex_lock(&g_rtc_lock);
                    inet_ntop(AF_INET, &from.sin_addr, g_rtc_stats.remote_ip, sizeof(g_rtc_stats.remote_ip));
                    g_rtc_stats.remote_port = ntohs(from.sin_port);
                    pthread_mutex_unlock(&g_rtc_lock);
                    net_log_printf("[webrtc] ICE/STUN OK -> %s:%u",
                                   g_rtc_stats.remote_ip, (unsigned)g_rtc_stats.remote_port);
                    ice_ok = 1;
                    break;
                } else if (mtype == 0x0001u) {
                    /* Log primer atributo USERNAME (0x0006) si existe */
                    size_t p = 20;
                    while (p + 4 <= (size_t)r) {
                        uint16_t at = (uint16_t)((rx[p] << 8) | rx[p + 1]);
                        uint16_t al = (uint16_t)((rx[p + 2] << 8) | rx[p + 3]);
                        if (at == 0x0006u && p + 4 + al <= (size_t)r && al < 96u) {
                            char un[96];
                            memcpy(un, rx + p + 4, al);
                            un[al] = '\0';
                            net_log_printf("[webrtc] peer STUN USERNAME='%s'", un);
                            break;
                        }
                        p += 4 + ((al + 3u) & ~3u);
                    }
                    uint8_t sr[96];
                    size_t sl = psn_stun_build_binding_resp(rx + 8, from.sin_addr.s_addr,
                                                            from.sin_port, s->local_pwd, sr, sizeof(sr));
                    ssize_t sw = (sl > 0) ? sendto(s->sock_fd, sr, sl, 0, (const struct sockaddr *)&from, flen) : -1;
                    net_log_printf("[webrtc] STUN tx resp len=%zu rc=%zd", sl, sw);
                    s->peer_sa = from;
                    pthread_mutex_lock(&g_rtc_lock);
                    inet_ntop(AF_INET, &from.sin_addr, g_rtc_stats.remote_ip, sizeof(g_rtc_stats.remote_ip));
                    g_rtc_stats.remote_port = ntohs(from.sin_port);
                    pthread_mutex_unlock(&g_rtc_lock);
                    ice_ok = 1;
                    break;
                }
            } else if (r > 0) {
                net_log_printf("[webrtc] ICE rx non-stun b0=0x%02x len=%zd", rx[0], r);
            }
        }
    }

    if (!ice_ok || g_rtc_stop) {
        pthread_mutex_lock(&g_rtc_lock);
        g_rtc_stats.state = WEBRTC_STATE_ERROR;
        snprintf(g_rtc_stats.last_error, sizeof(g_rtc_stats.last_error), "ICE/STUN timeout");
        pthread_mutex_unlock(&g_rtc_lock);
        if (!g_rtc_stop) atomic_store(&g_rtc_need_reconnect, 1);
        RTC_EVENT("rtc_state", WEBRTC_STATE_ERROR);
        psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
        return NULL;
    }

    /* 2. DTLS-SRTP Handshake */
    pthread_mutex_lock(&g_rtc_lock);
    g_rtc_stats.state = WEBRTC_STATE_DTLS;
    pthread_mutex_unlock(&g_rtc_lock);
    RTC_EVENT("rtc_state", WEBRTC_STATE_DTLS);

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_timing_delay_context timer;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);

    static const mbedtls_ssl_srtp_profile profiles[] = {
        MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
        MBEDTLS_TLS_SRTP_UNSET
    };
    uint8_t key_mat[60];
    int key_mat_ok = 0;

    if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        goto dtls_fail;
    }
    static const int webrtc_cs[] = {
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
        0
    };
    mbedtls_ssl_conf_ciphersuites(&conf, webrtc_cs);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &s->drbg);
    mbedtls_ssl_conf_dbg(&conf, dtls_dbg_cb, NULL);
    mbedtls_debug_set_threshold(1);
    (void)mbedtls_ssl_conf_own_cert(&conf, &s->cert, &s->key);
    (void)mbedtls_ssl_conf_dtls_srtp_protection_profiles(&conf, profiles);

    if (mbedtls_ssl_setup(&ssl, &conf) != 0) goto dtls_fail;

    dtls_io_t io;
    dtls_export_t exp;
    memset(&io, 0, sizeof(io));
    memset(&exp, 0, sizeof(exp));
    io.s = s;
    mbedtls_ssl_set_bio(&ssl, &io, dtls_send_cb, dtls_recv_cb, NULL);
    mbedtls_ssl_set_timer_cb(&ssl, &timer, mbedtls_timing_set_delay, mbedtls_timing_get_delay);
    mbedtls_ssl_set_export_keys_cb(&ssl, dtls_export_keys_cb, &exp);

    for (int step = 0; step < 500 && !g_rtc_stop; ++step) {
        int rc = mbedtls_ssl_handshake(&ssl);
        if (step == 0 || rc != MBEDTLS_ERR_SSL_WANT_READ) {
            net_log_printf("[webrtc] DTLS step=%d rc=-0x%x", step, (rc < 0) ? (unsigned)(-rc) : 0u);
        }
        if (rc == 0) {
            mbedtls_dtls_srtp_info info;
            mbedtls_ssl_get_dtls_srtp_negotiation_result(&ssl, &info);
            net_log_printf("[webrtc] DTLS OK profile=%d have_secret=%d",
                           (int)info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile), exp.have_secret);
            if (info.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile) == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80) {
                key_mat_ok = 1;
            }
            break;
        }
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            pthread_mutex_lock(&g_rtc_lock);
            snprintf(g_rtc_stats.last_error, sizeof(g_rtc_stats.last_error), "DTLS=-0x%x", (unsigned)(-rc));
            pthread_mutex_unlock(&g_rtc_lock);
            break;
        }
        usleep(3000u);
    }

    if (key_mat_ok && exp.have_secret) {
        if (mbedtls_ssl_tls_prf(exp.prf_type, exp.secret, exp.secret_len,
                                "EXTRACTOR-dtls_srtp", exp.randbytes, 64,
                                key_mat, sizeof(key_mat)) != 0) {
            key_mat_ok = 0;
        }
    } else {
        key_mat_ok = 0;
    }

dtls_fail:
    if (!key_mat_ok) {
        net_log_printf("[webrtc] DTLS FAIL err='%s' have_secret=%d",
                       g_rtc_stats.last_error, exp.have_secret);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ssl_free(&ssl);
        pthread_mutex_lock(&g_rtc_lock);
        g_rtc_stats.state = WEBRTC_STATE_ERROR;
        if (!g_rtc_stats.last_error[0]) {
            snprintf(g_rtc_stats.last_error, sizeof(g_rtc_stats.last_error), "DTLS-SRTP handshake fallo");
        }
        pthread_mutex_unlock(&g_rtc_lock);
        if (!g_rtc_stop) atomic_store(&g_rtc_need_reconnect, 1);
        RTC_EVENT("rtc_state", WEBRTC_STATE_ERROR);
        psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
        return NULL;
    }

    psn_srtp_ctx_t srtp;
    if (psn_srtp_init(&srtp, key_mat, 1) != 0) {
        mbedtls_ssl_config_free(&conf);
        mbedtls_ssl_free(&ssl);
        return NULL;
    }

    int err = 0;
    int enc_rate = (s->offer.opus_rate == 16000) ? 16000 : 48000;
    /* OPUS_APPLICATION_RESTRICTED_LOWDELAY forces CELT mode matching Sony's codec="CELT" */
    OpusEncoder *enc = opus_encoder_create(enc_rate, 1, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
    OpusDecoder *dec = opus_decoder_create(48000, 1, &err);
    if (enc) {
        (void)opus_encoder_ctl(enc, OPUS_SET_BITRATE(28000));
        (void)opus_encoder_ctl(enc, OPUS_SET_VBR(1));
        (void)opus_encoder_ctl(enc, OPUS_SET_VBR_CONSTRAINT(1));
        (void)opus_encoder_ctl(enc, OPUS_SET_DTX(0));
        (void)opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
        (void)opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
        (void)opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(5));
        (void)opus_encoder_ctl(enc, OPUS_SET_BANDWIDTH((enc_rate == 48000) ? OPUS_BANDWIDTH_FULLBAND : OPUS_BANDWIDTH_WIDEBAND));
    }

    pthread_mutex_lock(&g_rtc_lock);
    g_rtc_stats.state = WEBRTC_STATE_CONNECTED;
    g_rtc_stats.last_error[0] = '\0';
    pthread_mutex_unlock(&g_rtc_lock);
    RTC_EVENT("rtc_state", WEBRTC_STATE_CONNECTED);
    g_sctp_state = 0;
    sctp_link_t sctp;
    memset(&sctp, 0, sizeof(sctp));
    sctp.local_tag = s->ssrc ^ 0x53435450u;
    if (!sctp.local_tag) sctp.local_tag = 1u;
    sctp.remote_port = s->offer.remote_sctp_port;
    sctp.next_tsn = 1u;
    sctp.next_even_sid = 2u;
    sctp.rtx = (sctp_rtx_t *)calloc(SCTP_RTX_SLOTS, sizeof(sctp_rtx_t));
    sctp.reasm_cap = 16384u;
    sctp.reasm = (char *)malloc(sctp.reasm_cap);
    if (s->offer.has_app) sctp_send_init(&ssl,&sctp);
    {
        char dline[160];
        snprintf(dline, sizeof(dline), "[RTC] connected %s:%u enc_rate=%d pt=%d tx_ssrcs=%d ext_id=%d",
                 s->offer.remote_ip, (unsigned)s->offer.remote_port, enc_rate, s->offer.opus_pt,
                 atomic_load(&s->tx_ssrc_count), atomic_load(&s->audio_level_ext_id));
        bridge_diag_line(dline);
    }
    net_log_printf("[webrtc] Conectado a %s:%u (DTLS-SRTP + Opus %dk)",
                   s->offer.remote_ip, (unsigned)s->offer.remote_port, enc_rate / 1000);

    uint16_t rtp_seq = 1;
    uint32_t rtp_ts = (enc_rate == 16000) ? 640u : 960u;
    uint32_t sent_packets=0, sent_octets=0;
    uint64_t next_tx_ms = now_ms();
    uint64_t last_stun_ms = next_tx_ms;
    uint64_t last_diag_ms = next_tx_ms;
    uint64_t last_peer_rx_ms = next_tx_ms;
    uint64_t last_voice_ms = next_tx_ms;
    uint32_t consec_tx_err = 0;
    const size_t mic_need = (enc_rate == 16000) ? 1920u : 960u;
    const uint64_t tx_step_ms = (enc_rate == 16000) ? 40u : 20u;
    int16_t mic_acc[1920];
    size_t mic_acc_len = 0;
    int16_t sb_q[8192];
    uint32_t sb_q_r = 0, sb_q_w = 0;
    uint64_t last_rx_spk_ms = 0;
    int32_t max_tx_peak = 0;
    uint8_t last_audio_lvl = 127u;
    int last_elen = 0;

    while (!g_rtc_stop) {
        const int format = atomic_load(&s->media_format);
        const int direction = format & 3;
        const int payload_type = format >> 2;
        const int can_send = direction == WEBRTC_SENDRECV || direction == WEBRTC_RECVONLY;
        const int can_receive = direction == WEBRTC_SENDRECV || direction == WEBRTC_SENDONLY;
        const int tx_ssrcs = atomic_load(&s->tx_ssrc_count);
        const int ext_id = atomic_load(&s->audio_level_ext_id);
        if (!can_send) mic_acc_len = 0;
        uint8_t rx[2048];
        struct sockaddr_in from;
        for (int burst = 0; burst < 16 && !g_rtc_stop; ++burst) {
            socklen_t flen = sizeof(from);
            ssize_t r = recvfrom(s->sock_fd, rx, sizeof(rx), MSG_DONTWAIT, (struct sockaddr *)&from, &flen);
            if (r <= 0) break;
            last_peer_rx_ms = now_ms();
            pthread_mutex_lock(&g_rtc_lock);
            g_rtc_stats.rx_udp++;
            g_rtc_stats.last_rx_b0 = rx[0];
            g_rtc_stats.last_rx_pt = (r > 1) ? (uint8_t)(rx[1] & 0x7fu) : 0;
            g_rtc_stats.last_rx_len = (uint16_t)r;
            pthread_mutex_unlock(&g_rtc_lock);
            if (psn_stun_is_packet(rx, (size_t)r)) {
                pthread_mutex_lock(&g_rtc_lock);
                g_rtc_stats.rx_stun++;
                pthread_mutex_unlock(&g_rtc_lock);
                if (rx[0] == 0x00 && rx[1] == 0x01) {
                    uint8_t sr[96];
                    size_t sl = psn_stun_build_binding_resp(rx + 8, from.sin_addr.s_addr,
                                                            from.sin_port, s->local_pwd, sr, sizeof(sr));
                    if (sl > 0) (void)sendto(s->sock_fd, sr, sl, 0, (const struct sockaddr *)&from, flen);
                }
            } else if (rx[0] >= 20u && rx[0] <= 63u) {
                /* DTLS packet (SCTP DataChannel) */
                if ((size_t)r <= sizeof(io.rx_buf)) {
                    memcpy(io.rx_buf, rx, (size_t)r);
                    io.rx_len = (size_t)r;
                    uint8_t sctp_in[2048];
                    int sread = mbedtls_ssl_read(&ssl, sctp_in, sizeof(sctp_in));
                    if (sread > 0) {
                        sctp_handle_packet(&ssl, sctp_in, (size_t)sread, &sctp);
                    } else if (sread == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ||
                               (sread < 0 && sread != MBEDTLS_ERR_SSL_WANT_READ && sread != MBEDTLS_ERR_SSL_WANT_WRITE)) {
                        net_log_printf("[webrtc] DTLS cerrado por peer (rc=-0x%x) -> reconectar", (unsigned)(-sread));
                        atomic_store(&g_rtc_need_reconnect, 1);
                    } else if (g_sctp_state < 1) {
                        g_sctp_state = -1;
                    }
                }
            } else if (r >= 2 && rx[0] >= 128u && rx[0] <= 191u) {
                uint8_t pt = rx[1] & 0x7fu;
                if (rx[1]>=192u && rx[1]<=223u) { /* RFC 5761 RTCP packet-type range */
                    pthread_mutex_lock(&g_rtc_lock);
                    g_rtc_stats.rx_rtcp++;
                    pthread_mutex_unlock(&g_rtc_lock);
                } else { /* RTP */
                    pthread_mutex_lock(&g_rtc_lock);
                    g_rtc_stats.rx_rtp++;
                    pthread_mutex_unlock(&g_rtc_lock);
                    if (!can_receive || (pt != payload_type && pt != 111u)) continue;
                    uint8_t plain[1500];
                    size_t plen = 0;
                    if (psn_srtp_unprotect(&srtp, rx, (size_t)r, plain, sizeof(plain), &plen) == 0 && plen > 12u) {
                        uint8_t cc = plain[0] & 0x0fu;
                        size_t hlen = 12u + (size_t)cc * 4u;
                        if (plain[0] & 0x10u && hlen + 4u <= plen) {
                            uint16_t ew = (uint16_t)((plain[hlen + 2] << 8) | plain[hlen + 3]);
                            hlen += 4u + (size_t)ew * 4u;
                        }
                        if (hlen < plen) {
                            uint32_t rssrc = ((uint32_t)plain[8] << 24) | ((uint32_t)plain[9] << 16) |
                                             ((uint32_t)plain[10] << 8) | (uint32_t)plain[11];
                            pthread_mutex_lock(&g_rtc_lock);
                            int pidx = find_or_add_peer_locked(rssrc);
                            OpusDecoder *pdec = (pidx >= 0 && g_peer_decs[pidx]) ? g_peer_decs[pidx] : dec;
                            int pvol = (pidx >= 0) ? g_rtc_stats.peers[pidx].vol_pct : 100;
                            int pmute = (pidx >= 0) ? g_rtc_stats.peers[pidx].muted : 0;
                            pthread_mutex_unlock(&g_rtc_lock);

                            if (pdec) {
                                int16_t pcm48[2880]; /* hasta 60 ms @ 48 kHz */
                                int dec_n = opus_decode(pdec, plain + hlen, (opus_int32)(plen - hlen), pcm48, 2880, 0);
                                if (dec_n > 0) {
                                    pthread_mutex_lock(&g_rtc_lock);
                                    g_rtc_stats.rx_decoded++;
                                    pthread_mutex_unlock(&g_rtc_lock);
                                    int32_t pk = 0;
                                    for (int i = 0; i < dec_n; ++i) {
                                        int32_t v = pcm48[i];
                                        int32_t a = (v < 0) ? -v : v;
                                        if (a > pk) pk = a;
                                        if (pmute) {
                                            pcm48[i] = 0;
                                        } else if (pvol != 100) {
                                            pcm48[i] = clamp_i16((v * pvol) / 100);
                                        }
                                    }
                                    if (pidx >= 0) {
                                        pthread_mutex_lock(&g_rtc_lock);
                                        g_peer_last_rx_ms[pidx] = now_ms();
                                        g_rtc_stats.peers[pidx].speaking = (!pmute && pk > 450) ? 1 : 0;
                                        pthread_mutex_unlock(&g_rtc_lock);
                                    }
                                    if (!pmute) {
                                        uint32_t sb_avail = sb_q_w - sb_q_r;
                                        if (sb_avail > 0u) {
                                            size_t mn = ((size_t)dec_n < (size_t)sb_avail) ? (size_t)dec_n : (size_t)sb_avail;
                                            for (size_t si = 0; si < mn; ++si) {
                                                pcm48[si] = clamp_i16((int32_t)pcm48[si] + (int32_t)sb_q[(sb_q_r + (uint32_t)si) & 8191u]);
                                            }
                                            sb_q_r += (uint32_t)mn;
                                        }
                                        last_rx_spk_ms = now_ms();
                                        (void)ps5_audio_write_spk(pcm48, (size_t)dec_n);
                                    }
                                } else {
                                    pthread_mutex_lock(&g_rtc_lock);
                                    g_rtc_stats.rx_opus_err++;
                                    uint64_t oe = g_rtc_stats.rx_opus_err;
                                    pthread_mutex_unlock(&g_rtc_lock);
                                    if (oe <= 5u) {
                                        net_log_printf("[webrtc] opus_decode FAIL err=%d plen=%zu hlen=%zu", dec_n, plen, hlen);
                                    }
                                }
                            }
                        }
                        pthread_mutex_lock(&g_rtc_lock);
                        g_rtc_stats.rx_packets++;
                        pthread_mutex_unlock(&g_rtc_lock);
                    } else {
                        pthread_mutex_lock(&g_rtc_lock);
                        g_rtc_stats.rx_srtp_err++;
                        uint64_t se = g_rtc_stats.rx_srtp_err;
                        pthread_mutex_unlock(&g_rtc_lock);
                        if (se <= 5u) {
                            net_log_printf("[webrtc] SRTP unprotect FAIL len=%zd b0=0x%02x pt=%u", r, rx[0], (unsigned)pt);
                        }
                    }
                }
            }
        }

        uint64_t tnow = now_ms();
        /* Continuously drain microphone samples so TX tracks the real 48 kHz hardware clock with zero silence gaps */
        if (can_send && mic_acc_len < mic_need) {
            size_t got = ps5_audio_read_mic(mic_acc + mic_acc_len, mic_need - mic_acc_len);
            mic_acc_len += got;
        }
        const int have_real_frame = (can_send && enc && mic_acc_len >= mic_need);
        const int need_keepalive = (can_send && enc && !have_real_frame && tnow >= next_tx_ms + 80u);
        if (have_real_frame || need_keepalive) {
            next_tx_ms = tnow + tx_step_ms;
            if (need_keepalive && mic_acc_len < mic_need) {
                memset(mic_acc + mic_acc_len, 0, (mic_need - mic_acc_len) * sizeof(int16_t));
            }
            {
                int mg = g_mic_gain_pct;
                for (size_t i = 0; i < mic_need; ++i) {
                    if (mg != 100) mic_acc[i] = clamp_i16(((int32_t)mic_acc[i] * mg) / 100);
                }
                /* Real-time Voice Changer DSP + Soundboard TX mix */
                psn_voice_fx_process_mic(mic_acc, mic_need);
                {
                    int16_t sb_tmp[1920];
                    int want_mon = 0;
                    size_t safe_need = (mic_need <= 1920u) ? mic_need : 1920u;
                    int preview=psn_voice_fx_get_preview();
                    int16_t monitor[1920];
                    if (preview) memcpy(monitor,mic_acc,safe_need*sizeof(*monitor));
                    int sound=psn_soundboard_mix(mic_acc,sb_tmp,safe_need,&want_mon) && want_mon;
                    if (preview || sound) {
                        uint32_t used = sb_q_w - sb_q_r;
                        if (used > 4800u) sb_q_r = sb_q_w - 1920u; /* keep <100ms latency */
                        for (size_t si = 0; si < safe_need; ++si) {
                            sb_q[sb_q_w & 8191u] = clamp_i16((preview ? monitor[si] : 0) +
                                                              (sound ? sb_tmp[si] : 0));
                            sb_q_w++;
                        }
                    }
                    /* If no remote RX drained sb_q recently (peer silent / DTX), flush smoothly to speaker */
                    uint32_t q_used = sb_q_w - sb_q_r;
                    if (q_used >= 960u && (last_rx_spk_ms == 0u || (tnow - last_rx_spk_ms) >= 30u)) {
                        size_t drain = (q_used > 1920u) ? 1920u : (size_t)q_used;
                        for (size_t si = 0; si < drain; ++si) {
                            sb_tmp[si] = sb_q[(sb_q_r + (uint32_t)si) & 8191u];
                        }
                        sb_q_r += (uint32_t)drain;
                        (void)ps5_audio_write_spk(sb_tmp, drain);
                    }
                }
                for (size_t i = 0; i < mic_need; ++i) {
                    int32_t av = (mic_acc[i] < 0) ? -mic_acc[i] : mic_acc[i];
                    if (av > max_tx_peak) max_tx_peak = av;
                }
                uint8_t audio_lvl = pcm_audio_level_byte(mic_acc, mic_need, tnow, &last_voice_ms);
                last_audio_lvl = audio_lvl;
                uint8_t rtp[528];
                size_t hdr_len = 12u;
                if (ext_id >= 1 && ext_id <= 14) {
                    rtp[0] = 0x90u; /* V=2, X=1 (RFC 5285 one-byte header ext) */
                    rtp[12] = 0xBEu; rtp[13] = 0xDEu;
                    rtp[14] = 0x00u; rtp[15] = 0x01u;
                    rtp[16] = (uint8_t)((ext_id << 4) | 0u);
                    rtp[17] = audio_lvl;
                    rtp[18] = 0x00u; rtp[19] = 0x00u;
                    hdr_len = 20u;
                } else {
                    rtp[0] = 0x80u;
                }
                rtp[1] = (uint8_t)((payload_type & 0x7fu) | ((rtp_seq == 1u) ? 0x80u : 0u));
                rtp[2] = (uint8_t)(rtp_seq >> 8);
                rtp[3] = (uint8_t)(rtp_seq & 0xffu);
                rtp[4] = (uint8_t)(rtp_ts >> 24);
                rtp[5] = (uint8_t)((rtp_ts >> 16) & 0xffu);
                rtp[6] = (uint8_t)((rtp_ts >> 8) & 0xffu);
                rtp[7] = (uint8_t)(rtp_ts & 0xffu);

                int elen = 0;
                if (enc_rate == 48000) {
                    elen = opus_encode(enc, mic_acc, 960, rtp + hdr_len, (opus_int32)(sizeof(rtp) - hdr_len - 16u));
                } else {
                    int16_t pcm16[640];
                    for (int i = 0; i < 640; ++i) {
                        int32_t sum = (int32_t)mic_acc[i * 3] + mic_acc[i * 3 + 1] + mic_acc[i * 3 + 2];
                        pcm16[i] = (int16_t)(sum / 3);
                    }
                    elen = opus_encode(enc, pcm16, 640, rtp + hdr_len, (opus_int32)(sizeof(rtp) - hdr_len - 16u));
                }
                mic_acc_len = 0;
                if (elen > 0) {
                    last_elen = elen;
                    int n_out = (tx_ssrcs > 0 && tx_ssrcs <= 4) ? tx_ssrcs : 1;
                    for (int u = 0; u < n_out; ++u) {
                        uint32_t cur_ssrc = s->ssrc + (uint32_t)u;
                        rtp[8]  = (uint8_t)(cur_ssrc >> 24);
                        rtp[9]  = (uint8_t)((cur_ssrc >> 16) & 0xffu);
                        rtp[10] = (uint8_t)((cur_ssrc >> 8) & 0xffu);
                        rtp[11] = (uint8_t)(cur_ssrc & 0xffu);
                        uint8_t srtp_pkt[560];
                        size_t slen = 0;
                        if (psn_srtp_protect(&srtp, rtp, hdr_len + (size_t)elen, srtp_pkt, sizeof(srtp_pkt), &slen) == 0) {
                            ssize_t sent = sendto(s->sock_fd, srtp_pkt, slen, 0,
                                         (const struct sockaddr *)&s->peer_sa, sizeof(s->peer_sa));
                            pthread_mutex_lock(&g_rtc_lock);
                            if (sent == (ssize_t)slen) {
                                consec_tx_err = 0;
                                if (u == 0) {
                                    g_rtc_stats.tx_packets++;
                                    sent_packets++;
                                    sent_octets += (uint32_t)elen;
                                }
                            } else {
                                g_rtc_stats.tx_errors++;
                                consec_tx_err++;
                            }
                            pthread_mutex_unlock(&g_rtc_lock);
                        }
                    }
                }
                rtp_seq++;
                rtp_ts += (enc_rate == 16000) ? 640u : 960u;
            }
        }

        if (tnow - last_stun_ms >= 1000u) {
            last_stun_ms = tnow;
            (void)sendto(s->sock_fd, stun_req, req_len, 0,
                         (const struct sockaddr *)&s->peer_sa, sizeof(s->peer_sa));
            int n_out = (tx_ssrcs > 0 && tx_ssrcs <= 4) ? tx_ssrcs : 1;
            struct timeval wall={0};
            (void)gettimeofday(&wall,NULL);
            for (int u = 0; u < n_out; ++u) {
                uint8_t report[64], srtcp[80];
                size_t report_len=rtcp_report(report,s->ssrc + (uint32_t)u,rtp_ts,sent_packets,sent_octets,&wall);
                size_t rtclen=0;
                if (psn_srtp_protect_rtcp(&srtp,report,report_len,srtcp,sizeof(srtcp),&rtclen)==0)
                    (void)sendto(s->sock_fd,srtcp,rtclen,0,(const struct sockaddr *)&s->peer_sa,sizeof(s->peer_sa));
            }
            pthread_mutex_lock(&g_rtc_lock);
            prune_audio_peers_locked(tnow, can_receive);
            pthread_mutex_unlock(&g_rtc_lock);
            if (tnow - last_diag_ms >= 15000u) {
                last_diag_ms = tnow;
                char dline[192];
                snprintf(dline, sizeof(dline), "[STAT] tx=%u elen=%d rx_rtp=%llu rx_dec=%llu peak=%d lvl=0x%02x ssrcs=%d dir=%d peers=%d",
                         sent_packets, last_elen, (unsigned long long)g_rtc_stats.rx_rtp, (unsigned long long)g_rtc_stats.rx_decoded,
                         (int)max_tx_peak, (unsigned)last_audio_lvl, n_out, direction, g_rtc_stats.peer_count);
                bridge_diag_line(dline);
                net_log_printf("[rtc] %s", dline);
                max_tx_peak = 0;
            }
        }
        if (s->offer.has_app) {
            if (g_sctp_state == 1 && sctp.init_attempts < 6u && tnow - sctp.last_init_ms >= 250u) {
                sctp_send_init(&ssl, &sctp);
            }
            sctp_retry_open(&ssl,&sctp,tnow);
            sctp_rtx_tick(&ssl,&sctp,tnow);
            bridge_tick(&ssl,&sctp,tnow,can_receive);
        }
        /* Watchdog de corte de red / NAT / bridge (12s para evitar falsos positivos por jitter RTCP) */
        if (atomic_load(&g_rtc_need_reconnect) ||
            consec_tx_err >= 20u ||
            (tnow > last_peer_rx_ms && (tnow - last_peer_rx_ms) >= 12000u)) {
            net_log_printf("[webrtc] Corte detectado (rx_age=%llums tx_err=%u) -> reconexión inmediata",
                           (unsigned long long)(tnow - last_peer_rx_ms), (unsigned)consec_tx_err);
            pthread_mutex_lock(&g_rtc_lock);
            g_rtc_stats.state = WEBRTC_STATE_ERROR;
            snprintf(g_rtc_stats.last_error, sizeof(g_rtc_stats.last_error), "Reconectando voz...");
            pthread_mutex_unlock(&g_rtc_lock);
            atomic_store(&g_rtc_need_reconnect, 1);
            RTC_EVENT("rtc_state", WEBRTC_STATE_ERROR);
            break;
        }
        usleep(4000u);
    }

    free(sctp.rtx);
    free(sctp.reasm);
    if (enc) opus_encoder_destroy(enc);
    if (dec) opus_decoder_destroy(dec);
    pthread_mutex_lock(&g_rtc_lock);
    for (int i = 0; i < WEBRTC_MAX_PEERS; ++i) {
        if (g_peer_decs[i]) {
            opus_decoder_destroy(g_peer_decs[i]);
            g_peer_decs[i] = NULL;
        }
    }
    pthread_mutex_unlock(&g_rtc_lock);
    (void)mbedtls_ssl_close_notify(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ssl_free(&ssl);
    net_log_printf("[webrtc] Hilo de voz detenido");
    return NULL;
}

int psn_webrtc_sctp_state(void) {
    return g_sctp_state;
}

static uint32_t sctp_crc32c(const uint8_t *buf, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)buf[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0x82f63b78u & mask);
        }
    }
    return ~crc;
}

static void sctp_put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void sctp_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static uint16_t sctp_get_be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t sctp_get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static size_t rtcp_report(uint8_t *report,uint32_t ssrc,uint32_t rtp_ts,uint32_t packets,uint32_t octets,
                          const struct timeval *timestamp) {
    static const char cname[]="webrtc-audio";
    const size_t report_size=packets?28u:8u;
    const size_t sdes_size=(8u+2u+sizeof(cname)+3u)&~3u;
    memset(report,0,report_size+sdes_size);
    report[0]=0x80;
    report[1]=packets?200u:201u;
    sctp_put_be16(report+2,(uint16_t)(report_size/4u-1u));
    sctp_put_be32(report+4,ssrc);
    if(packets){
        sctp_put_be32(report+8,(uint32_t)((uint64_t)timestamp->tv_sec+2208988800u));
        sctp_put_be32(report+12,(uint32_t)(((uint64_t)timestamp->tv_usec<<32)/1000000u));
        sctp_put_be32(report+16,rtp_ts);
        sctp_put_be32(report+20,packets);
        sctp_put_be32(report+24,octets);
    }
    uint8_t *sdes=report+report_size;
    sdes[0]=0x81;
    sdes[1]=202;
    sctp_put_be16(sdes+2,(uint16_t)(sdes_size/4u-1u));
    sctp_put_be32(sdes+4,ssrc);
    sdes[8]=1; /* CNAME */
    sdes[9]=sizeof(cname)-1u;
    memcpy(sdes+10,cname,sizeof(cname)-1u);
    return report_size+sdes_size;
}

static void sctp_header(uint8_t *packet,const sctp_link_t *link,uint32_t tag) {
    sctp_put_be16(packet,5000u);
    sctp_put_be16(packet+2,link->remote_port);
    sctp_put_be32(packet+4,tag);
}

static int sctp_finalize_and_send(mbedtls_ssl_context *ssl,uint8_t *packet,size_t len) {
    sctp_put_be32(packet+8,0);
    uint32_t crc=sctp_crc32c(packet,len);
    for (unsigned i=0;i<4;i++) packet[8+i]=(uint8_t)(crc>>(i*8u));
    return mbedtls_ssl_write(ssl,packet,len)==(int)len;
}

static void sctp_send_init(mbedtls_ssl_context *ssl,sctp_link_t *link) {
    uint8_t packet[32]={0};
    sctp_header(packet,link,0);
    packet[12]=1;
    sctp_put_be16(packet+14,20);
    sctp_put_be32(packet+16,link->local_tag);
    sctp_put_be32(packet+20,65536u);
    sctp_put_be16(packet+24,SCTP_MAX_STREAMS);
    sctp_put_be16(packet+26,SCTP_MAX_STREAMS);
    sctp_put_be32(packet+28,link->next_tsn);
    link->last_init_ms=now_ms();
    link->init_attempts++;
    g_sctp_state=sctp_finalize_and_send(ssl,packet,sizeof(packet))?1:-1;
}

static void sctp_rtx_store(sctp_link_t *link,uint32_t tsn,const uint8_t *pkt,size_t len) {
    if (!link || !link->rtx || !pkt || len==0 || len>SCTP_RTX_MAX_LEN) return;
    int slot=-1;
    uint64_t oldest=~0ULL;
    int oldest_idx=0;
    for (int i=0;i<SCTP_RTX_SLOTS;++i) {
        if (!link->rtx[i].used || link->rtx[i].tsn==tsn) { slot=i; break; }
        if (link->rtx[i].last_tx_ms < oldest) { oldest=link->rtx[i].last_tx_ms; oldest_idx=i; }
    }
    if (slot<0) slot=oldest_idx;
    link->rtx[slot].used=1;
    link->rtx[slot].tsn=tsn;
    link->rtx[slot].len=len;
    link->rtx[slot].last_tx_ms=now_ms();
    link->rtx[slot].retries=0;
    memcpy(link->rtx[slot].pkt,pkt,len);
}

static void sctp_rtx_ack(sctp_link_t *link,uint32_t cum_tsn) {
    if (!link || !link->rtx) return;
    for (int i=0;i<SCTP_RTX_SLOTS;++i) {
        if (link->rtx[i].used && (int32_t)(cum_tsn - link->rtx[i].tsn) >= 0) {
            link->rtx[i].used=0;
        }
    }
}

static void sctp_rtx_tick(mbedtls_ssl_context *ssl,sctp_link_t *link,uint64_t now) {
    if (!link || !link->rtx || g_sctp_state!=3) return;
    for (int i=0;i<SCTP_RTX_SLOTS;++i) {
        sctp_rtx_t *r=&link->rtx[i];
        if (!r->used) continue;
        if (r->retries>=8u) { r->used=0; continue; }
        if (now - r->last_tx_ms >= 350u) {
            r->last_tx_ms=now;
            r->retries++;
            (void)mbedtls_ssl_write(ssl,r->pkt,r->len);
        }
    }
}

static int sctp_send_chunk(mbedtls_ssl_context *ssl,sctp_link_t *link,uint32_t tsn,
                           uint16_t stream,uint16_t ssn,uint32_t ppid,uint8_t flags,
                           const uint8_t *message,size_t size,int track_rtx) {
    uint8_t packet[SCTP_RTX_MAX_LEN];
    size_t padded=(28u+size+3u)&~3u;
    if (padded>sizeof(packet)) return 0;
    memset(packet,0,padded);
    sctp_header(packet,link,link->remote_tag);
    packet[12]=0; /* DATA */
    packet[13]=flags;
    sctp_put_be16(packet+14,(uint16_t)(16u+size));
    sctp_put_be32(packet+16,tsn);
    sctp_put_be16(packet+20,stream);
    sctp_put_be16(packet+22,ssn);
    sctp_put_be32(packet+24,ppid);
    if (size>0) memcpy(packet+28,message,size);
    int ok=sctp_finalize_and_send(ssl,packet,padded);
    if (ok && track_rtx) sctp_rtx_store(link,tsn,packet,padded);
    return ok;
}

static int sctp_send_dcep(mbedtls_ssl_context *ssl,sctp_link_t *link,uint32_t tsn,
                          uint16_t stream,const uint8_t *message,size_t size) {
    return sctp_send_chunk(ssl,link,tsn,stream,0u,50u,3u,message,size,1);
}

static int sctp_send_string(mbedtls_ssl_context *ssl,sctp_link_t *link,uint16_t stream,
                            int ordered,const char *text) {
    if (!text || stream>=SCTP_MAX_STREAMS || g_sctp_state!=3) return 0;
    size_t len=strlen(text);
    uint8_t flags=ordered?3u:7u;
    uint16_t ssn=ordered?link->tx_ssn[stream]:0u;
    uint32_t tsn=link->next_tsn;
    if (!sctp_send_chunk(ssl,link,tsn,stream,ssn,51u,flags,(const uint8_t *)text,len,1)) return 0;
    link->next_tsn++;
    if (ordered) link->tx_ssn[stream]++;
    return 1;
}

static int sctp_send_binary(mbedtls_ssl_context *ssl,sctp_link_t *link,uint16_t stream,int ordered,const void *data,size_t len) {
    if (g_sctp_state!=3 || !data || len==0 || len>1280u) return 0;
    uint8_t flags=ordered?3u:7u;
    uint16_t ssn=ordered?link->tx_ssn[stream]:0u;
    uint32_t tsn=link->next_tsn;
    if (!sctp_send_chunk(ssl,link,tsn,stream,ssn,53u,flags,(const uint8_t *)data,len,1)) return 0;
    link->next_tsn++;
    if (ordered) link->tx_ssn[stream]++;
    return 1;
}

static void dc_log_append(const char *line) {
    if (!line || !line[0]) return;
    bridge_diag_line(line);
    pthread_mutex_lock(&g_rtc_lock);
    size_t sl=strlen(g_dc_rx_log);
    if (sl+256u>=sizeof(g_dc_rx_log)) {
        /* Keep last half so new events are always visible */
        const char *cut=strchr(g_dc_rx_log+sizeof(g_dc_rx_log)/2u,'\n');
        if (cut && cut[1]) {
            size_t rem=strlen(cut+1);
            memmove(g_dc_rx_log,cut+1,rem+1);
            sl=rem;
        } else {
            g_dc_rx_log[0]='\0';
            sl=0;
        }
    }
    snprintf(g_dc_rx_log+sl,sizeof(g_dc_rx_log)-sl,"%s\n",line);
    pthread_mutex_unlock(&g_rtc_lock);
}

static int dc_json_get_str_range(const char *json,const char *lim,const char *key,char *dst,size_t cap) {
    if (!json || !key || !dst || cap<2u) return 0;
    char pat[64];
    snprintf(pat,sizeof(pat),"\"%s\"",key);
    const char *p=strstr(json,pat);
    if (!p || (lim && p>=lim)) return 0;
    p+=strlen(pat);
    while (*p && (!lim || p<lim) && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) p++;
    if (*p!=':') return 0;
    p++;
    while (*p && (!lim || p<lim) && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) p++;
    if (*p!='"') return 0;
    p++;
    size_t i=0;
    while (*p && (!lim || p<lim) && *p!='"' && i+1<cap) {
        if (*p=='\\' && p[1]) {
            p++;
            if (*p=='r') dst[i++]='\r';
            else if (*p=='n') dst[i++]='\n';
            else if (*p=='t') dst[i++]='\t';
            else dst[i++]=*p;
            p++;
        } else {
            dst[i++]=*p++;
        }
    }
    dst[i]='\0';
    return 1;
}

static int dc_json_get_int_range(const char *json,const char *lim,const char *key,long *out) {
    if (!json || !key || !out) return 0;
    char pat[64];
    snprintf(pat,sizeof(pat),"\"%s\"",key);
    const char *p=strstr(json,pat);
    if (!p || (lim && p>=lim)) return 0;
    p+=strlen(pat);
    while (*p && (!lim || p<lim) && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) p++;
    if (*p!=':') return 0;
    p++;
    while (*p && (!lim || p<lim) && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) p++;
    char *end=NULL;
    long v=strtol(p,&end,10);
    if (end==p) return 0;
    *out=v;
    return 1;
}

static void bridge_add_remote_locked(const char *peer_id) {
    if (!peer_id || !peer_id[0]) return;
    if (g_bridge_own_peer[0] && strcmp(peer_id,g_bridge_own_peer)==0) return;
    for (int i=0;i<g_bridge_remote_count;++i) {
        if (strcmp(g_bridge_remote_peers[i],peer_id)==0) return;
    }
    if (g_bridge_remote_count<BRIDGE_MAX_PEERS) {
        snprintf(g_bridge_remote_peers[g_bridge_remote_count++],sizeof(g_bridge_remote_peers[0]),"%s",peer_id);
        g_bridge_sub_dirty=1;
    }
}

static void bridge_remove_remote_locked(const char *peer_id) {
    if (!peer_id || !peer_id[0]) return;
    for (int i=0;i<g_bridge_remote_count;++i) {
        if (strcmp(g_bridge_remote_peers[i],peer_id)==0) {
            for (int j=i;j+1<g_bridge_remote_count;++j) {
                snprintf(g_bridge_remote_peers[j],sizeof(g_bridge_remote_peers[0]),"%s",g_bridge_remote_peers[j+1]);
            }
            g_bridge_remote_count--;
            g_bridge_sub_dirty=1;
            return;
        }
    }
}

static void bridge_send_pubsub(mbedtls_ssl_context *ssl,sctp_link_t *link) {
    if (!link->bridge_inited || g_sctp_state!=3) return;
    char peers_arr[768];
    size_t ppos=0;
    peers_arr[0]='\0';
    int cnt=0;
    pthread_mutex_lock(&g_rtc_lock);
    cnt=g_bridge_remote_count;
    for (int i=0;i<cnt && ppos+104u<sizeof(peers_arr);++i) {
        ppos+=(size_t)snprintf(peers_arr+ppos,sizeof(peers_arr)-ppos,"%s\"%s\"",i?",":"",g_bridge_remote_peers[i]);
    }
    g_bridge_sub_dirty=0;
    pthread_mutex_unlock(&g_rtc_lock);

    char msg[1340];
    int req_id=++link->bridge_req_id;
    snprintf(msg,sizeof(msg),
             "{\"category\":\"request\",\"type\":\"setMediaPubSubPeers\",\"id\":%d,"
             "\"payload\":{\"mediaSubscriptionPeers\":[%s],\"mediaPublishmentPeers\":[%s]}}",
             req_id,peers_arr,peers_arr);
    int ok=sctp_send_string(ssl,link,0,1,msg);
    char lbuf[128];
    snprintf(lbuf,sizeof(lbuf),"[TX #%d] setMediaPubSubPeers(%d) ok=%d",req_id,cnt,ok);
    dc_log_append(lbuf);
    net_log_printf("[bridge] %s",lbuf);
}

static void bridge_on_open(mbedtls_ssl_context *ssl,sctp_link_t *link) {
    if (link->bridge_inited) return;
    link->bridge_inited=1;
    /* 1. setFloorControlParameters */
    int id1=++link->bridge_req_id;
    char m1[256];
    snprintf(m1,sizeof(m1),
             "{\"category\":\"request\",\"type\":\"setFloorControlParameters\",\"id\":%d,"
             "\"payload\":{\"algorithm\":\"sieVadAudioLevelBased01\",\"parameters\":{\"maxAudioStreams\":8}}}",
             id1);
    int ok1=sctp_send_string(ssl,link,0,1,m1);
    /* 2. setReceivingCapability (CELT 24 & CELT 40 matching official PlayStation App) */
    int id2=++link->bridge_req_id;
    char m2[320];
    snprintf(m2,sizeof(m2),
             "{\"category\":\"request\",\"type\":\"setReceivingCapability\",\"id\":%d,"
             "\"payload\":{\"receivingCapability\":{\"audio\":{\"opus\":[{\"codec\":\"CELT\",\"bitrate\":24},{\"codec\":\"CELT\",\"bitrate\":40}]}}}}",
             id2);
    int ok2=sctp_send_string(ssl,link,0,1,m2);
    char lbuf[128];
    snprintf(lbuf,sizeof(lbuf),"[TX] floor=%d recvCap=%d",ok1,ok2);
    dc_log_append(lbuf);
    net_log_printf("[bridge] %s",lbuf);
    /* 3. setMediaPubSubPeers */
    bridge_send_pubsub(ssl,link);
}

static void bridge_send_user_table(mbedtls_ssl_context *ssl,sctp_link_t *link,peer_dc_t *dc) {
    if (!dc || !dc->active || !dc->open_acked) return;
    char own_pid[96], aid[32], duid[160];
    pthread_mutex_lock(&g_rtc_lock);
    snprintf(own_pid,sizeof(own_pid),"%s",g_bridge_own_peer);
    snprintf(aid,sizeof(aid),"%s",g_bridge_account_id);
    snprintf(duid,sizeof(duid),"%s",g_bridge_duid);
    pthread_mutex_unlock(&g_rtc_lock);
    if (!own_pid[0] || !aid[0] || !duid[0]) return;
    link->table_seq++;
    char msg[768];
    /* Match official PlayStation App user_table_updated byte-for-byte (mid="" and msids=[""]) */
    snprintf(msg,sizeof(msg),
             "{\"global_seq_num\":%d,\"peer\":{\"bridge_peer_id\":\"%s\","
             "\"medias\":[{\"media_records\":[{\"media_identifier\":\"voice_chat\",\"mid\":\"\"}],"
             "\"msids\":[\"\"],\"user\":{\"account_id\":\"%s\",\"platform\":100001}}],"
             "\"miranda_signaling_version\":2,\"peer_id\":\"%s\","
             "\"users\":[{\"account_id\":\"%s\",\"platform\":100001}]},\"type\":\"user_table_updated\"}",
             link->table_seq,own_pid,aid,duid,aid);
    int ordered=!(dc->chan_type & 0x80u);
    /* PlayStation App / PS5 miranda _0 DataChannel uses WebRTC BINARY (ppid=53)! */
    int ok=sctp_send_binary(ssl,link,dc->sid,ordered,msg,strlen(msg));
    if (link->table_seq <= 2) {
        char lbuf[160];
        snprintf(lbuf,sizeof(lbuf),"[UT #%d] sid=%u ok=%d duid_len=%zu duid=%.16s",
                 link->table_seq,(unsigned)dc->sid,ok,strlen(duid),duid);
        bridge_diag_line(lbuf);
        net_log_printf("[bridge] %s", lbuf);
    }
}

static void bridge_send_peer_dc_open(mbedtls_ssl_context *ssl,sctp_link_t *link,peer_dc_t *dc,uint64_t now) {
    uint8_t open_msg[140];
    size_t llen=strlen(dc->label);
    if (12u+llen>sizeof(open_msg)) return;
    open_msg[0]=3u;
    open_msg[1]=dc->chan_type;
    open_msg[2]=0u; open_msg[3]=0u;
    sctp_put_be32(open_msg+4,dc->reliability);
    sctp_put_be16(open_msg+8,(uint16_t)llen);
    sctp_put_be16(open_msg+10,0u);
    memcpy(open_msg+12,dc->label,llen);
    uint32_t tsn=link->next_tsn++;
    dc->last_open_ms=now;
    dc->open_attempts++;
    int ok=sctp_send_dcep(ssl,link,tsn,dc->sid,open_msg,12u+llen);
    if (dc->open_attempts==1u) {
        link->tx_ssn[dc->sid]=1u; /* reserve SSN=0 for DCEP OPEN on this stream */
        char lbuf[160];
        snprintf(lbuf,sizeof(lbuf),"[PAIR] open sid=%u lbl=%.32s t=%u ok=%d",
                 (unsigned)dc->sid,dc->label,(unsigned)dc->chan_type,ok);
        dc_log_append(lbuf);
        net_log_printf("[bridge] %s",lbuf);
    }
}

static void bridge_open_peer_channel_idx(mbedtls_ssl_context *ssl,sctp_link_t *link,
                                         const char *remote_peer,const char *idx_str,
                                         uint8_t chan_type,uint32_t reliability) {
    if (!remote_peer || !remote_peer[0] || !idx_str || !idx_str[0]) return;
    char own_pid[96];
    pthread_mutex_lock(&g_rtc_lock);
    snprintf(own_pid,sizeof(own_pid),"%s",g_bridge_own_peer);
    pthread_mutex_unlock(&g_rtc_lock);
    if (!own_pid[0] || strcmp(remote_peer,own_pid)==0) return;

    char opp_label[112];
    snprintf(opp_label,sizeof(opp_label),"%s_%s",remote_peer,idx_str);
    for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
        if (link->peer_dcs[i].active && strcmp(link->peer_dcs[i].label,opp_label)==0) return;
    }
    int slot=-1;
    for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
        if (!link->peer_dcs[i].active) { slot=i; break; }
    }
    if (slot<0 || link->next_even_sid>=SCTP_MAX_STREAMS) return;

    peer_dc_t *dc=&link->peer_dcs[slot];
    memset(dc,0,sizeof(*dc));
    dc->active=1;
    dc->sid=link->next_even_sid;
    link->next_even_sid=(uint16_t)(link->next_even_sid+2u);
    dc->chan_type=chan_type;
    dc->reliability=reliability;
    dc->is_idx0=(strcmp(idx_str,"0")==0)?1:0;
    snprintf(dc->label,sizeof(dc->label),"%s",opp_label);
    snprintf(dc->remote_peer,sizeof(dc->remote_peer),"%s",remote_peer);
    bridge_send_peer_dc_open(ssl,link,dc,now_ms());
}

static void bridge_maybe_pair_channel(mbedtls_ssl_context *ssl,sctp_link_t *link,
                                      const char *remote_peer,const char *label,
                                      uint8_t chan_type,uint32_t reliability) {
    if (!remote_peer || !remote_peer[0] || !label || !label[0]) return;
    char own_pid[96];
    pthread_mutex_lock(&g_rtc_lock);
    snprintf(own_pid,sizeof(own_pid),"%s",g_bridge_own_peer);
    pthread_mutex_unlock(&g_rtc_lock);
    if (!own_pid[0] || strcmp(remote_peer,own_pid)==0) return;

    const char *under=strrchr(label,'_');
    if (!under || under==label || !under[1]) return;
    size_t plen=(size_t)(under-label);
    if (plen!=strlen(own_pid) || strncmp(label,own_pid,plen)!=0) return;
    const char *idx_str=under+1;
    for (const char *c=idx_str;*c;++c) {
        if (*c<'0' || *c>'9') return;
    }
    bridge_open_peer_channel_idx(ssl,link,remote_peer,idx_str,chan_type,reliability);
}

static void bridge_on_peer_dc_open(mbedtls_ssl_context *ssl,sctp_link_t *link,uint16_t sid) {
    for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
        peer_dc_t *dc=&link->peer_dcs[i];
        if (dc->active && dc->sid==sid && !dc->open_acked) {
            dc->open_acked=1;
            int ordered=!(dc->chan_type & 0x80u);
            if (dc->is_idx0) {
                /* Miranda control channel (_0): send binary "hello" (ppid=53) + binary user_table_updated (ppid=53) */
                (void)sctp_send_binary(ssl,link,dc->sid,ordered,"hello",5u);
                bridge_send_user_table(ssl,link,dc);
                if (sid >= 4u) bridge_send_pubsub(ssl, link);
                /* libMirandaParty.so 0x9ba68c: initiator (localIdentity < remoteIdentity) MUST open E2E party data channel _1 (unordered, maxRetransmits=0 -> 0x81)! */
                char rp[96];
                snprintf(rp, sizeof(rp), "%s", dc->remote_peer);
                bridge_open_peer_channel_idx(ssl, link, rp, "1", 0x81u, 0u);
            }
            char lbuf[160];
            snprintf(lbuf,sizeof(lbuf),"[PAIR OK] sid=%u lbl=%.32s ut=%d",
                     (unsigned)sid,dc->label,dc->is_idx0);
            dc_log_append(lbuf);
            net_log_printf("[bridge] %s",lbuf);
            return;
        }
    }
}

static void bridge_handle_json(mbedtls_ssl_context *ssl,sctp_link_t *link,const char *json,size_t len) {
    if (!json || len==0) return;
    char cat[32]="", typ[48]="";
    (void)dc_json_get_str_range(json,NULL,"category",cat,sizeof(cat));
    (void)dc_json_get_str_range(json,NULL,"type",typ,sizeof(typ));

    /* Compact log entry */
    if (strcmp(cat,"response")==0) {
        char code[48]="", errmsg[96]="";
        long rid=0;
        (void)dc_json_get_int_range(json,NULL,"id",&rid);
        if (strstr(json,"\"error\"")!=NULL) {
            (void)dc_json_get_str_range(json,NULL,"code",code,sizeof(code));
            (void)dc_json_get_str_range(json,NULL,"message",errmsg,sizeof(errmsg));
            char lbuf[192];
            snprintf(lbuf,sizeof(lbuf),"[ERR #%ld] %s %.80s",rid,code,errmsg);
            dc_log_append(lbuf);
            net_log_printf("[bridge] %s",lbuf);
        } else {
            char lbuf[128];
            snprintf(lbuf,sizeof(lbuf),"[OK #%ld] %s",rid,typ);
            dc_log_append(lbuf);
            net_log_printf("[bridge] %s",lbuf);
        }
        return;
    }

    char peer_id[96]="";
    const char *peer_obj=strstr(json,"\"peer\"");
    const char *other_obj=strstr(json,"\"otherPeers\"");
    if (peer_obj) {
        (void)dc_json_get_str_range(peer_obj,other_obj,"peerId",peer_id,sizeof(peer_id));
    }

    {
        char lbuf[160];
        snprintf(lbuf,sizeof(lbuf),"[EV] %s p=%.10s l=%zu",typ[0]?typ:"?",peer_id[0]?peer_id:"-",len);
        dc_log_append(lbuf);
        net_log_printf("[bridge] %s",lbuf);
    }

    if (strcmp(typ,"peerCreated")==0 && peer_id[0]) {
        pthread_mutex_lock(&g_rtc_lock);
        bridge_add_remote_locked(peer_id);
        int dirty=g_bridge_sub_dirty;
        pthread_mutex_unlock(&g_rtc_lock);
        if (dirty) bridge_send_pubsub(ssl,link);
        bridge_open_peer_channel_idx(ssl,link,peer_id,"0",0u,0u);
        atomic_store(&g_member_event_pending, 1);
    } else if (strcmp(typ,"peerDeleted")==0 && peer_id[0]) {
        pthread_mutex_lock(&g_rtc_lock);
        bridge_remove_remote_locked(peer_id);
        if (g_bridge_remote_count == 0) clear_all_audio_peers_locked();
        pthread_mutex_unlock(&g_rtc_lock);
        for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
            if (link->peer_dcs[i].active && strcmp(link->peer_dcs[i].remote_peer,peer_id)==0) {
                link->peer_dcs[i].active=0;
            }
        }
        bridge_send_pubsub(ssl,link);
        atomic_store(&g_member_event_pending, 1);
    } else if (strcmp(typ,"dataChannelCreated")==0) {
        if (peer_id[0]) {
            pthread_mutex_lock(&g_rtc_lock);
            bridge_add_remote_locked(peer_id);
            pthread_mutex_unlock(&g_rtc_lock);
            char lbl[112]="";
            long ctype=0, rel=0;
            const char *dc_obj=peer_obj?strstr(peer_obj,"\"dataChannel\""):NULL;
            if (dc_obj && (!other_obj || dc_obj<other_obj)) {
                (void)dc_json_get_str_range(dc_obj,other_obj,"label",lbl,sizeof(lbl));
                (void)dc_json_get_int_range(dc_obj,other_obj,"channelType",&ctype);
                (void)dc_json_get_int_range(dc_obj,other_obj,"reliabilityParameter",&rel);
                {
                    char lbuf[192];
                    snprintf(lbuf,sizeof(lbuf),"[DC_CR] p=%.12s lbl=%.48s t=%ld r=%ld",peer_id,lbl,ctype,rel);
                    bridge_diag_line(lbuf);
                    net_log_printf("[bridge] %s", lbuf);
                }
                if (lbl[0]) {
                    if (strcmp(lbl,"bridge")==0) {
                        bridge_open_peer_channel_idx(ssl,link,peer_id,"0",0u,0u);
                    } else {
                        bridge_maybe_pair_channel(ssl,link,peer_id,lbl,(uint8_t)ctype,(uint32_t)rel);
                    }
                }
            }
        }
        /* Also scan otherPeers so peers who joined before us get subscribed and paired immediately */
        if (other_obj) {
            const char *op=other_obj;
            while ((op=strstr(op,"\"peerId\""))!=NULL) {
                const char *next_op=strstr(op+8,"\"peerId\"");
                char opid[96]="";
                if (dc_json_get_str_range(op,next_op,"peerId",opid,sizeof(opid)) && opid[0]) {
                    pthread_mutex_lock(&g_rtc_lock);
                    bridge_add_remote_locked(opid);
                    pthread_mutex_unlock(&g_rtc_lock);
                    bridge_open_peer_channel_idx(ssl,link,opid,"0",0u,0u);
                    const char *lp=op;
                    while ((lp=strstr(lp,"\"label\""))!=NULL && (!next_op || lp<next_op)) {
                        const char *next_l=strstr(lp+7,"\"label\"");
                        const char *llim=(next_l && (!next_op || next_l<next_op))?next_l:next_op;
                        char lbl[112]="";
                        long ctype=0, rel=0;
                        if (dc_json_get_str_range(lp,llim,"label",lbl,sizeof(lbl)) && lbl[0]) {
                            (void)dc_json_get_int_range(lp,llim,"channelType",&ctype);
                            (void)dc_json_get_int_range(lp,llim,"reliabilityParameter",&rel);
                            bridge_maybe_pair_channel(ssl,link,opid,lbl,(uint8_t)ctype,(uint32_t)rel);
                        }
                        lp+=7;
                    }
                }
                op+=8;
            }
        }
        pthread_mutex_lock(&g_rtc_lock);
        int dirty=g_bridge_sub_dirty;
        pthread_mutex_unlock(&g_rtc_lock);
        if (dirty) bridge_send_pubsub(ssl,link);
        atomic_fetch_add(&g_dc_remote_ready, 1);
    } else if (strcmp(typ,"dataChannelDeleted")==0 && peer_id[0]) {
        net_log_printf("[bridge] [DC_DEL] %.180s", json);
        for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
            if (link->peer_dcs[i].active && strcmp(link->peer_dcs[i].remote_peer,peer_id)==0) {
                link->peer_dcs[i].active=0;
            }
        }
        atomic_store(&g_dc_deleted_pending, 1);
    } else if (strcmp(typ,"offerUpdated")==0) {
        pthread_mutex_lock(&g_rtc_lock);
        g_pending_offer_sdp[0]='\0';
        g_pending_offer_has_sdp=dc_json_get_str_range(json,NULL,"sdp",g_pending_offer_sdp,sizeof(g_pending_offer_sdp));
        g_offer_update_pending=1;
        size_t slen=strlen(g_pending_offer_sdp);
        pthread_mutex_unlock(&g_rtc_lock);
        atomic_fetch_add(&g_dc_remote_ready,1);
        char lbuf[128];
        snprintf(lbuf,sizeof(lbuf),"[OFFER_UPD] sdp=%zu",slen);
        dc_log_append(lbuf);
        net_log_printf("[bridge] %s",lbuf);
    }
}

static void bridge_tick(mbedtls_ssl_context *ssl,sctp_link_t *link,uint64_t now,int can_receive) {
    if (g_sctp_state!=3 || !link->bridge_inited) return;
    /* Flush any remote peers added from GET /bridges/{bid} or explicit nudge after bridge_fallback/answer */
    const int nudged = atomic_exchange(&g_bridge_nudge, 0);
    char snap_peers[BRIDGE_MAX_PEERS][96];
    int snap_cnt = 0;
    pthread_mutex_lock(&g_rtc_lock);
    int dirty=g_bridge_sub_dirty;
    snap_cnt = g_bridge_remote_count;
    for (int i = 0; i < snap_cnt; ++i) snprintf(snap_peers[i], sizeof(snap_peers[0]), "%s", g_bridge_remote_peers[i]);
    pthread_mutex_unlock(&g_rtc_lock);
    if (dirty || (nudged && snap_cnt > 0)) bridge_send_pubsub(ssl,link);
    for (int i = 0; i < snap_cnt; ++i) {
        bridge_open_peer_channel_idx(ssl, link, snap_peers[i], "0", 0u, 0u);
    }
    if (nudged) {
        for (int i = 0; i < BRIDGE_MAX_PEER_DCS; ++i) {
            peer_dc_t *dc = &link->peer_dcs[i];
            if (dc->active && dc->open_acked && dc->is_idx0) {
                bridge_send_user_table(ssl, link, dc);
            }
        }
    }

    if (link->last_tick_ms && now-link->last_tick_ms<1000u) return;
    link->last_tick_ms=now;

    /* If remote peers are present on the bridge but we still have no incoming audio track, re-assert pub/sub quickly */
    if (snap_cnt > 0 && !can_receive && (link->hello_tick == 2u || (link->hello_tick % 4u) == 3u)) {
        bridge_send_pubsub(ssl, link);
    }

    for (int i=0;i<BRIDGE_MAX_PEER_DCS;++i) {
        peer_dc_t *dc=&link->peer_dcs[i];
        if (!dc->active) continue;
        if (!dc->open_acked) {
            if (dc->open_attempts<5u && now-dc->last_open_ms>=500u) {
                bridge_send_peer_dc_open(ssl,link,dc,now);
            }
            continue;
        }
        int ordered=!(dc->chan_type & 0x80u);
        if (dc->is_idx0) {
            /* Match libMirandaParty.so: ensure _1 channel is open and confirm user_table_updated during initial handshake only (no spam!) */
            if (link->hello_tick == 2u || link->hello_tick == 5u) {
                bridge_send_user_table(ssl,link,dc);
                char rp[96];
                snprintf(rp, sizeof(rp), "%s", dc->remote_peer);
                bridge_open_peer_channel_idx(ssl, link, rp, "1", 0x81u, 0u);
            }
            if (link->hello_tick > 0u && (link->hello_tick % 60u) == 0u) {
                net_log_printf("[bridge] [DC_ALIVE] sid=%u tick=%u seq=%d",
                               (unsigned)dc->sid, (unsigned)link->hello_tick, link->table_seq);
            }
        }
        (void)ordered;
    }
    link->hello_tick++;
}

static void set_dcep_state(int state) {
    pthread_mutex_lock(&g_rtc_lock);
    const int changed=g_rtc_stats.dcep_state!=state;
    g_rtc_stats.dcep_state=state;
    pthread_mutex_unlock(&g_rtc_lock);
    if(changed) RTC_EVENT("rtc_dcep_state",state);
}

static void sctp_retry_open(mbedtls_ssl_context *ssl,sctp_link_t *link,uint64_t now) {
    if(g_sctp_state!=3 || !link->open_tsn || link->open_sacked || link->open_attempts>=4) return;
    if(link->open_attempts && now-link->last_open_ms<1000u) return;
    /* Official PlayStation App rtcBridge DataChannel: sid=0, label="bridge", channelType=0, reliability=0 */
    const uint8_t open[18]={
        3, 0,
        0, 0,
        0, 0, 0, 0,
        0, 6,
        0, 0,
        'b', 'r', 'i', 'd', 'g', 'e'
    };
    link->last_open_ms=now;
    link->open_attempts++;
    link->tx_ssn[0]=1u; /* SSN=0 belongs to DCEP OPEN; subsequent JSON messages on sid=0 start at SSN=1 */
    if(sctp_send_dcep(ssl,link,link->open_tsn,0,open,sizeof(open))) {
        set_dcep_state(1);
    } else if (link->open_attempts==4) set_dcep_state(-1);
}

static void sctp_cookie_echo(mbedtls_ssl_context *ssl,sctp_link_t *link,const uint8_t *chunk,uint16_t length) {
    if (g_sctp_state!=1 || length<20u) return;
    uint32_t tag=sctp_get_be32(chunk+4);
    uint16_t streams=sctp_get_be16(chunk+8+4);
    if(!tag || !streams || !sctp_get_be16(chunk+14)) return;
    for (size_t pos=20u;pos+4u<=length;) {
        uint16_t kind=sctp_get_be16(chunk+pos), size=sctp_get_be16(chunk+pos+2u);
        if(size<4u || size>length-pos) break;
        if(kind==7u && size>4u && size<=1024u){
            uint8_t echo[1040]={0};
            sctp_header(echo,link,tag);
            echo[12]=10;
            sctp_put_be16(echo+14,size);
            memcpy(echo+16,chunk+pos+4u,size-4u);
            if(sctp_finalize_and_send(ssl,echo,12u+((size+3u)&~3u))) {
                link->remote_tag=tag;
                link->remote_streams=streams<SCTP_MAX_STREAMS?streams:SCTP_MAX_STREAMS;
                link->last_in_order=sctp_get_be32(chunk+16)-1u;
                g_sctp_state=2;
            }
            return;
        }
        pos+=(size+3u)&~3u;
    }
}

static void sctp_accept_data(mbedtls_ssl_context *ssl,sctp_link_t *link,const uint8_t *chunk,uint16_t length) {
    if(g_sctp_state!=3 || length<16u) return;
    const uint32_t tsn=sctp_get_be32(chunk+4);
    const int next=tsn==link->last_in_order+1u;
    if(next) link->last_in_order=tsn;
    uint8_t sack[28]={0};
    sctp_header(sack,link,link->remote_tag);
    sack[12]=3;
    sctp_put_be16(sack+14,16);
    sctp_put_be32(sack+16,link->last_in_order);
    sctp_put_be32(sack+20,65536u);
    (void)sctp_finalize_and_send(ssl,sack,sizeof(sack));
    if(!next) return;

    const uint8_t flags=chunk[1];
    const uint16_t stream=sctp_get_be16(chunk+8);
    const uint32_t ppid=sctp_get_be32(chunk+12);
    const uint8_t *message=chunk+16;
    const size_t size=length-16u;
    g_dc_rx_count++;

    if (ppid==50u && (flags&3u)==3u) {
        if(stream==0 && size==1u && message[0]==2u && link->open_attempts) {
            link->open_sacked=1;
            set_dcep_state(2);
            bridge_on_open(ssl,link);
        } else if(stream>=2u && (stream&1u)==0 && size==1u && message[0]==2u) {
            bridge_on_peer_dc_open(ssl,link,stream);
        } else if(stream<link->remote_streams && (stream&1u) && size>=12u && message[0]==3u &&
                  12u+sctp_get_be16(message+8)+sctp_get_be16(message+10)==size &&
                  !(link->accepted_streams&(1u<<stream))) {
            uint16_t ll=sctp_get_be16(message+8);
            char rlbl[80]="";
            if (ll>0) {
                size_t cl=(ll<sizeof(rlbl)-1)?ll:(sizeof(rlbl)-1);
                memcpy(rlbl,message+12,cl); rlbl[cl]='\0';
            }
            const uint8_t ack=2;
            if(sctp_send_dcep(ssl,link,link->next_tsn,stream,&ack,1u)) {
                link->next_tsn++;
                link->accepted_streams|=(1u<<stream);
                char lbuf[160];
                snprintf(lbuf,sizeof(lbuf),"[IN_DC] ack sid=%u lbl=%.48s t=%u",
                         (unsigned)stream,rlbl,(unsigned)message[1]);
                bridge_diag_line(lbuf);
                RTC_EVENT("rtc_dcep_peer_open",stream);
            }
        }
    } else if (stream!=0u && (ppid==51u || ppid==53u || ppid!=50u)) {
        const int is_hello = (size == 5u && memcmp(message, "hello", 5u) == 0);
        if (is_hello) {
            /* Reply immediately to peer's binary "hello" with binary "hello" + user_table_updated on its channel */
            for (int i = 0; i < BRIDGE_MAX_PEER_DCS; ++i) {
                peer_dc_t *dc = &link->peer_dcs[i];
                if (dc->active && dc->open_acked && (dc->sid == stream || dc->is_idx0)) {
                    int ord = !(dc->chan_type & 0x80u);
                    (void)sctp_send_binary(ssl, link, dc->sid, ord, "hello", 5u);
                    if (dc->is_idx0) {
                        bridge_send_user_table(ssl, link, dc);
                        char rp[96];
                        snprintf(rp, sizeof(rp), "%s", dc->remote_peer);
                        bridge_open_peer_channel_idx(ssl, link, rp, "1", 0x81u, 0u);
                    }
                    break;
                }
            }
        }
        if (!is_hello || ppid == 53u) {
            char clean[520];
            size_t cl = (size < 512u) ? size : 512u;
            for (size_t k = 0; k < cl; ++k) {
                unsigned char ch = message[k];
                clean[k] = (ch >= 32u && ch <= 126u) ? (char)ch : '.';
            }
            clean[cl] = '\0';
            net_log_printf("[bridge] [PEER_RX] sid=%u ppid=%u l=%zu %.220s",
                           (unsigned)stream, (unsigned)ppid, size, clean);
            if (cl > 220u) {
                net_log_printf("[bridge] [PEER_RX+] %.290s", clean + 220u);
            }
        }
    } else if (ppid==51u && stream==0u) {
        /* Plain UTF-8 JSON on "bridge" (supports multi-chunk SCTP fragmentation for offerUpdated!) */
        uint8_t be=flags&3u;
        if (be==3u) {
            if (link->reasm && size+1u<=link->reasm_cap) {
                memcpy(link->reasm,message,size);
                link->reasm[size]='\0';
                bridge_handle_json(ssl,link,link->reasm,size);
            }
            link->reasm_active=0;
            link->reasm_len=0;
        } else if (be==2u) {
            link->reasm_len=0;
            link->reasm_active=1;
            if (link->reasm && size+1u<=link->reasm_cap) {
                memcpy(link->reasm,message,size);
                link->reasm_len=size;
            }
        } else if (be==0u && link->reasm_active) {
            if (link->reasm && link->reasm_len+size+1u<=link->reasm_cap) {
                memcpy(link->reasm+link->reasm_len,message,size);
                link->reasm_len+=size;
            }
        } else if (be==1u && link->reasm_active) {
            if (link->reasm && link->reasm_len+size+1u<=link->reasm_cap) {
                memcpy(link->reasm+link->reasm_len,message,size);
                link->reasm_len+=size;
                link->reasm[link->reasm_len]='\0';
                bridge_handle_json(ssl,link,link->reasm,link->reasm_len);
            }
            link->reasm_active=0;
            link->reasm_len=0;
        }
    }
}

static void sctp_handle_packet(mbedtls_ssl_context *ssl,const uint8_t *packet,size_t len,sctp_link_t *link) {
    uint8_t check[2048];
    if(len<16u || len>sizeof(check) || sctp_get_be16(packet)!=link->remote_port ||
       sctp_get_be16(packet+2)!=5000u || sctp_get_be32(packet+4)!=link->local_tag) return;
    memcpy(check,packet,len);
    memset(check+8,0,4);
    uint32_t crc=sctp_crc32c(check,len);
    for(unsigned i=0;i<4;i++) if(packet[8+i]!=(uint8_t)(crc>>(8u*i))) return;
    for(size_t offset=12u;offset+4u<=len;){
        const uint8_t *chunk=packet+offset;
        uint16_t length=sctp_get_be16(chunk+2);
        if(length<4u || length>len-offset) break;
        if(chunk[0]==2u) {
            sctp_cookie_echo(ssl,link,chunk,length);
        } else if(chunk[0]==11u && length==4u && g_sctp_state==2) {
            g_sctp_state=3;
            link->open_tsn=link->next_tsn++;
            sctp_retry_open(ssl,link,now_ms());
        } else if(chunk[0]==0u) {
            sctp_accept_data(ssl,link,chunk,length);
        } else if(chunk[0]==3u && length>=16u && g_sctp_state==3) {
            const uint32_t cumulative=sctp_get_be32(chunk+4);
            sctp_rtx_ack(link,cumulative);
            if(link->open_tsn && (int32_t)(cumulative-link->open_tsn)>=0 && (int32_t)(cumulative-link->next_tsn)<0)
                link->open_sacked=1;
        } else if(chunk[0]==4u && length<=1200u && g_sctp_state==3) {
            uint8_t response[1212]={0};
            sctp_header(response,link,link->remote_tag);
            memcpy(response+12,chunk,length);
            response[12]=5;
            (void)sctp_finalize_and_send(ssl,response,12u+((length+3u)&~3u));
        } else if((chunk[0]==6u || chunk[0]==7u) && g_sctp_state==3) {
            net_log_printf("[webrtc] SCTP chunk=%u (ABORT/SHUTDOWN) -> reconectar", (unsigned)chunk[0]);
            atomic_store(&g_rtc_need_reconnect, 1);
        }
        offset+=(length+3u)&~3u;
    }
}

void psn_webrtc_set_bridge_ctx(const char *own_peer_id, const char *account_id, const char *duid) {
    pthread_mutex_lock(&g_rtc_lock);
    snprintf(g_bridge_own_peer, sizeof(g_bridge_own_peer), "%s", own_peer_id ? own_peer_id : "");
    snprintf(g_bridge_account_id, sizeof(g_bridge_account_id), "%s", account_id ? account_id : "");
    snprintf(g_bridge_duid, sizeof(g_bridge_duid), "%s", duid ? duid : "");
    pthread_mutex_unlock(&g_rtc_lock);
}

void psn_webrtc_add_remote_peer(const char *peer_id) {
    if (!peer_id || !peer_id[0]) return;
    pthread_mutex_lock(&g_rtc_lock);
    bridge_add_remote_locked(peer_id);
    pthread_mutex_unlock(&g_rtc_lock);
}

int psn_webrtc_take_offer_update(char *out_sdp, size_t cap) {
    int had = 0;
    pthread_mutex_lock(&g_rtc_lock);
    if (g_offer_update_pending) {
        had = 1;
        g_offer_update_pending = 0;
        if (out_sdp && cap > 0) {
            if (g_pending_offer_has_sdp && g_pending_offer_sdp[0]) {
                snprintf(out_sdp, cap, "%s", g_pending_offer_sdp);
            } else {
                out_sdp[0] = '\0';
            }
        }
        g_pending_offer_has_sdp = 0;
        g_pending_offer_sdp[0] = '\0';
    }
    pthread_mutex_unlock(&g_rtc_lock);
    return had;
}

int psn_webrtc_take_member_event(void) {
    return atomic_exchange(&g_member_event_pending, 0);
}

int psn_webrtc_take_dc_deleted(void) {
    return atomic_exchange(&g_dc_deleted_pending, 0);
}

int psn_webrtc_needs_reconnect(void) {
    return atomic_load(&g_rtc_need_reconnect);
}

void psn_webrtc_nudge_peers(void) {
    atomic_store(&g_bridge_nudge, 1);
}

static void capture_offer_summary(const char *tag, const char *sdp) {
    if (g_sctp_state == 3 || strncmp(g_last_offer_summary, "[bridge", 7) == 0) return;
    size_t o = 0;
    int cands = 0;
    o += (size_t)snprintf(g_last_offer_summary + o, sizeof(g_last_offer_summary) - o, "[%s]\n", tag ? tag : "sdp");
    const char *p = sdp;
    while (p && *p && o + 80 < sizeof(g_last_offer_summary)) {
        const char *eol = strchr(p, '\n');
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        char line[256];
        size_t cl = (llen < sizeof(line) - 1) ? llen : (sizeof(line) - 1);
        memcpy(line, p, cl);
        line[cl] = '\0';
        if (cl > 0 && line[cl - 1] == '\r') line[cl - 1] = '\0';
        if (starts_with(line, "a=candidate:")) {
            cands++;
        } else if (starts_with(line, "a=ice-pwd:") || starts_with(line, "a=ice-ufrag:") ||
                   starts_with(line, "a=fingerprint:") || starts_with(line, "c=IN ") ||
                   starts_with(line, "o=") || starts_with(line, "t=") || starts_with(line, "s=")) {
            /* skip sensitive / verbose lines */
        } else if (line[0]) {
            o += (size_t)snprintf(g_last_offer_summary + o, sizeof(g_last_offer_summary) - o, "%.110s\n", line);
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (o + 32 < sizeof(g_last_offer_summary)) {
        snprintf(g_last_offer_summary + o, sizeof(g_last_offer_summary) - o, "cands=%d", cands);
    }
}

const char *psn_webrtc_last_offer_sdp(void) {
    return g_last_offer_summary;
}

const char *psn_webrtc_dc_log(void) {
    return g_dc_rx_log;
}

int psn_webrtc_remote_dc_events(void) {
    return atomic_load(&g_dc_remote_ready);
}

void psn_webrtc_set_diag(const char *text) {
    if (!text) return;
    snprintf(g_last_offer_summary, sizeof(g_last_offer_summary), "%s", text);
}

int psn_webrtc_start(const char *offer_sdp, char *answer_sdp_out, size_t answer_cap) {
    psn_webrtc_stop();
    bridge_diag_reset();
    {
        char ctxl[160];
        snprintf(ctxl, sizeof(ctxl), "[CTX] own_pid=%.16s aid=%.16s duid_len=%zu",
                 g_bridge_own_peer, g_bridge_account_id, strlen(g_bridge_duid));
        bridge_diag_line(ctxl);
    }
    bridge_diag_sdp("init", offer_sdp);
    pthread_mutex_lock(&g_rtc_lock);
    g_dc_rx_log[0] = '\0';
    g_dc_rx_count = 0;
    g_bridge_remote_count = 0;
    g_bridge_sub_dirty = 0;
    g_pending_offer_sdp[0] = '\0';
    g_pending_offer_has_sdp = 0;
    g_offer_update_pending = 0;
    atomic_store(&g_member_event_pending, 0);
    atomic_store(&g_rtc_need_reconnect, 0);
    pthread_mutex_unlock(&g_rtc_lock);
    atomic_store(&g_dc_remote_ready, 0);
    capture_offer_summary("init", offer_sdp);

    rtc_session_t *s = (rtc_session_t *)calloc(1, sizeof(rtc_session_t));
    if (!s) return -1;
    s->sock_fd = -1;

    if (psn_webrtc_parse_offer(offer_sdp, &s->offer) != 0) {
        free(s);
        return -1;
    }

    mbedtls_entropy_init(&s->entropy);
    mbedtls_ctr_drbg_init(&s->drbg);
    (void)mbedtls_entropy_add_source(&s->entropy, urandom_cb, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    (void)mbedtls_ctr_drbg_seed(&s->drbg, mbedtls_entropy_func, &s->entropy, (const unsigned char *)"rtc", 3);

    if (gen_ecdsa_cert(s, s->local_fp, sizeof(s->local_fp)) != 0) {
        mbedtls_ctr_drbg_free(&s->drbg);
        mbedtls_entropy_free(&s->entropy);
        free(s);
        return -1;
    }

    random_alnum(s->local_ufrag, 8);
    random_alnum(s->local_pwd, 24);
    size_t dummy = 0;
    (void)urandom_cb(NULL, (uint8_t *)&s->ssrc, sizeof(s->ssrc), &dummy);
    s->ssrc |= 0x10000000u;

    s->sock_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (s->sock_fd < 0) {
        mbedtls_x509_crt_free(&s->cert);
        mbedtls_pk_free(&s->key);
        mbedtls_ctr_drbg_free(&s->drbg);
        mbedtls_entropy_free(&s->entropy);
        free(s);
        return -1;
    }

    struct sockaddr_in lsa;
    memset(&lsa, 0, sizeof(lsa));
    lsa.sin_family = AF_INET;
    lsa.sin_addr.s_addr = htonl(INADDR_ANY);
    lsa.sin_port = 0;
    (void)bind(s->sock_fd, (const struct sockaddr *)&lsa, sizeof(lsa));
    socklen_t llen = sizeof(lsa);
    if (getsockname(s->sock_fd, (struct sockaddr *)&lsa, &llen) == 0) {
        s->local_port = ntohs(lsa.sin_port);
    }

    char local_ip[64] = "127.0.0.1";
    int probe_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (probe_fd >= 0) {
        struct sockaddr_in pa;
        memset(&pa, 0, sizeof(pa));
        pa.sin_family = AF_INET;
        pa.sin_port = htons(53);
        (void)inet_pton(AF_INET, "1.1.1.1", &pa.sin_addr);
        if (connect(probe_fd, (const struct sockaddr *)&pa, sizeof(pa)) == 0) {
            socklen_t plen = sizeof(pa);
            if (getsockname(probe_fd, (struct sockaddr *)&pa, &plen) == 0) {
                inet_ntop(AF_INET, &pa.sin_addr, local_ip, sizeof(local_ip));
            }
        }
        close(probe_fd);
    }

    /* Descubrir IP publica/puerto (srflx) en paralelo (3 STUN a la vez -> ~30ms!) */
    char pub_ip[64] = "";
    uint16_t pub_port = 0;
    {
        struct timeval tv_stun = {0, 120000};
        (void)setsockopt(s->sock_fd, SOL_SOCKET, SO_RCVTIMEO, &tv_stun, sizeof(tv_stun));
        uint8_t greq[20];
        memset(greq, 0, sizeof(greq));
        greq[1] = 0x01;
        greq[4] = 0x21; greq[5] = 0x12; greq[6] = 0xa4; greq[7] = 0x42;
        size_t gd = 0;
        (void)urandom_cb(NULL, greq + 8, 12, &gd);
        static const struct {
            const char *ip;
            uint16_t port;
        } stun_srvs[3] = {
            { "162.159.207.0", 3478u },  /* Cloudflare STUN */
            { "74.125.250.129", 19302u }, /* Google STUN */
            { "64.233.163.127", 19302u }  /* Google STUN backup */
        };
        for (int round = 0; round < 2 && pub_port == 0; ++round) {
            for (int si = 0; si < 3; ++si) {
                struct sockaddr_in gsa;
                memset(&gsa, 0, sizeof(gsa));
                gsa.sin_family = AF_INET;
                gsa.sin_port = htons(stun_srvs[si].port);
                (void)inet_pton(AF_INET, stun_srvs[si].ip, &gsa.sin_addr);
                (void)sendto(s->sock_fd, greq, sizeof(greq), 0, (const struct sockaddr *)&gsa, sizeof(gsa));
            }
            for (int rx_try = 0; rx_try < 3 && pub_port == 0; ++rx_try) {
                uint8_t gresp[128];
                ssize_t gr = recvfrom(s->sock_fd, gresp, sizeof(gresp), 0, NULL, NULL);
                if (gr < 28) break;
                if (gresp[0] == 0x01 && gresp[1] == 0x01) {
                    size_t p = 20;
                    while (p + 4 <= (size_t)gr) {
                        uint16_t at = (uint16_t)((gresp[p] << 8) | gresp[p + 1]);
                        uint16_t al = (uint16_t)((gresp[p + 2] << 8) | gresp[p + 3]);
                        if (at == 0x0020u && al >= 8u && p + 4 + al <= (size_t)gr && gresp[p + 5] == 0x01u) {
                            uint16_t xport = (uint16_t)((gresp[p + 6] << 8) | gresp[p + 7]) ^ 0x2112u;
                            uint8_t xip[4] = {
                                (uint8_t)(gresp[p + 8] ^ 0x21u),
                                (uint8_t)(gresp[p + 9] ^ 0x12u),
                                (uint8_t)(gresp[p + 10] ^ 0xa4u),
                                (uint8_t)(gresp[p + 11] ^ 0x42u)
                            };
                            snprintf(pub_ip, sizeof(pub_ip), "%u.%u.%u.%u", xip[0], xip[1], xip[2], xip[3]);
                            pub_port = xport;
                            net_log_printf("[webrtc] srflx=%s:%u (host=%s:%u round=%d)",
                                           pub_ip, (unsigned)pub_port, local_ip, (unsigned)s->local_port, round);
                            break;
                        }
                        p += 4 + ((al + 3u) & ~3u);
                    }
                }
            }
        }
        if (pub_port == 0) net_log_printf("[webrtc] srflx=NONE (host=%s:%u)", local_ip, (unsigned)s->local_port);
        /* Drain any late responses from the other STUN servers so ICE never reads them */
        {
            uint8_t drain[128];
            while (recvfrom(s->sock_fd, drain, sizeof(drain), MSG_DONTWAIT, NULL, NULL) > 0) {}
        }
    }

    snprintf(s->local_ip, sizeof(s->local_ip), "%s", local_ip);
    snprintf(s->pub_ip, sizeof(s->pub_ip), "%s", pub_ip);
    s->pub_port = pub_port;

    if (build_answer(&s->offer, s->local_ufrag, s->local_pwd, s->local_fp,
                                   local_ip, s->local_port, pub_ip, pub_port, s->ssrc, 2u,
                                   answer_sdp_out, answer_cap) != 0) {
        close(s->sock_fd);
        mbedtls_x509_crt_free(&s->cert);
        mbedtls_pk_free(&s->key);
        mbedtls_ctr_drbg_free(&s->drbg);
        mbedtls_entropy_free(&s->entropy);
        free(s);
        return -1;
    }

    memset(&s->peer_sa, 0, sizeof(s->peer_sa));
    s->peer_sa.sin_family = AF_INET;
    s->peer_sa.sin_port = htons(s->offer.remote_port);
    (void)inet_pton(AF_INET, s->offer.remote_ip, &s->peer_sa.sin_addr);

    pthread_mutex_lock(&g_rtc_lock);
    memset(&g_rtc_stats, 0, sizeof(g_rtc_stats));
    snprintf(g_bridge_audio_mid, sizeof(g_bridge_audio_mid), "%s", s->offer.audio_mid[0] ? s->offer.audio_mid : "0");
    snprintf(g_bridge_msid, sizeof(g_bridge_msid), "%08x-4153-4a20-81c3-c90dc2874001", s->ssrc);
    s->origin_version = s->pending_origin_version = 2u;
    s->pending_media_format = media_format(&s->offer);
    s->pending_audio_count = s->offer.audio_count;
    s->pending_tx_ssrc_count = count_tx_ssrcs(&s->offer);
    s->pending_audio_level_ext_id = s->offer.audio_level_ext_id;
    atomic_init(&s->media_format, s->pending_media_format);
    atomic_init(&s->tx_ssrc_count, s->pending_tx_ssrc_count);
    atomic_init(&s->audio_level_ext_id, s->pending_audio_level_ext_id);
    atomic_init(&s->answered, 0);
    update_media_stats(s->pending_media_format);
    snprintf(g_rtc_stats.remote_ip, sizeof(g_rtc_stats.remote_ip), "%s", s->offer.remote_ip);
    g_rtc_stats.remote_port = s->offer.remote_port;
    pthread_mutex_unlock(&g_rtc_lock);

    pthread_mutex_lock(&g_rtc_api_lock);
    if (g_rtc_running || g_sess) {
        g_rtc_stop = 1;
        if (g_rtc_running) {
            pthread_join(g_rtc_tid, NULL);
            g_rtc_running = 0;
        }
        if (g_sess) {
            close(g_sess->sock_fd);
            mbedtls_x509_crt_free(&g_sess->cert);
            mbedtls_pk_free(&g_sess->key);
            mbedtls_ctr_drbg_free(&g_sess->drbg);
            mbedtls_entropy_free(&g_sess->entropy);
            free(g_sess);
            g_sess = NULL;
        }
    }

    g_rtc_stop = 0;
    g_sess = s;
    pthread_attr_t rattr;
    pthread_attr_init(&rattr);
    (void)pthread_attr_setstacksize(&rattr, 512u * 1024u);
    int rtrc = pthread_create(&g_rtc_tid, &rattr, webrtc_thread, s);
    pthread_attr_destroy(&rattr);
    if (rtrc != 0) {
        close(s->sock_fd);
        mbedtls_x509_crt_free(&s->cert);
        mbedtls_pk_free(&s->key);
        mbedtls_ctr_drbg_free(&s->drbg);
        mbedtls_entropy_free(&s->entropy);
        free(s);
        g_sess = NULL;
        pthread_mutex_unlock(&g_rtc_api_lock);
        return -1;
    }

    g_rtc_running = 1;
    pthread_mutex_unlock(&g_rtc_api_lock);
    return 0;
}

void psn_webrtc_mark_answered(void) {
    pthread_mutex_lock(&g_rtc_api_lock);
    if (g_sess) {
        pthread_mutex_lock(&g_rtc_lock);
        atomic_store(&g_sess->media_format, g_sess->pending_media_format);
        atomic_store(&g_sess->tx_ssrc_count, g_sess->pending_tx_ssrc_count);
        atomic_store(&g_sess->audio_level_ext_id, g_sess->pending_audio_level_ext_id);
        g_sess->offer.audio_count = g_sess->pending_audio_count;
        g_sess->origin_version = g_sess->pending_origin_version;
        update_media_stats(g_sess->pending_media_format);
        atomic_store(&g_sess->answered, 1);
        pthread_mutex_unlock(&g_rtc_lock);
        RTC_EVENT("rtc_offer_direction",g_sess->pending_media_format & 3);
    }
    pthread_mutex_unlock(&g_rtc_api_lock);
}

int psn_webrtc_renegotiate(const char *offer_sdp, char *answer_sdp_out, size_t answer_cap) {
    pthread_mutex_lock(&g_rtc_api_lock);
    if (!g_rtc_running || !g_sess || !offer_sdp || !answer_sdp_out) {
        pthread_mutex_unlock(&g_rtc_api_lock);
        return -1;
    }
    psn_webrtc_sdp_t parsed;
    capture_offer_summary("reneg", offer_sdp);
    bridge_diag_sdp("reneg", offer_sdp);
    if (psn_webrtc_parse_offer(offer_sdp, &parsed) != 0) {
        pthread_mutex_unlock(&g_rtc_api_lock);
        return -1;
    }
    const psn_webrtc_sdp_t *current = &g_sess->offer;
    /* The running transport and Opus encoder are retained for direction, track count, or PT updates. */
    if (parsed.opus_rate != current->opus_rate || parsed.has_app != current->has_app ||
        parsed.legacy_sctp != current->legacy_sctp || parsed.remote_sctp_port != current->remote_sctp_port ||
        strcmp(parsed.app_mid, current->app_mid) ||
        strcmp(parsed.remote_ufrag, current->remote_ufrag) || strcmp(parsed.remote_pwd, current->remote_pwd) ||
        strcmp(parsed.remote_fp, current->remote_fp)) {
        pthread_mutex_unlock(&g_rtc_api_lock);
        return -1;
    }
    const int next_format = media_format(&parsed);
    const int changed = (next_format != atomic_load(&g_sess->media_format)) ||
                        (parsed.audio_count != current->audio_count);
    const unsigned version = g_sess->origin_version + (changed ? 1u : 0u);
    int rc = build_answer(&parsed, g_sess->local_ufrag, g_sess->local_pwd,
                                        g_sess->local_fp, g_sess->local_ip, g_sess->local_port,
                                        g_sess->pub_ip, g_sess->pub_port, g_sess->ssrc, version,
                                        answer_sdp_out, answer_cap);
    if (rc == 0) {
        g_sess->pending_media_format = next_format;
        g_sess->pending_audio_count = parsed.audio_count;
        g_sess->pending_tx_ssrc_count = count_tx_ssrcs(&parsed);
        g_sess->pending_audio_level_ext_id = parsed.audio_level_ext_id;
        g_sess->pending_origin_version = version;
    }
    pthread_mutex_unlock(&g_rtc_api_lock);
    return rc;
}

static void psn_webrtc_stop_locked(void) {
    if (!g_rtc_running || !g_sess) return;
    g_rtc_stop = 1;
    pthread_join(g_rtc_tid, NULL);

    close(g_sess->sock_fd);
    mbedtls_x509_crt_free(&g_sess->cert);
    mbedtls_pk_free(&g_sess->key);
    mbedtls_ctr_drbg_free(&g_sess->drbg);
    mbedtls_entropy_free(&g_sess->entropy);
    free(g_sess);
    g_sess = NULL;
    g_rtc_running = 0;

    pthread_mutex_lock(&g_rtc_lock);
    g_rtc_stats.state = WEBRTC_STATE_IDLE;
    clear_all_audio_peers_locked();
    atomic_store(&g_rtc_need_reconnect, 0);
    pthread_mutex_unlock(&g_rtc_lock);
}

void psn_webrtc_stop(void) {
    pthread_mutex_lock(&g_rtc_api_lock);
    psn_webrtc_stop_locked();
    pthread_mutex_unlock(&g_rtc_api_lock);
}

void psn_webrtc_set_mic_gain(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 200) pct = 200;
    g_mic_gain_pct = pct;
    psn_voice_fx_set_gain(pct);
}

void psn_webrtc_set_peer_audio(uint32_t ssrc, int vol_pct, int muted) {
    if (vol_pct < 0) vol_pct = 0;
    if (vol_pct > 200) vol_pct = 200;
    pthread_mutex_lock(&g_rtc_lock);
    for (int i = 0; i < g_rtc_stats.peer_count; ++i) {
        if (g_rtc_stats.peers[i].ssrc == ssrc) {
            g_rtc_stats.peers[i].vol_pct = vol_pct;
            g_rtc_stats.peers[i].muted = muted ? 1 : 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_rtc_lock);
}

void psn_webrtc_get_stats(psn_webrtc_stats_t *out) {
    if (!out) return;
    pthread_mutex_lock(&g_rtc_lock);
    *out = g_rtc_stats;
    out->mic_gain_pct = g_mic_gain_pct;
    pthread_mutex_unlock(&g_rtc_lock);
}
