#include "psn_share.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef PSN_SHARE_PURE_ONLY
#include "net_log.h"
#include "ps5_audio.h"
#include "psn_http.h"
#include "psn_srtp.h"
#include "psn_webrtc.h"
#include "psn_ws.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <mbedtls/ctr_drbg.h>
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
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#endif

size_t psn_h264_depacketize(const uint8_t *rtp_payload,
                            size_t len,
                            uint8_t *out,
                            size_t cap,
                            int *out_is_idr) {
    if (!rtp_payload || len < 1u || !out || cap < 6u) return 0;
    uint8_t nal_type = rtp_payload[0] & 0x1fu;
    static const uint8_t sc[4] = {0x00, 0x00, 0x00, 0x01};
    size_t pos = 0;

    if (nal_type >= 1u && nal_type <= 23u) {
        if (4u + len > cap) return 0;
        memcpy(out, sc, 4u);
        memcpy(out + 4u, rtp_payload, len);
        if (out_is_idr && nal_type == 5u) *out_is_idr = 1;
        return 4u + len;
    }

    if (nal_type == 24u) { /* STAP-A */
        size_t off = 1u;
        while (off + 2u <= len) {
            uint16_t nlen = (uint16_t)((rtp_payload[off] << 8) | rtp_payload[off + 1u]);
            off += 2u;
            if (nlen == 0 || off + nlen > len || pos + 4u + nlen > cap) break;
            memcpy(out + pos, sc, 4u);
            memcpy(out + pos + 4u, rtp_payload + off, nlen);
            if (out_is_idr && (rtp_payload[off] & 0x1fu) == 5u) *out_is_idr = 1;
            pos += 4u + nlen;
            off += nlen;
        }
        return pos;
    }

    if (nal_type == 28u && len >= 2u) { /* FU-A */
        uint8_t fu_hdr = rtp_payload[1];
        uint8_t s_bit = (fu_hdr & 0x80u) ? 1u : 0u;
        uint8_t inner_type = fu_hdr & 0x1fu;
        size_t plen = len - 2u;
        if (s_bit) {
            if (5u + plen > cap) return 0;
            memcpy(out, sc, 4u);
            out[4] = (uint8_t)((rtp_payload[0] & 0xe0u) | inner_type);
            memcpy(out + 5u, rtp_payload + 2u, plen);
            if (out_is_idr && inner_type == 5u) *out_is_idr = 1;
            return 5u + plen;
        } else {
            if (plen > cap) return 0;
            memcpy(out, rtp_payload + 2u, plen);
            return plen;
        }
    }

    return 0;
}

int psn_h264_packetize(const uint8_t *nal,
                       size_t len,
                       size_t max_payload,
                       int end_of_au,
                       psn_rtp_emit_cb_t emit,
                       void *user) {
    if (!nal || len == 0 || max_payload < 3u || !emit) return -1;

    /* Saltar start code Annex-B si viene incluido */
    if (len >= 4u && nal[0] == 0 && nal[1] == 0 && nal[2] == 0 && nal[3] == 1) {
        nal += 4u;
        len -= 4u;
    } else if (len >= 3u && nal[0] == 0 && nal[1] == 0 && nal[2] == 1) {
        nal += 3u;
        len -= 3u;
    }
    if (len == 0) return -1;

    if (len <= max_payload) {
        emit(nal, len, end_of_au ? 1 : 0, user);
        return 1;
    }

    /* Fragmentacion FU-A (NAL type 28) */
    uint8_t nri = nal[0] & 0xe0u;
    uint8_t nal_type = nal[0] & 0x1fu;
    uint8_t fu_indicator = (uint8_t)(nri | 28u);

    const uint8_t *p = nal + 1u;
    size_t rem = len - 1u;
    size_t chunk_max = max_payload - 2u;
    int first = 1;
    int count = 0;

    uint8_t pkt[1500];
    if (max_payload > sizeof(pkt)) chunk_max = sizeof(pkt) - 2u;

    while (rem > 0) {
        size_t take = (rem < chunk_max) ? rem : chunk_max;
        int last = (take == rem);
        uint8_t fu_hdr = (uint8_t)(nal_type | (first ? 0x80u : 0x00u) | (last ? 0x40u : 0x00u));
        pkt[0] = fu_indicator;
        pkt[1] = fu_hdr;
        memcpy(pkt + 2u, p, take);
        emit(pkt, 2u + take, (last && end_of_au) ? 1 : 0, user);
        p += take;
        rem -= take;
        first = 0;
        count++;
    }
    return count;
}

#ifndef PSN_SHARE_PURE_ONLY

#define SHARE_RING_SIZE (2u * 1024u * 1024u)

static pthread_mutex_t g_sh_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_sh_tid;
static int g_sh_running = 0;
static volatile int g_sh_stop = 0;
static psn_share_stats_t g_sh_stats;
static uint8_t *g_vring = NULL;
static uint64_t g_vwrite = 0;

static psn_broadcast_info_t g_info;
static char g_token[4096];

static void vring_push(const uint8_t *data, size_t len) {
    if (!g_vring || len == 0 || len > SHARE_RING_SIZE) return;
    pthread_mutex_lock(&g_sh_lock);
    uint32_t mask = SHARE_RING_SIZE - 1u;
    uint32_t idx = (uint32_t)(g_vwrite & mask);
    size_t first = SHARE_RING_SIZE - idx;
    if (first > len) first = len;
    memcpy(g_vring + idx, data, first);
    if (len > first) memcpy(g_vring, data + first, len - first);
    g_vwrite += len;
    g_sh_stats.video_bytes += len;
    pthread_mutex_unlock(&g_sh_lock);
}

size_t psn_share_read_video(uint8_t *out, size_t max_len, uint64_t *cursor) {
    if (!out || !cursor || max_len == 0 || !g_vring) return 0;
    pthread_mutex_lock(&g_sh_lock);
    uint64_t w = g_vwrite;
    uint64_t c = *cursor;
    if (c == 0 || w - c > SHARE_RING_SIZE) {
        c = (w > 65536u) ? (w - 65536u) : 0;
    }
    uint64_t avail = w - c;
    if (avail == 0) {
        *cursor = w;
        pthread_mutex_unlock(&g_sh_lock);
        return 0;
    }
    size_t n = (avail < max_len) ? (size_t)avail : max_len;
    uint32_t mask = SHARE_RING_SIZE - 1u;
    uint32_t idx = (uint32_t)(c & mask);
    size_t first = SHARE_RING_SIZE - idx;
    if (first > n) first = n;
    memcpy(out, g_vring + idx, first);
    if (n > first) memcpy(out + first, g_vring, n - first);
    *cursor = c + n;
    pthread_mutex_unlock(&g_sh_lock);
    return n;
}

static int jget_str(const char *json, const char *key, char *dst, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return 0;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'r') dst[i++] = '\r';
            else if (*p == 'n') dst[i++] = '\n';
            else dst[i++] = *p;
            p++;
        } else dst[i++] = *p++;
    }
    dst[i] = '\0';
    return 1;
}

static void jescape(const char *src, char *dst, size_t cap) {
    size_t o = 0;
    for (const char *p = src; *p && o + 4 < cap; ++p) {
        if (*p == '\r') { dst[o++] = '\\'; dst[o++] = 'r'; }
        else if (*p == '\n') { dst[o++] = '\\'; dst[o++] = 'n'; }
        else if (*p == '"' || *p == '\\') { dst[o++] = '\\'; dst[o++] = *p; }
        else dst[o++] = *p;
    }
    dst[o] = '\0';
}

static int protoo_rpc(psn_ws_ctx_t *ws, const char *sfu, const char *method,
                      const char *data_json, char *resp_buf, size_t resp_cap) {
    static uint32_t req_id = 1000000001u;
    uint32_t id = req_id++;
    char *msg = (char *)malloc(16384);
    if (!msg) return -1;
    snprintf(msg, 16384,
             "{\"data\":%s,\"destination\":\"%s\",\"id\":%u,\"method\":\"%s\",\"request\":true}",
             data_json, sfu, id, method);
    int rc = psn_ws_send_text(ws, msg, strlen(msg));
    free(msg);
    if (rc != 0) return -1;

    for (int tries = 0; tries < 40 && !g_sh_stop; ++tries) {
        int r = psn_ws_recv_text(ws, resp_buf, resp_cap, 250);
        if (r < 0) return -1;
        if (r == 0) continue;
        if (strstr(resp_buf, "\"response\":true") != NULL) {
            return (strstr(resp_buf, "\"ok\":false") == NULL) ? 0 : -1;
        }
        if (strstr(resp_buf, "\"request\":true") != NULL) {
            char ack[256];
            snprintf(ack, sizeof(ack),
                     "{\"data\":{},\"id\":%u,\"method\":\"mediasoup-notification\",\"ok\":true,\"response\":true}",
                     id);
            (void)psn_ws_send_text(ws, ack, strlen(ack));
        }
    }
    return -1;
}

static int sh_urandom(void *d, unsigned char *out, size_t len, size_t *olen) {
    (void)d;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t g = (fd >= 0) ? read(fd, out, len) : -1;
    if (fd >= 0) close(fd);
    if (g <= 0) {
        uint64_t s = ((uint64_t)time(NULL) << 18) ^ (uint64_t)getpid();
        for (size_t i = 0; i < len; ++i) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; out[i] = (unsigned char)s; }
        *olen = len;
        return 0;
    }
    *olen = (size_t)g;
    return 0;
}

typedef struct {
    int fd;
    struct sockaddr_in psa;
} sh_dtls_io_t;

typedef struct {
    int have_secret;
    unsigned char secret[48];
    size_t secret_len;
    unsigned char randbytes[64];
    mbedtls_tls_prf_types prf_type;
} sh_dtls_exp_t;

static int sh_dtls_send_cb(void *ctx, const unsigned char *buf, size_t len) {
    sh_dtls_io_t *io = (sh_dtls_io_t *)ctx;
    size_t off = 0;
    while (off + 13u <= len) {
        size_t rlen = 13u + (size_t)((buf[off + 11] << 8) | buf[off + 12]);
        if (off + rlen > len) break;
        if (sendto(io->fd, buf + off, rlen, 0, (const struct sockaddr *)&io->psa, sizeof(io->psa)) < 0)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        off += rlen;
    }
    if (off < len) {
        if (sendto(io->fd, buf + off, len - off, 0, (const struct sockaddr *)&io->psa, sizeof(io->psa)) < 0)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return (int)len;
}

static int sh_dtls_recv_cb(void *ctx, unsigned char *buf, size_t len) {
    sh_dtls_io_t *io = (sh_dtls_io_t *)ctx;
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    for (int tries = 0; tries < 8; ++tries) {
        uint8_t tmp[2048];
        ssize_t r = recvfrom(io->fd, tmp, sizeof(tmp), 0, (struct sockaddr *)&from, &flen);
        if (r < 0) return MBEDTLS_ERR_SSL_WANT_READ;
        if (psn_stun_is_packet(tmp, (size_t)r)) {
            if (tmp[0] == 0x00 && tmp[1] == 0x01) {
                uint8_t sr[96];
                size_t sl = psn_stun_build_binding_resp(tmp + 8, from.sin_addr.s_addr, from.sin_port,
                                                        "shpwd1234567890123456789", sr, sizeof(sr));
                if (sl > 0) (void)sendto(io->fd, sr, sl, 0, (const struct sockaddr *)&from, flen);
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

static void sh_dtls_exp_cb(void *p_expkey, mbedtls_ssl_key_export_type type,
                           const unsigned char *secret, size_t secret_len,
                           const unsigned char cr[32], const unsigned char sr[32],
                           mbedtls_tls_prf_types prf_type) {
    sh_dtls_exp_t *e = (sh_dtls_exp_t *)p_expkey;
    if (type == MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET && secret_len <= sizeof(e->secret)) {
        memcpy(e->secret, secret, secret_len);
        e->secret_len = secret_len;
        memcpy(e->randbytes, cr, 32);
        memcpy(e->randbytes + 32, sr, 32);
        e->prf_type = prf_type;
        e->have_secret = 1;
    }
}

static void *share_thread(void *arg) {
    (void)arg;
    psn_http_response_t sr;
    char vsid[96] = "", sdata[2048] = "";

    pthread_mutex_lock(&g_sh_lock);
    g_sh_stats.state = SHARE_STATE_SIGNALING;
    pthread_mutex_unlock(&g_sh_lock);

    if (psn_http_request("GET", "https://bfe-prod.playstation-cloud.com/v1/broadcast/sessionId",
                         "Accept: application/json\r\n", NULL, 0, &sr) != 0 ||
        sr.status_code != 200 || !sr.body || !jget_str(sr.body, "sessionId", vsid, sizeof(vsid))) {
        psn_http_free_response(&sr);
        pthread_mutex_lock(&g_sh_lock);
        g_sh_stats.state = SHARE_STATE_ERROR;
        snprintf(g_sh_stats.last_error, sizeof(g_sh_stats.last_error), "bfe sessionId fallo");
        pthread_mutex_unlock(&g_sh_lock);
        return NULL;
    }
    psn_http_free_response(&sr);

    char aurl[256], abody[4608];
    snprintf(aurl, sizeof(aurl),
             "https://bfe-prod.playstation-cloud.com/v3/broadcast/sessions/%s/authorize/view", vsid);
    snprintf(abody, sizeof(abody),
             "{\"broadcastInfo\":{\"hash\":\"%s\",\"sessionID\":\"%s\",\"sfuID\":\"%s\","
             "\"signalingServerAddress\":\"%s\",\"signalingServerPort\":\"%u\"},"
             "\"npEnvironment\":\"np\",\"partySessionId\":\"%s\",\"platform\":\"MOBILE_APP\","
             "\"sessionId\":\"%s\",\"userToken\":\"%s\"}",
             g_info.hash, g_info.session_id, g_info.sfu_id,
             g_info.sig_host, (unsigned)g_info.sig_port,
             g_info.party_session_id, vsid, g_token);

    psn_http_response_t ar;
    if (psn_http_request("POST", aurl, "Content-Type: application/json\r\nAccept: application/json\r\n",
                         abody, strlen(abody), &ar) != 0 ||
        ar.status_code < 200 || ar.status_code >= 300 || !ar.body ||
        !jget_str(ar.body, "sessionData", sdata, sizeof(sdata))) {
        psn_http_free_response(&ar);
        pthread_mutex_lock(&g_sh_lock);
        g_sh_stats.state = SHARE_STATE_ERROR;
        snprintf(g_sh_stats.last_error, sizeof(g_sh_stats.last_error), "authorize/view fallo");
        pthread_mutex_unlock(&g_sh_lock);
        return NULL;
    }
    psn_http_free_response(&ar);

    char wspath[2200], wserr[128] = "";
    snprintf(wspath, sizeof(wspath), "/?data=%s", sdata);
    psn_ws_ctx_t *ws = psn_ws_connect(g_info.sig_host, g_info.sig_port ? g_info.sig_port : 3443,
                                      wspath, "protoo", wserr, sizeof(wserr));
    if (!ws) {
        pthread_mutex_lock(&g_sh_lock);
        g_sh_stats.state = SHARE_STATE_ERROR;
        snprintf(g_sh_stats.last_error, sizeof(g_sh_stats.last_error), "%s", wserr[0] ? wserr : "WSS fallo");
        pthread_mutex_unlock(&g_sh_lock);
        return NULL;
    }

    char *rbuf = (char *)malloc(32768);
    if (!rbuf) { psn_ws_close(ws); return NULL; }

    char bid[160];
    snprintf(bid, sizeof(bid), "nativeStreamer-%s", g_info.session_id);

    char djson[8192];
    snprintf(djson, sizeof(djson), "{\"broadcastId\":\"%s\",\"method\":\"getProfileInfo\"}", bid);
    if (protoo_rpc(ws, g_info.sfu_id, "mediasoup-request", djson, rbuf, 32768) != 0) {
        free(rbuf); psn_ws_close(ws); return NULL;
    }
    char layer[24] = "s2";
    const char *lp = strstr(rbuf, "\"layerId\"");
    while (lp) {
        (void)jget_str(lp, "layerId", layer, sizeof(layer));
        lp = strstr(lp + 9, "\"layerId\"");
    }
    pthread_mutex_lock(&g_sh_lock);
    snprintf(g_sh_stats.layer, sizeof(g_sh_stats.layer), "%s", layer);
    pthread_mutex_unlock(&g_sh_lock);

    /* Generar certificado ECDSA + SDP recvonly (H.264 + Opus) */
    mbedtls_entropy_context ent; mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context pk; mbedtls_x509_crt crt; mbedtls_x509write_cert wc;
    mbedtls_entropy_init(&ent); mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&pk); mbedtls_x509_crt_init(&crt); mbedtls_x509write_crt_init(&wc);
    (void)mbedtls_entropy_add_source(&ent, sh_urandom, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    (void)mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char *)"sh", 2);
    (void)mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    (void)mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_crt_set_version(&wc, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&wc, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&wc, &pk); mbedtls_x509write_crt_set_issuer_key(&wc, &pk);
    (void)mbedtls_x509write_crt_set_subject_name(&wc, "CN=WebRTC");
    (void)mbedtls_x509write_crt_set_issuer_name(&wc, "CN=WebRTC");
    (void)mbedtls_x509write_crt_set_validity(&wc, "20240101000000", "20340101000000");
    uint8_t ser[8] = {2,3,4,5,6,7,8,9};
    (void)mbedtls_x509write_crt_set_serial_raw(&wc, ser, sizeof(ser));
    uint8_t der[2048];
    int dlen = mbedtls_x509write_crt_der(&wc, der, sizeof(der), mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_crt_free(&wc);
    const uint8_t *ds = der + sizeof(der) - (size_t)dlen;
    (void)mbedtls_x509_crt_parse_der(&crt, ds, (size_t)dlen);
    uint8_t sha[32]; mbedtls_sha256(ds, (size_t)dlen, sha, 0);
    char fp[128] = ""; size_t fppos = 0;
    for (int i = 0; i < 32; ++i) fppos += (size_t)snprintf(fp + fppos, sizeof(fp) - fppos, "%s%02X", i ? ":" : "", sha[i]);

    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    uint16_t lport = 50002u;
    char lip[64] = "127.0.0.1", pub_ip[64] = "";
    uint16_t pub_port = 0;
    if (ufd >= 0) {
        struct sockaddr_in lsa;
        memset(&lsa, 0, sizeof(lsa));
        lsa.sin_family = AF_INET;
        lsa.sin_addr.s_addr = htonl(INADDR_ANY);
        (void)bind(ufd, (const struct sockaddr *)&lsa, sizeof(lsa));
        socklen_t llen = sizeof(lsa);
        if (getsockname(ufd, (struct sockaddr *)&lsa, &llen) == 0) lport = ntohs(lsa.sin_port);
        struct timeval tv_s = {0, 250000};
        (void)setsockopt(ufd, SOL_SOCKET, SO_RCVTIMEO, &tv_s, sizeof(tv_s));
        uint8_t greq[20];
        memset(greq, 0, sizeof(greq));
        greq[1] = 0x01; greq[4] = 0x21; greq[5] = 0x12; greq[6] = 0xa4; greq[7] = 0x42;
        size_t gd = 0; (void)sh_urandom(NULL, greq + 8, 12, &gd);
        struct sockaddr_in gsa;
        memset(&gsa, 0, sizeof(gsa));
        gsa.sin_family = AF_INET; gsa.sin_port = htons(19302); (void)inet_pton(AF_INET, "74.125.250.129", &gsa.sin_addr);
        for (int t = 0; t < 3 && pub_port == 0; ++t) {
            (void)sendto(ufd, greq, sizeof(greq), 0, (const struct sockaddr *)&gsa, sizeof(gsa));
            uint8_t gresp[128];
            ssize_t gr = recvfrom(ufd, gresp, sizeof(gresp), 0, NULL, NULL);
            if (gr >= 28 && gresp[0] == 0x01 && gresp[1] == 0x01) {
                size_t p = 20;
                while (p + 4 <= (size_t)gr) {
                    uint16_t at = (uint16_t)((gresp[p] << 8) | gresp[p + 1]);
                    uint16_t al = (uint16_t)((gresp[p + 2] << 8) | gresp[p + 3]);
                    if (at == 0x0020u && al >= 8u && p + 4 + al <= (size_t)gr && gresp[p + 5] == 0x01u) {
                        pub_port = (uint16_t)((gresp[p + 6] << 8) | gresp[p + 7]) ^ 0x2112u;
                        snprintf(pub_ip, sizeof(pub_ip), "%u.%u.%u.%u",
                                 (uint8_t)(gresp[p + 8] ^ 0x21u), (uint8_t)(gresp[p + 9] ^ 0x12u),
                                 (uint8_t)(gresp[p + 10] ^ 0xa4u), (uint8_t)(gresp[p + 11] ^ 0x42u));
                        break;
                    }
                    p += 4 + ((al + 3u) & ~3u);
                }
            }
        }
    }
    char srflx_cand[160] = "";
    if (pub_ip[0] && pub_port > 0) {
        snprintf(srflx_cand, sizeof(srflx_cand),
                 "a=candidate:2 1 udp 1694498815 %s %u typ srflx raddr %s rport %u\r\n",
                 pub_ip, (unsigned)pub_port, lip, (unsigned)lport);
    }

    char local_sdp[2048], esc_sdp[3072];
    snprintf(local_sdp, sizeof(local_sdp),
             "v=0\r\no=- 12345 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
             "a=group:BUNDLE 0 1\r\n"
             "m=video %u UDP/TLS/RTP/SAVPF 96\r\nc=IN IP4 0.0.0.0\r\n"
             "a=ice-ufrag:shuf1234\r\na=ice-pwd:shpwd1234567890123456789\r\n"
             "a=fingerprint:sha-256 %s\r\na=setup:active\r\na=mid:0\r\na=recvonly\r\na=rtcp-mux\r\n"
             "a=rtpmap:96 H264/90000\r\na=fmtp:96 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n"
             "a=candidate:1 1 udp 2130706431 %s %u typ host\r\n%s"
             "m=audio %u UDP/TLS/RTP/SAVPF 111\r\nc=IN IP4 0.0.0.0\r\n"
             "a=ice-ufrag:shuf1234\r\na=ice-pwd:shpwd1234567890123456789\r\n"
             "a=fingerprint:sha-256 %s\r\na=setup:active\r\na=mid:1\r\na=recvonly\r\na=rtcp-mux\r\n"
             "a=rtpmap:111 opus/48000/2\r\n",
             (unsigned)lport, fp, lip, (unsigned)lport, srflx_cand, (unsigned)lport, fp);
    jescape(local_sdp, esc_sdp, sizeof(esc_sdp));

    snprintf(djson, sizeof(djson),
             "{\"broadcastId\":\"%s\",\"method\":\"createTransport\",\"peerId\":\"%s\","
             "\"initProfile\":\"%s\",\"kind\":\"audio_video\",\"localSDP\":\"%s\",\"preferredProfile\":\"%s\"}",
             bid, vsid, layer, esc_sdp, layer);
    if (protoo_rpc(ws, g_info.sfu_id, "mediasoup-request", djson, rbuf, 32768) != 0) {
        free(rbuf); psn_ws_close(ws); return NULL;
    }

    const char *tdata = strstr(rbuf, "\"data\"");
    if (!tdata) { free(rbuf); psn_ws_close(ws); return NULL; }
    tdata = strchr(tdata, '{');
    snprintf(djson, sizeof(djson),
             "{\"broadcastId\":\"%s\",\"method\":\"createRemoteSDPChrome\",\"peerId\":\"%s\","
             "\"kinds\":[\"video\",\"audio\"],\"localSDP\":\"%s\",\"transportRemoteParameters\":%s}",
             bid, vsid, esc_sdp, tdata ? tdata : "{}");
    /* Recortar llave extra del mensaje padre si existe */
    char *rsdp = (char *)malloc(8192);
    if (rsdp && protoo_rpc(ws, g_info.sfu_id, "mediasoup-request", djson, rbuf, 32768) == 0 &&
        jget_str(rbuf, "remoteSDP", rsdp, 8192)) {

        snprintf(djson, sizeof(djson),
                 "{\"broadcastId\":\"%s\",\"method\":\"updateTransport\",\"peerId\":\"%s\",\"localSDP\":\"%s\"}",
                 bid, vsid, esc_sdp);
        (void)protoo_rpc(ws, g_info.sfu_id, "mediasoup-notification", djson, rbuf, 32768);

        snprintf(djson, sizeof(djson),
                 "{\"broadcastId\":\"%s\",\"method\":\"enableConsumer\",\"peerId\":\"%s\",\"kind\":\"audio_video\"}",
                 bid, vsid);
        (void)protoo_rpc(ws, g_info.sfu_id, "mediasoup-request", djson, rbuf, 32768);

        psn_webrtc_sdp_t rs;
        if (ufd >= 0 && psn_webrtc_parse_offer(rsdp, &rs) == 0) {
            struct timeval tv_i = {0, 20000};
            (void)setsockopt(ufd, SOL_SOCKET, SO_RCVTIMEO, &tv_i, sizeof(tv_i));
            struct sockaddr_in psa;
            memset(&psa, 0, sizeof(psa));
            psa.sin_family = AF_INET;
            psa.sin_port = htons(rs.remote_port);
            (void)inet_pton(AF_INET, rs.remote_ip, &psa.sin_addr);

            pthread_mutex_lock(&g_sh_lock);
            g_sh_stats.state = SHARE_STATE_ICE;
            pthread_mutex_unlock(&g_sh_lock);

            char uname[128];
            snprintf(uname, sizeof(uname), "%s:shuf1234", rs.remote_ufrag);
            uint8_t stun_pkt[160], txn[12];
            size_t dummy = 0;
            (void)sh_urandom(NULL, txn, sizeof(txn), &dummy);
            size_t slen = psn_stun_build_binding_req(txn, uname, rs.remote_pwd,
                                                     0x2233445566778899ULL, stun_pkt, sizeof(stun_pkt));
            int ice_ok = 0;
            for (int i = 0; i < 60 && !g_sh_stop && !ice_ok; ++i) {
                (void)sendto(ufd, stun_pkt, slen, 0, (const struct sockaddr *)&psa, sizeof(psa));
                for (int w = 0; w < 5 && !g_sh_stop; ++w) {
                    uint8_t rx[512];
                    struct sockaddr_in from; socklen_t flen = sizeof(from);
                    ssize_t r = recvfrom(ufd, rx, sizeof(rx), 0, (struct sockaddr *)&from, &flen);
                    if (r >= 20 && psn_stun_is_packet(rx, (size_t)r)) {
                        uint16_t mt = (uint16_t)((rx[0] << 8) | rx[1]);
                        if (mt == 0x0101u) { psa = from; ice_ok = 1; break; }
                        if (mt == 0x0001u) {
                            uint8_t sr2[96];
                            size_t sl2 = psn_stun_build_binding_resp(rx + 8, from.sin_addr.s_addr, from.sin_port,
                                                                     "shpwd1234567890123456789", sr2, sizeof(sr2));
                            if (sl2 > 0) (void)sendto(ufd, sr2, sl2, 0, (const struct sockaddr *)&from, flen);
                            psa = from; ice_ok = 1; break;
                        }
                    }
                }
            }

            int dtls_ok = 0;
            uint8_t key_mat[60];
            if (ice_ok && !g_sh_stop) {
                pthread_mutex_lock(&g_sh_lock);
                g_sh_stats.state = SHARE_STATE_DTLS;
                pthread_mutex_unlock(&g_sh_lock);

                mbedtls_ssl_context ssl; mbedtls_ssl_config conf; mbedtls_timing_delay_context timer;
                mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf);
                static const int sh_cs[] = {
                    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
                    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, 0
                };
                static const mbedtls_ssl_srtp_profile sh_prof[] = {
                    MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET
                };
                sh_dtls_io_t io = { ufd, psa };
                sh_dtls_exp_t exp; memset(&exp, 0, sizeof(exp));
                if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                                MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                                MBEDTLS_SSL_PRESET_DEFAULT) == 0) {
                    mbedtls_ssl_conf_ciphersuites(&conf, sh_cs);
                    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
                    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
                    (void)mbedtls_ssl_conf_own_cert(&conf, &crt, &pk);
                    (void)mbedtls_ssl_conf_dtls_srtp_protection_profiles(&conf, sh_prof);
                    if (mbedtls_ssl_setup(&ssl, &conf) == 0) {
                        mbedtls_ssl_set_bio(&ssl, &io, sh_dtls_send_cb, sh_dtls_recv_cb, NULL);
                        mbedtls_ssl_set_timer_cb(&ssl, &timer, mbedtls_timing_set_delay, mbedtls_timing_get_delay);
                        mbedtls_ssl_set_export_keys_cb(&ssl, sh_dtls_exp_cb, &exp);
                        for (int st = 0; st < 200 && !g_sh_stop; ++st) {
                            int hrc = mbedtls_ssl_handshake(&ssl);
                            if (hrc == 0) {
                                mbedtls_dtls_srtp_info sinfo;
                                mbedtls_ssl_get_dtls_srtp_negotiation_result(&ssl, &sinfo);
                                if (sinfo.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile) == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80 &&
                                    exp.have_secret &&
                                    mbedtls_ssl_tls_prf(exp.prf_type, exp.secret, exp.secret_len,
                                                        "EXTRACTOR-dtls_srtp", exp.randbytes, 64,
                                                        key_mat, sizeof(key_mat)) == 0) {
                                    dtls_ok = 1;
                                }
                                break;
                            }
                            if (hrc != MBEDTLS_ERR_SSL_WANT_READ && hrc != MBEDTLS_ERR_SSL_WANT_WRITE) break;
                            usleep(15000u);
                        }
                    }
                }
                mbedtls_ssl_config_free(&conf);
                mbedtls_ssl_free(&ssl);
            }

            psn_srtp_ctx_t srtp;
            if (dtls_ok && psn_srtp_init(&srtp, key_mat, 1) == 0) {
                pthread_mutex_lock(&g_sh_lock);
                g_sh_stats.state = SHARE_STATE_STREAMING;
                pthread_mutex_unlock(&g_sh_lock);
                net_log_printf("[share] DTLS-SRTP OK -> recibiendo video %s:%u layer=%s",
                               rs.remote_ip, (unsigned)rs.remote_port, layer);

                uint8_t *h264_buf = (uint8_t *)malloc(65536u);
                uint64_t last_stun = 0;
                while (h264_buf && !g_sh_stop) {
                    uint64_t now = (uint64_t)time(NULL);
                    if (now != last_stun) {
                        (void)sendto(ufd, stun_pkt, slen, 0, (const struct sockaddr *)&psa, sizeof(psa));
                        last_stun = now;
                    }
                    uint8_t rx[2048];
                    ssize_t r = recvfrom(ufd, rx, sizeof(rx), 0, NULL, NULL);
                    if (r > 12 && rx[0] >= 128u && rx[0] <= 191u && (rx[1] < 200u || rx[1] > 206u)) {
                        uint8_t pt[2048];
                        size_t pt_len = 0;
                        if (psn_srtp_unprotect(&srtp, rx, (size_t)r, pt, sizeof(pt), &pt_len) == 0 && pt_len > 12u) {
                            uint8_t ptype = pt[1] & 0x7fu;
                            size_t hdr = 12u + ((size_t)(pt[0] & 0x0fu) * 4u);
                            if ((pt[0] & 0x10u) && pt_len >= hdr + 4u) {
                                hdr += 4u + ((size_t)((pt[hdr + 2] << 8) | pt[hdr + 3]) * 4u);
                            }
                            if (pt_len > hdr && ptype != 111u) {
                                int idr = 0;
                                size_t n = psn_h264_depacketize(pt + hdr, pt_len - hdr, h264_buf, 65536u, &idr);
                                if (n > 0) {
                                    vring_push(h264_buf, n);
                                    pthread_mutex_lock(&g_sh_lock);
                                    g_sh_stats.video_packets++;
                                    pthread_mutex_unlock(&g_sh_lock);
                                }
                            }
                        }
                    }
                    int wsr = psn_ws_recv_text(ws, rbuf, 32768, 5);
                    if (wsr < 0) break;
                }
                free(h264_buf);
            } else if (!g_sh_stop) {
                pthread_mutex_lock(&g_sh_lock);
                g_sh_stats.state = SHARE_STATE_ERROR;
                snprintf(g_sh_stats.last_error, sizeof(g_sh_stats.last_error),
                         ice_ok ? "Share DTLS-SRTP fallo" : "Share ICE timeout");
                pthread_mutex_unlock(&g_sh_lock);
            }
        }
        if (ufd >= 0) close(ufd);
    }

    while (!g_sh_stop) {
        int r = psn_ws_recv_text(ws, rbuf, 32768, 250);
        if (r < 0) break;
        usleep(50000u);
    }

    free(rsdp);
    free(rbuf);
    psn_ws_close(ws);
    mbedtls_x509_crt_free(&crt);
    mbedtls_pk_free(&pk);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    return NULL;
}

int psn_share_start(const psn_broadcast_info_t *info, const char *access_token) {
    if (!info || !access_token || !access_token[0]) return -1;
    psn_share_stop();
    if (!g_vring) g_vring = (uint8_t *)malloc(SHARE_RING_SIZE);
    if (!g_vring) return -1;
    g_vwrite = 0;

    pthread_mutex_lock(&g_sh_lock);
    memset(&g_sh_stats, 0, sizeof(g_sh_stats));
    g_info = *info;
    snprintf(g_token, sizeof(g_token), "%s", access_token);
    pthread_mutex_unlock(&g_sh_lock);

    g_sh_stop = 0;
    pthread_attr_t sattr;
    pthread_attr_init(&sattr);
    (void)pthread_attr_setstacksize(&sattr, 512u * 1024u);
    int strc = pthread_create(&g_sh_tid, &sattr, share_thread, NULL);
    pthread_attr_destroy(&sattr);
    if (strc != 0) return -1;
    g_sh_running = 1;
    return 0;
}

void psn_share_stop(void) {
    if (!g_sh_running) return;
    g_sh_stop = 1;
    pthread_join(g_sh_tid, NULL);
    g_sh_running = 0;
    pthread_mutex_lock(&g_sh_lock);
    g_sh_stats.state = SHARE_STATE_IDLE;
    pthread_mutex_unlock(&g_sh_lock);
}

void psn_share_get_stats(psn_share_stats_t *out) {
    if (!out) return;
    pthread_mutex_lock(&g_sh_lock);
    *out = g_sh_stats;
    pthread_mutex_unlock(&g_sh_lock);
}

#endif
