#include "psn_ws.h"
#include "psn_http.h"

#ifndef PSN_WS_NO_TLS
#include "psn_ca_roots.h"
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/sha1.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

size_t psn_ws_build_frame(uint8_t opcode,
                          const uint8_t *payload,
                          size_t len,
                          const uint8_t mask_key[4],
                          uint8_t *out,
                          size_t cap) {
    if (!out || !mask_key) return 0;
    size_t hdr = 2u + 4u;
    if (len >= 126u && len <= 65535u) hdr += 2u;
    else if (len > 65535u) hdr += 8u;
    if (hdr + len > cap) return 0;

    out[0] = (uint8_t)(0x80u | (opcode & 0x0fu));
    size_t pos = 2u;
    if (len < 126u) {
        out[1] = (uint8_t)(0x80u | len);
    } else if (len <= 65535u) {
        out[1] = (uint8_t)(0x80u | 126u);
        out[2] = (uint8_t)(len >> 8);
        out[3] = (uint8_t)(len & 0xffu);
        pos = 4u;
    } else {
        out[1] = (uint8_t)(0x80u | 127u);
        for (int i = 0; i < 8; ++i) {
            out[2 + i] = (uint8_t)(((uint64_t)len >> (56 - i * 8)) & 0xffu);
        }
        pos = 10u;
    }
    memcpy(out + pos, mask_key, 4u);
    pos += 4u;
    for (size_t i = 0; i < len; ++i) {
        out[pos + i] = (uint8_t)(payload[i] ^ mask_key[i & 3u]);
    }
    return pos + len;
}

int psn_ws_parse_frame_hdr(const uint8_t *buf,
                           size_t len,
                           uint8_t *out_opcode,
                           uint64_t *out_payload_len,
                           size_t *out_hdr_len) {
    if (!buf || len < 2u || !out_opcode || !out_payload_len || !out_hdr_len) return -1;
    *out_opcode = buf[0] & 0x0fu;
    uint8_t b1 = buf[1] & 0x7fu;
    size_t pos = 2u;
    uint64_t plen = b1;
    if (b1 == 126u) {
        if (len < 4u) return -1;
        plen = ((uint64_t)buf[2] << 8) | buf[3];
        pos = 4u;
    } else if (b1 == 127u) {
        if (len < 10u) return -1;
        plen = 0;
        for (int i = 0; i < 8; ++i) plen = (plen << 8) | buf[2 + i];
        pos = 10u;
    }
    if (buf[1] & 0x80u) pos += 4u; /* masked */
    *out_payload_len = plen;
    *out_hdr_len = pos;
    return 0;
}

#ifndef PSN_WS_NO_TLS

struct psn_ws_ctx {
    int fd;
    uint64_t last_rx_ms;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    mbedtls_x509_crt cacert;
};

static uint64_t ws_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    }
    return (uint64_t)time(NULL) * 1000u;
}

static int ws_urandom(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t g = 0;
    if (fd >= 0) {
        g = read(fd, output, len);
        close(fd);
    }
    if (g <= 0) {
        uint64_t s = ((uint64_t)time(NULL) << 17) ^ (uint64_t)getpid();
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

static int ws_bio_send(void *ctx, const unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t w = send(fd, buf, len, 0);
    if (w < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : -1;
    return (int)w;
}

static int ws_bio_recv(void *ctx, unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t r = recv(fd, buf, len, 0);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : -1;
    if (r == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return (int)r;
}

static int ssl_read_exact(mbedtls_ssl_context *ssl, uint8_t *buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int r = mbedtls_ssl_read(ssl, buf + got, len - got);
        if (r > 0) got += (size_t)r;
        else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return -2;
        else return -1;
    }
    return 0;
}

psn_ws_ctx_t *psn_ws_connect_ex(const char *host,
                                uint16_t port,
                                const char *path,
                                const char *subprotocol,
                                const char *extra_headers,
                                char *err_buf,
                                size_t err_cap) {
    uint32_t ip_be = 0;
    char src[32] = "";
    if (psn_dns_resolve_ipv4(host, &ip_be, src, sizeof(src)) != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "WS DNS fallo: %s", host);
        return NULL;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;

    struct timeval tv;
    tv.tv_sec = 8;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = ip_be;
    if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "WS connect fallo");
        close(fd);
        return NULL;
    }

    psn_ws_ctx_t *ws = (psn_ws_ctx_t *)calloc(1, sizeof(psn_ws_ctx_t));
    if (!ws) { close(fd); return NULL; }
    ws->fd = fd;

    mbedtls_ssl_init(&ws->ssl);
    mbedtls_ssl_config_init(&ws->conf);
    mbedtls_ctr_drbg_init(&ws->drbg);
    mbedtls_entropy_init(&ws->entropy);
    mbedtls_x509_crt_init(&ws->cacert);

    (void)mbedtls_entropy_add_source(&ws->entropy, ws_urandom, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    (void)mbedtls_ctr_drbg_seed(&ws->drbg, mbedtls_entropy_func, &ws->entropy, (const unsigned char *)"ws", 2);
    (void)mbedtls_x509_crt_parse(&ws->cacert, (const unsigned char *)PSN_CA_ROOTS_PEM, sizeof(PSN_CA_ROOTS_PEM));

    if (mbedtls_ssl_config_defaults(&ws->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        psn_ws_close(ws);
        return NULL;
    }
    mbedtls_ssl_conf_authmode(&ws->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&ws->conf, &ws->cacert, NULL);
    mbedtls_ssl_conf_rng(&ws->conf, mbedtls_ctr_drbg_random, &ws->drbg);

    if (mbedtls_ssl_setup(&ws->ssl, &ws->conf) != 0) {
        psn_ws_close(ws);
        return NULL;
    }
    (void)mbedtls_ssl_set_hostname(&ws->ssl, host);
    mbedtls_ssl_set_bio(&ws->ssl, &ws->fd, ws_bio_send, ws_bio_recv, NULL);

    int rc = 0;
    while ((rc = mbedtls_ssl_handshake(&ws->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (err_buf) snprintf(err_buf, err_cap, "WS TLS=-0x%x", (unsigned)(-rc));
            psn_ws_close(ws);
            return NULL;
        }
    }

    char host_hdr[256];
    if (port == 443u || port == 80u) snprintf(host_hdr, sizeof(host_hdr), "%s", host);
    else snprintf(host_hdr, sizeof(host_hdr), "%s:%u", host, (unsigned)port);

    char req[4096];
    int hlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Upgrade: websocket\r\n"
                        "Connection: Upgrade\r\n"
                        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                        "Sec-WebSocket-Version: 13\r\n"
                        "%s%s%s%s\r\n",
                        path, host_hdr,
                        subprotocol ? "Sec-WebSocket-Protocol: " : "",
                        subprotocol ? subprotocol : "",
                        subprotocol ? "\r\n" : "",
                        extra_headers ? extra_headers : "");
    size_t off = 0;
    while (off < (size_t)hlen) {
        int w = mbedtls_ssl_write(&ws->ssl, (const unsigned char *)req + off, (size_t)hlen - off);
        if (w > 0) off += (size_t)w;
        else if (w != MBEDTLS_ERR_SSL_WANT_READ && w != MBEDTLS_ERR_SSL_WANT_WRITE) {
            psn_ws_close(ws);
            return NULL;
        }
    }

    char resp[2048];
    size_t rlen = 0;
    while (rlen < sizeof(resp) - 1) {
        int r = mbedtls_ssl_read(&ws->ssl, (unsigned char *)resp + rlen, 1);
        if (r > 0) {
            rlen += (size_t)r;
            resp[rlen] = '\0';
            if (rlen >= 4 && strcmp(resp + rlen - 4, "\r\n\r\n") == 0) break;
        } else if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
            break;
        }
    }
    if (strstr(resp, "101") == NULL) {
        if (err_buf) snprintf(err_buf, err_cap, "WS upgrade fallo");
        psn_ws_close(ws);
        return NULL;
    }

    ws->last_rx_ms = ws_now_ms();
    return ws;
}

psn_ws_ctx_t *psn_ws_connect(const char *host,
                             uint16_t port,
                             const char *path,
                             const char *subprotocol,
                             char *err_buf,
                             size_t err_cap) {
    return psn_ws_connect_ex(host, port, path, subprotocol, NULL, err_buf, err_cap);
}

int psn_ws_send_text(psn_ws_ctx_t *ws, const char *text, size_t len) {
    if (!ws || !text) return -1;
    uint8_t *frame = (uint8_t *)malloc(len + 16u);
    if (!frame) return -1;
    uint8_t mk[4] = {0x12, 0x34, 0x56, 0x78};
    size_t d = 0;
    (void)ws_urandom(NULL, mk, 4, &d);
    size_t flen = psn_ws_build_frame(0x1u, (const uint8_t *)text, len, mk, frame, len + 16u);
    size_t off = 0;
    int rc = 0;
    while (off < flen) {
        int w = mbedtls_ssl_write(&ws->ssl, frame + off, flen - off);
        if (w > 0) off += (size_t)w;
        else if (w != MBEDTLS_ERR_SSL_WANT_READ && w != MBEDTLS_ERR_SSL_WANT_WRITE) { rc = -1; break; }
    }
    free(frame);
    return rc;
}

int psn_ws_send_ping(psn_ws_ctx_t *ws) {
    if (!ws) return -1;
    uint8_t mk[4] = {0x31, 0x41, 0x59, 0x26};
    size_t d = 0;
    (void)ws_urandom(NULL, mk, 4, &d);
    uint8_t frame[16];
    size_t flen = psn_ws_build_frame(0x9u, (const uint8_t *)"", 0u, mk, frame, sizeof(frame));
    size_t off = 0;
    while (off < flen) {
        int w = mbedtls_ssl_write(&ws->ssl, frame + off, flen - off);
        if (w > 0) off += (size_t)w;
        else if (w != MBEDTLS_ERR_SSL_WANT_READ && w != MBEDTLS_ERR_SSL_WANT_WRITE) return -1;
    }
    return 0;
}

uint64_t psn_ws_last_rx_age_ms(psn_ws_ctx_t *ws) {
    if (!ws) return 0;
    uint64_t now = ws_now_ms();
    return (now >= ws->last_rx_ms) ? (now - ws->last_rx_ms) : 0u;
}

int psn_ws_recv_text(psn_ws_ctx_t *ws, char *out, size_t cap, int timeout_ms) {
    if (!ws || !out || cap < 2u) return -1;
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)setsockopt(ws->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    for (;;) {
        uint8_t h[2];
        int r = ssl_read_exact(&ws->ssl, h, 2);
        if (r == -2) return 0; /* timeout */
        if (r < 0) return -1;

        uint8_t op = h[0] & 0x0fu;
        uint8_t b1 = h[1] & 0x7fu;
        uint64_t plen = b1;
        if (b1 == 126u) {
            uint8_t ext[2];
            if (ssl_read_exact(&ws->ssl, ext, 2) < 0) return -1;
            plen = ((uint64_t)ext[0] << 8) | ext[1];
        } else if (b1 == 127u) {
            uint8_t ext[8];
            if (ssl_read_exact(&ws->ssl, ext, 8) < 0) return -1;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | ext[i];
        }
        if (plen > 256u * 1024u) return -1;
        uint8_t *p = (uint8_t *)malloc((size_t)plen + 1u);
        if (!p) return -1;
        if (plen > 0 && ssl_read_exact(&ws->ssl, p, (size_t)plen) < 0) {
            free(p);
            return -1;
        }
        p[plen] = '\0';

        if (op == 0x8u) { /* close */
            free(p);
            return -1;
        }
        ws->last_rx_ms = ws_now_ms();
        if (op == 0xau) { /* pong */
            free(p);
            return 0;
        }
        if (op == 0x9u) { /* ping -> pong */
            uint8_t mk[4] = {0x21, 0x43, 0x65, 0x87};
            size_t d = 0;
            (void)ws_urandom(NULL, mk, 4, &d);
            uint8_t pong[144];
            if (plen <= 125u) {
                size_t fl = psn_ws_build_frame(0xau, p, (size_t)plen, mk, pong, sizeof(pong));
                (void)mbedtls_ssl_write(&ws->ssl, pong, fl);
            }
            free(p);
            continue;
        }
        if (op == 0x1u || op == 0x2u) {
            size_t c = ((size_t)plen < cap - 1u) ? (size_t)plen : (cap - 1u);
            memcpy(out, p, c);
            out[c] = '\0';
            free(p);
            return (int)c;
        }
        free(p);
    }
}

void psn_ws_close(psn_ws_ctx_t *ws) {
    if (!ws) return;
    if (ws->fd >= 0) close(ws->fd);
    mbedtls_x509_crt_free(&ws->cacert);
    mbedtls_entropy_free(&ws->entropy);
    mbedtls_ctr_drbg_free(&ws->drbg);
    mbedtls_ssl_config_free(&ws->conf);
    mbedtls_ssl_free(&ws->ssl);
    free(ws);
}

#else

psn_ws_ctx_t *psn_ws_connect_ex(const char *h, uint16_t p, const char *pa, const char *sp, const char *eh, char *eb, size_t ec) {
    (void)h; (void)p; (void)pa; (void)sp; (void)eh; (void)eb; (void)ec; return NULL;
}
psn_ws_ctx_t *psn_ws_connect(const char *h, uint16_t p, const char *pa, const char *sp, char *eb, size_t ec) {
    (void)h; (void)p; (void)pa; (void)sp; (void)eb; (void)ec; return NULL;
}
int psn_ws_send_text(psn_ws_ctx_t *ws, const char *t, size_t l) { (void)ws; (void)t; (void)l; return -1; }
int psn_ws_send_ping(psn_ws_ctx_t *ws) { (void)ws; return -1; }
uint64_t psn_ws_last_rx_age_ms(psn_ws_ctx_t *ws) { (void)ws; return 0; }
int psn_ws_recv_text(psn_ws_ctx_t *ws, char *o, size_t c, int to) { (void)ws; (void)o; (void)c; (void)to; return -1; }
void psn_ws_close(psn_ws_ctx_t *ws) { (void)ws; }

#endif
