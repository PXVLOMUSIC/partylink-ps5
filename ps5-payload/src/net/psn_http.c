#include "psn_http.h"
#include "net_log.h"

#ifndef PSN_HTTP_NO_TLS
#include "psn_ca_roots.h"
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#endif

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int is_sinkhole_ip(uint32_t ip_be) {
    uint32_t ip = ntohl(ip_be);
    if (ip == 0u) return 1;
    if ((ip & 0xff000000u) == 0x7f000000u) return 1; /* 127.0.0.0/8 loopback */
    if ((ip & 0xff000000u) == 0x0a000000u) return 1; /* 10.0.0.0/8 RFC1918 */
    if ((ip & 0xfff00000u) == 0xac100000u) return 1; /* 172.16.0.0/12 RFC1918 */
    if ((ip & 0xffff0000u) == 0xc0a80000u) return 1; /* 192.168.0.0/16 RFC1918 */
    if ((ip & 0xffff0000u) == 0xa9fe0000u) return 1; /* 169.254.0.0/16 link-local */
    /* Known PS4/PS5 homebrew sinkhole DNS IPs (NanoDNS/Nomadic, Al-Azif, update blockers) */
    if (ip == 0x3ed22675u) return 1; /* 62.210.38.117 (NanoDNS / Nomadic) */
    if (ip == 0xa5e35391u) return 1; /* 165.227.83.145 (Al-Azif primary) */
    if (ip == 0xc0f1dd4fu) return 1; /* 192.241.221.79 (Al-Azif secondary) */
    if (ip == 0xa8eb5c6cu) return 1; /* 168.235.92.108 (PS update blocker) */
    return 0;
}

size_t psn_dns_build_query(const char *host, uint16_t tx_id, uint8_t *out, size_t cap) {
    if (!host || !out || cap < 18) return 0;
    memset(out, 0, 12);
    out[0] = (uint8_t)(tx_id >> 8);
    out[1] = (uint8_t)(tx_id & 0xffu);
    out[2] = 0x01u; /* RD=1 */
    out[5] = 0x01u; /* QDCOUNT=1 */

    size_t pos = 12;
    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        if (llen == 0 || llen > 63 || pos + 1 + llen + 5 > cap) {
            return 0;
        }
        out[pos++] = (uint8_t)llen;
        memcpy(out + pos, p, llen);
        pos += llen;
        if (!dot) break;
        p = dot + 1;
    }
    if (pos + 5 > cap) return 0;
    out[pos++] = 0x00u; /* root */
    out[pos++] = 0x00u;
    out[pos++] = 0x01u; /* QTYPE = A */
    out[pos++] = 0x00u;
    out[pos++] = 0x01u; /* QCLASS = IN */
    return pos;
}

static size_t skip_dns_name(const uint8_t *pkt, size_t len, size_t off) {
    int hops = 0;
    while (off < len && hops < 32) {
        uint8_t b = pkt[off];
        if (b == 0) {
            return off + 1;
        }
        if ((b & 0xc0u) == 0xc0u) {
            if (off + 2 > len) return len + 1;
            return off + 2;
        }
        if (b > 63) return len + 1;
        off += 1u + (size_t)b;
        hops++;
    }
    return len + 1;
}

int psn_dns_parse_a_response(const uint8_t *pkt, size_t len, uint16_t expected_tx_id, uint32_t *out_ip_be) {
    if (!pkt || !out_ip_be || len < 12) return -1;
    uint16_t rx_id = (uint16_t)((pkt[0] << 8) | pkt[1]);
    if (rx_id != expected_tx_id) return -1;

    uint16_t flags = (uint16_t)((pkt[2] << 8) | pkt[3]);
    if ((flags & 0x800fu) != 0x8000u) return -1; /* QR=1 y RCODE=0 */

    uint16_t qd = (uint16_t)((pkt[4] << 8) | pkt[5]);
    uint16_t an = (uint16_t)((pkt[6] << 8) | pkt[7]);
    size_t off = 12;

    for (uint16_t i = 0; i < qd; ++i) {
        off = skip_dns_name(pkt, len, off);
        if (off + 4 > len) return -1;
        off += 4;
    }

    for (uint16_t i = 0; i < an; ++i) {
        off = skip_dns_name(pkt, len, off);
        if (off + 10 > len) return -1;
        uint16_t rtype = (uint16_t)((pkt[off] << 8) | pkt[off + 1]);
        uint16_t rclass = (uint16_t)((pkt[off + 2] << 8) | pkt[off + 3]);
        uint16_t rdlen = (uint16_t)((pkt[off + 8] << 8) | pkt[off + 9]);
        off += 10;
        if (off + rdlen > len) return -1;
        if (rtype == 1u && rclass == 1u && rdlen == 4u) {
            uint32_t ip_be = 0;
            memcpy(&ip_be, pkt + off, 4);
            if (!is_sinkhole_ip(ip_be)) {
                *out_ip_be = ip_be;
                return 0;
            }
        }
        off += rdlen;
    }
    return -1;
}

static int udp_dns_query(const char *server_ip, const char *host, uint32_t *out_ip_be) {
    uint8_t q[512];
    uint16_t tx_id = (uint16_t)(((uint32_t)time(NULL) ^ (uint32_t)getpid()) & 0xffffu);
    if (tx_id == 0) tx_id = 0x4242u;
    size_t qlen = psn_dns_build_query(host, tx_id, q, sizeof(q));
    if (qlen == 0) return -1;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 500000;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    if (inet_pton(AF_INET, server_ip, &sa.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    if (sendto(fd, q, qlen, 0, (const struct sockaddr *)&sa, sizeof(sa)) != (ssize_t)qlen) {
        close(fd);
        return -1;
    }

    uint8_t resp[512];
    ssize_t r = recvfrom(fd, resp, sizeof(resp), 0, NULL, NULL);
    close(fd);
    if (r <= 0) return -1;

    return psn_dns_parse_a_response(resp, (size_t)r, tx_id, out_ip_be);
}

#define DNS_CACHE_CAP 16
typedef struct {
    char host[192];
    uint32_t ip_be;
    time_t expires;
} dns_cache_ent_t;
static pthread_mutex_t g_dns_lock = PTHREAD_MUTEX_INITIALIZER;
static dns_cache_ent_t g_dns_cache[DNS_CACHE_CAP];

static int dns_cache_lookup(const char *host, uint32_t *out_ip) {
    time_t now = time(NULL);
    pthread_mutex_lock(&g_dns_lock);
    for (int i = 0; i < DNS_CACHE_CAP; ++i) {
        if (g_dns_cache[i].expires > now && strcmp(g_dns_cache[i].host, host) == 0) {
            *out_ip = g_dns_cache[i].ip_be;
            pthread_mutex_unlock(&g_dns_lock);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_dns_lock);
    return 0;
}

static void dns_cache_store(const char *host, uint32_t ip_be) {
    time_t exp = time(NULL) + 300;
    pthread_mutex_lock(&g_dns_lock);
    int slot = 0;
    time_t oldest = g_dns_cache[0].expires;
    for (int i = 0; i < DNS_CACHE_CAP; ++i) {
        if (strcmp(g_dns_cache[i].host, host) == 0 || g_dns_cache[i].expires == 0) { slot = i; break; }
        if (g_dns_cache[i].expires < oldest) { oldest = g_dns_cache[i].expires; slot = i; }
    }
    snprintf(g_dns_cache[slot].host, sizeof(g_dns_cache[slot].host), "%s", host);
    g_dns_cache[slot].ip_be = ip_be;
    g_dns_cache[slot].expires = exp;
    pthread_mutex_unlock(&g_dns_lock);
}

#ifndef PSN_HTTP_NO_TLS
static int doh_dns_query(const char *server_ip, const char *path_prefix, const char *host, uint32_t *out_ip_be) {
    char url[320];
    snprintf(url, sizeof(url), "https://%s%s%s&type=A", server_ip, path_prefix, host);
    psn_http_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int rc = psn_http_request("GET", url, "Accept: application/dns-json\r\n", NULL, 0, &resp);
    if (rc != 0 || resp.status_code != 200 || !resp.body || resp.body_len == 0) {
        psn_http_free_response(&resp);
        return -1;
    }
    const char *p = strstr(resp.body, "\"Answer\"");
    if (!p) p = resp.body;
    int found = -1;
    while ((p = strstr(p, "\"data\"")) != NULL) {
        p += 6;
        while (*p == ' ' || *p == ':' || *p == '\t') p++;
        if (*p != '"') continue;
        p++;
        const char *end = strchr(p, '"');
        if (!end) break;
        size_t len = (size_t)(end - p);
        if (len >= 7 && len <= 15) {
            char ip_str[24];
            memcpy(ip_str, p, len);
            ip_str[len] = '\0';
            struct in_addr ia;
            if (inet_pton(AF_INET, ip_str, &ia) == 1 && !is_sinkhole_ip(ia.s_addr)) {
                *out_ip_be = ia.s_addr;
                found = 0;
                break;
            }
        }
        p = end + 1;
    }
    psn_http_free_response(&resp);
    return found;
}
#endif

int psn_dns_resolve_ipv4(const char *host, uint32_t *out_ip_be, char *source_buf, size_t source_cap) {
    if (!host || !out_ip_be) return -1;

    struct in_addr ia;
    if (inet_pton(AF_INET, host, &ia) == 1) {
        *out_ip_be = ia.s_addr;
        if (source_buf && source_cap > 0) snprintf(source_buf, source_cap, "literal");
        return 0;
    }

    if (dns_cache_lookup(host, out_ip_be)) {
        if (source_buf && source_cap > 0) snprintf(source_buf, source_cap, "cache");
        return 0;
    }

#ifndef PLNK_EMBEDDED
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) == 0 && res != NULL) {
        for (struct addrinfo *it = res; it != NULL; it = it->ai_next) {
            if (it->ai_family == AF_INET && it->ai_addrlen >= sizeof(struct sockaddr_in)) {
                const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
                if (!is_sinkhole_ip(sin->sin_addr.s_addr)) {
                    *out_ip_be = sin->sin_addr.s_addr;
                    dns_cache_store(host, *out_ip_be);
                    if (source_buf && source_cap > 0) snprintf(source_buf, source_cap, "getaddrinfo");
                    freeaddrinfo(res);
                    return 0;
                }
            }
        }
        freeaddrinfo(res);
    }

#endif
    const char *dns_servers[4] = { "8.8.8.8", "1.1.1.1", "9.9.9.9", "8.8.4.4" };
    for (int i = 0; i < 4; ++i) {
        if (udp_dns_query(dns_servers[i], host, out_ip_be) == 0) {
            dns_cache_store(host, *out_ip_be);
            if (source_buf && source_cap > 0) {
                snprintf(source_buf, source_cap, "udp:%s", dns_servers[i]);
            }
            uint32_t iph = ntohl(*out_ip_be);
            net_log_printf("[dns] fallback udp:%s %s -> %u.%u.%u.%u", dns_servers[i], host,
                           (iph >> 24) & 0xffu, (iph >> 16) & 0xffu, (iph >> 8) & 0xffu, iph & 0xffu);
            return 0;
        }
    }

#ifndef PSN_HTTP_NO_TLS
    if (doh_dns_query("8.8.8.8", "/resolve?name=", host, out_ip_be) == 0) {
        dns_cache_store(host, *out_ip_be);
        if (source_buf && source_cap > 0) snprintf(source_buf, source_cap, "doh:8.8.8.8");
        uint32_t iph = ntohl(*out_ip_be);
        net_log_printf("[dns] fallback doh:8.8.8.8 %s -> %u.%u.%u.%u", host,
                       (iph >> 24) & 0xffu, (iph >> 16) & 0xffu, (iph >> 8) & 0xffu, iph & 0xffu);
        return 0;
    }
#endif

    if (source_buf && source_cap > 0) snprintf(source_buf, source_cap, "failed");
    return -1;
}

int psn_http_decode_chunked(const char *in, size_t in_len, char **out_buf, size_t *out_len) {
    if (!in || !out_buf || !out_len) return -1;
    char *dst = (char *)malloc(in_len + 1u);
    if (!dst) return -1;

    size_t pos = 0;
    size_t dpos = 0;
    int finished=0;
    while (pos < in_len) {
        size_t line_start = pos;
        while (pos < in_len && in[pos] != '\n') pos++;
        size_t line_len = pos - line_start;
        if (pos < in_len && in[pos] == '\n') pos++;

        char hex_buf[32];
        size_t copy_len = (line_len < sizeof(hex_buf) - 1) ? line_len : (sizeof(hex_buf) - 1);
        memcpy(hex_buf, in + line_start, copy_len);
        hex_buf[copy_len] = '\0';
        char *semi = strchr(hex_buf, ';');
        if (semi) *semi = '\0';

        char *end = NULL;
        unsigned long chunk_sz = strtoul(hex_buf, &end, 16);
        if (end == hex_buf) {
            free(dst);
            return -1;
        }
        if (chunk_sz == 0) {
            finished = (in_len-pos>=2 && in[pos]=='\r' && in[pos+1]=='\n') ||
                       (in_len-pos>=4 && !memcmp(in+in_len-4,"\r\n\r\n",4));
            break;
        }
        if (chunk_sz > in_len - pos || dpos + chunk_sz > PSN_HTTP_MAX_BODY) {
            free(dst);
            return -1;
        }
        memcpy(dst + dpos, in + pos, (size_t)chunk_sz);
        dpos += (size_t)chunk_sz;
        pos += (size_t)chunk_sz;
        if (pos < in_len && in[pos] == '\r') pos++;
        if (pos < in_len && in[pos] == '\n') pos++;
    }

    if(!finished) { free(dst); return -1; }
    dst[dpos] = '\0';
    *out_buf = dst;
    *out_len = dpos;
    return 0;
}

void psn_http_free_response(psn_http_response_t *resp) {
    if (!resp) return;
    if (resp->body) {
        free(resp->body);
        resp->body = NULL;
    }
    resp->body_len = 0;
}

#ifndef PSN_HTTP_NO_TLS

static int parse_https_url(const char *url, char *host, size_t hcap, uint16_t *port, char *path, size_t pcap) {
    if (!url || strncmp(url, "https://", 8) != 0) return -1;
    const char *hstart = url + 8;
    const char *slash = strchr(hstart, '/');
    const char *hend = slash ? slash : (hstart + strlen(hstart));
    const char *colon = NULL;
    for (const char *p = hstart; p < hend; ++p) {
        if (*p == ':') {
            colon = p;
            break;
        }
    }

    size_t hlen = colon ? (size_t)(colon - hstart) : (size_t)(hend - hstart);
    if (hlen == 0 || hlen >= hcap) return -1;
    memcpy(host, hstart, hlen);
    host[hlen] = '\0';

    *port = 443;
    if (colon) {
        int pv = atoi(colon + 1);
        if (pv > 0 && pv <= 65535) *port = (uint16_t)pv;
    }

    if (slash) {
        snprintf(path, pcap, "%s", slash);
    } else {
        snprintf(path, pcap, "/");
    }
    return 0;
}

static int urandom_entropy_cb(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t got = 0;
    if (fd >= 0) {
        got = read(fd, output, len);
        close(fd);
    }
    if (got <= 0) {
        uint64_t seed = ((uint64_t)time(NULL) << 21) ^ (uint64_t)getpid() ^ 0x517cc1b727220a95ULL;
        for (size_t i = 0; i < len; ++i) {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            output[i] = (unsigned char)(seed & 0xffu);
        }
        *olen = len;
        return 0;
    }
    *olen = (size_t)got;
    return 0;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t w = send(fd, buf, len, 0);
    if (w < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }
        return -1;
    }
    return (int)w;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    ssize_t r = recv(fd, buf, len, 0);
    if (r < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return MBEDTLS_ERR_SSL_WANT_READ;
        }
        return -1;
    }
    if (r == 0) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    return (int)r;
}

static const char *strcasestr_local(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return hay;
    for (const char *p = hay; *p; ++p) {
        if (strncasecmp(p, needle, nlen) == 0) return p;
    }
    return NULL;
}

static void extract_header_value(const char *headers, const char *name, char *out, size_t cap) {
    out[0] = '\0';
    const char *p = strcasestr_local(headers, name);
    if (!p) return;
    p += strlen(name);
    while (*p == ' ' || *p == '\t') p++;
    size_t i = 0;
    while (*p && *p != '\r' && *p != '\n' && i + 1 < cap) {
        out[i++] = *p++;
    }
    out[i] = '\0';
}

static pthread_mutex_t g_ca_lock = PTHREAD_MUTEX_INITIALIZER;
static mbedtls_x509_crt g_ca_roots;
static int g_ca_loaded = 0;

static mbedtls_x509_crt *get_shared_ca_roots(void) {
    pthread_mutex_lock(&g_ca_lock);
    if (!g_ca_loaded) {
        mbedtls_x509_crt_init(&g_ca_roots);
        if (mbedtls_x509_crt_parse(&g_ca_roots, (const unsigned char *)PSN_CA_ROOTS_PEM,
                                   sizeof(PSN_CA_ROOTS_PEM)) >= 0) {
            g_ca_loaded = 1;
        }
    }
    int ok = g_ca_loaded;
    pthread_mutex_unlock(&g_ca_lock);
    return ok ? &g_ca_roots : NULL;
}

int psn_http_request(const char *method,
                     const char *url,
                     const char *extra_headers,
                     const char *body,
                     size_t body_len,
                     psn_http_response_t *resp) {
    if (!method || !url || !resp) return -1;
    memset(resp, 0, sizeof(*resp));

    char host[192];
    char path[4096];
    uint16_t port = 443;
    if (parse_https_url(url, host, sizeof(host), &port, path, sizeof(path)) != 0) {
        snprintf(resp->error, sizeof(resp->error), "URL invalida (solo https://)");
        return -1;
    }

    uint32_t ip_be = 0;
    char dns_src[32];
    if (psn_dns_resolve_ipv4(host, &ip_be, dns_src, sizeof(dns_src)) != 0) {
        snprintf(resp->error, sizeof(resp->error), "DNS fallo para %s", host);
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(resp->error, sizeof(resp->error), "socket(): %s", strerror(errno));
        return -1;
    }

    struct timeval tv;
    tv.tv_sec = 10;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = ip_be;
    int fl = fcntl(fd, F_GETFL, 0);
    int nb_ok = (fl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0);
    int crc = connect(fd, (const struct sockaddr *)&sa, sizeof(sa));
    if (crc != 0) {
        if (nb_ok && errno == EINPROGRESS) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, 10000);
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (prc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
                snprintf(resp->error, sizeof(resp->error), "connect(%s): %s", host,
                         prc == 0 ? "timeout" : strerror(so_err ? so_err : errno));
                close(fd);
                return -1;
            }
        } else {
            snprintf(resp->error, sizeof(resp->error), "connect(%s): %s", host, strerror(errno));
            close(fd);
            return -1;
        }
    }
    if (nb_ok) {
        (void)fcntl(fd, F_SETFL, fl);
    }

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;

    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&entropy);

    int ret = -1;
    mbedtls_x509_crt *cacert = get_shared_ca_roots();
    if (!cacert) {
        snprintf(resp->error, sizeof(resp->error), "x509_parse failed");
        goto cleanup;
    }
    int rc = mbedtls_entropy_add_source(&entropy, urandom_entropy_cb, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    if (rc != 0) {
        snprintf(resp->error, sizeof(resp->error), "entropy_add_source=-0x%x", (unsigned)(-rc));
        goto cleanup;
    }
    rc = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                               (const unsigned char *)"psn_bridge", 10);
    if (rc != 0) {
        snprintf(resp->error, sizeof(resp->error), "drbg_seed=-0x%x", (unsigned)(-rc));
        goto cleanup;
    }

    rc = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        snprintf(resp->error, sizeof(resp->error), "ssl_defaults=-0x%x", (unsigned)(-rc));
        goto cleanup;
    }

    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&conf, cacert, NULL);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);

    rc = mbedtls_ssl_setup(&ssl, &conf);
    if (rc != 0) {
        snprintf(resp->error, sizeof(resp->error), "ssl_setup=-0x%x", (unsigned)(-rc));
        goto cleanup;
    }

    (void)mbedtls_ssl_set_hostname(&ssl, host);
    mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);

    /* Socket reads/writes time out every 10s; bound retries so a stalled peer
       cannot keep an HTTP worker (or an OTA download) spinning forever. */
    int stalls = 0;
    while ((rc = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (++stalls > 3) {
                snprintf(resp->error, sizeof(resp->error), "tls_handshake timeout");
                goto cleanup;
            }
            continue;
        }
        uint32_t vrfy = mbedtls_ssl_get_verify_result(&ssl);
        snprintf(resp->error, sizeof(resp->error), "tls_handshake=-0x%x vrfy=0x%x",
                 (unsigned)(-rc), (unsigned)vrfy);
        goto cleanup;
    }

    char req_hdr[8192];
    int hlen = 0;
    if (body && body_len > 0) {
        hlen = snprintf(req_hdr, sizeof(req_hdr),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Connection: close\r\n"
                        "Content-Length: %zu\r\n"
                        "%s\r\n",
                        method, path, host, body_len, extra_headers ? extra_headers : "");
    } else {
        hlen = snprintf(req_hdr, sizeof(req_hdr),
                        "%s %s HTTP/1.1\r\n"
                        "Host: %s\r\n"
                        "Connection: close\r\n"
                        "%s\r\n",
                        method, path, host, extra_headers ? extra_headers : "");
    }
    if (hlen <= 0 || (size_t)hlen >= sizeof(req_hdr)) {
        snprintf(resp->error, sizeof(resp->error), "Request header overflow");
        goto cleanup;
    }

    size_t off = 0;
    stalls = 0;
    while (off < (size_t)hlen) {
        rc = mbedtls_ssl_write(&ssl, (const unsigned char *)req_hdr + off, (size_t)hlen - off);
        if (rc > 0) {
            off += (size_t)rc;
            stalls = 0;
        } else if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (++stalls > 3) {
                snprintf(resp->error, sizeof(resp->error), "ssl_write timeout");
                goto cleanup;
            }
        } else {
            snprintf(resp->error, sizeof(resp->error), "ssl_write=-0x%x", (unsigned)(-rc));
            goto cleanup;
        }
    }

    off = 0;
    stalls = 0;
    while (body && off < body_len) {
        rc = mbedtls_ssl_write(&ssl, (const unsigned char *)body + off, body_len - off);
        if (rc > 0) {
            off += (size_t)rc;
            stalls = 0;
        } else if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (++stalls > 3) {
                snprintf(resp->error, sizeof(resp->error), "ssl_write_body timeout");
                goto cleanup;
            }
        } else {
            snprintf(resp->error, sizeof(resp->error), "ssl_write_body=-0x%x", (unsigned)(-rc));
            goto cleanup;
        }
    }

    size_t raw_cap = 16384u;
    int incomplete=0;
    size_t raw_len = 0;
    char *raw = (char *)malloc(raw_cap);
    if (!raw) {
        snprintf(resp->error, sizeof(resp->error), "OOM");
        goto cleanup;
    }

    stalls = 0;
    for (;;) {
        if (raw_len + 4096u >= raw_cap) {
            if (raw_cap >= PSN_HTTP_MAX_BODY + 8192u) { incomplete=1;break; }
            size_t ncap = raw_cap * 2u;
            if (ncap > PSN_HTTP_MAX_BODY + 8192u) ncap = PSN_HTTP_MAX_BODY + 8192u;
            char *nraw = (char *)realloc(raw, ncap);
            if (!nraw) { incomplete=1;break; }
            raw = nraw;
            raw_cap = ncap;
        }
        rc = mbedtls_ssl_read(&ssl, (unsigned char *)raw + raw_len, raw_cap - 1u - raw_len);
        if (rc > 0) {
            raw_len += (size_t)rc;
            stalls = 0;
        } else if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            break;
        } else if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (++stalls > 3) { incomplete=1; break; }
        } else {
            incomplete=1;break;
        }
    }
    raw[raw_len] = '\0';

    char *hdr_end = strstr(raw, "\r\n\r\n");
    if (!hdr_end) {
        snprintf(resp->error, sizeof(resp->error), "HTTP respuesta sin fin de cabecera");
        free(raw);
        goto cleanup;
    }

    *hdr_end = '\0';
    int st_code = 0;
    (void)sscanf(raw, "HTTP/%*s %d", &st_code);
    resp->status_code = st_code;
    extract_header_value(raw, "Location:", resp->location, sizeof(resp->location));

    char te_val[64];
    extract_header_value(raw, "Transfer-Encoding:", te_val, sizeof(te_val));

    const char *raw_body = hdr_end + 4;
    size_t raw_body_len = raw_len - (size_t)(raw_body - raw);

    char length_value[48]={0};
    extract_header_value(raw,"Content-Length:",length_value,sizeof(length_value));
    if (strcasestr_local(te_val, "chunked") != NULL) {
        if (psn_http_decode_chunked(raw_body, raw_body_len, &resp->body, &resp->body_len) != 0) {
            snprintf(resp->error, sizeof(resp->error), "Error decodificando chunked");
            free(raw);
            goto cleanup;
        }
    } else {
        if(raw_body_len>PSN_HTTP_MAX_BODY || (!*length_value && incomplete) ||
           (*length_value && strtoull(length_value,NULL,10)!=raw_body_len)) {
            snprintf(resp->error,sizeof(resp->error),"Respuesta incompleta o demasiado grande");
            free(raw);goto cleanup;
        }
        resp->body = (char *)malloc(raw_body_len + 1u);
        if (!resp->body) {
            free(raw);
            goto cleanup;
        }
        memcpy(resp->body, raw_body, raw_body_len);
        resp->body[raw_body_len] = '\0';
        resp->body_len = raw_body_len;
    }

    free(raw);
    (void)mbedtls_ssl_close_notify(&ssl);
    ret = 0;

cleanup:
    mbedtls_entropy_free(&entropy);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ssl_free(&ssl);
    close(fd);
    return ret;
}

/* Reutiliza una única conexión TLS Keep-Alive para descargar decenas de segmentos HLS en ~2s */
int psn_http_get_concat(const char *const *urls,
                        int url_count,
                        size_t max_bytes,
                        uint8_t **out_buf,
                        size_t *out_len,
                        int *out_http) {
    if (!urls || url_count <= 0 || !out_buf || !out_len || max_bytes < 1024u) return 400;
    *out_buf = NULL;
    *out_len = 0;

    mbedtls_x509_crt *cacert = get_shared_ca_roots();
    if (!cacert) return 502;

    size_t cap = 2u * 1024u * 1024u;
    if (cap > max_bytes) cap = max_bytes;
    uint8_t *out = (uint8_t *)malloc(cap);
    if (!out) return 502;
    size_t total = 0;

    int fd = -1;
    char cur_host[192] = "";
    uint16_t cur_port = 0;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    int tls_open = 0;

    char *hdr_buf = (char *)malloc(16384u);
    if (!hdr_buf) { free(out); return 502; }

    int got_segs = 0;
    int last_status = 502;

    for (int i = 0; i < url_count; ++i) {
        char host[192], path[4096];
        uint16_t port = 443;
        if (parse_https_url(urls[i], host, sizeof(host), &port, path, sizeof(path)) != 0) break;

        int seg_ok = 0;
        for (int attempt = 0; attempt < 2 && !seg_ok; ++attempt) {
            if (!tls_open || strcmp(host, cur_host) != 0 || port != cur_port) {
                if (tls_open) {
                    mbedtls_entropy_free(&entropy);
                    mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf);
                    mbedtls_ssl_free(&ssl);
                    if (fd >= 0) { close(fd); fd = -1; }
                    tls_open = 0;
                }
                uint32_t ip_be = 0;
                if (psn_dns_resolve_ipv4(host, &ip_be, NULL, 0) != 0) break;
                fd = socket(AF_INET, SOCK_STREAM, 0);
                if (fd < 0) break;
                struct timeval tv = { 10, 0 };
                (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                struct sockaddr_in sa;
                memset(&sa, 0, sizeof(sa));
                sa.sin_family = AF_INET;
                sa.sin_port = htons(port);
                sa.sin_addr.s_addr = ip_be;
                if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
                    close(fd); fd = -1; break;
                }
                mbedtls_ssl_init(&ssl);
                mbedtls_ssl_config_init(&conf);
                mbedtls_ctr_drbg_init(&drbg);
                mbedtls_entropy_init(&entropy);
                int ok = (mbedtls_entropy_add_source(&entropy, urandom_entropy_cb, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG) == 0 &&
                          mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"hls_ka", 6) == 0 &&
                          mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) == 0);
                if (ok) {
                    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
                    mbedtls_ssl_conf_ca_chain(&conf, cacert, NULL);
                    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
                    ok = (mbedtls_ssl_setup(&ssl, &conf) == 0);
                }
                if (ok) {
                    (void)mbedtls_ssl_set_hostname(&ssl, host);
                    mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);
                    int hrc;
                    while ((hrc = mbedtls_ssl_handshake(&ssl)) != 0) {
                        if (hrc != MBEDTLS_ERR_SSL_WANT_READ && hrc != MBEDTLS_ERR_SSL_WANT_WRITE) { ok = 0; break; }
                    }
                }
                if (!ok) {
                    mbedtls_entropy_free(&entropy);
                    mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf);
                    mbedtls_ssl_free(&ssl);
                    close(fd); fd = -1;
                    break;
                }
                snprintf(cur_host, sizeof(cur_host), "%s", host);
                cur_port = port;
                tls_open = 1;
            }

            char req_hdr[4608];
            int hlen = snprintf(req_hdr, sizeof(req_hdr),
                                "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: keep-alive\r\n\r\n",
                                path, host);
            if (hlen <= 0 || (size_t)hlen >= sizeof(req_hdr)) break;

            size_t off = 0;
            int werr = 0;
            while (off < (size_t)hlen) {
                int w = mbedtls_ssl_write(&ssl, (const unsigned char *)req_hdr + off, (size_t)hlen - off);
                if (w > 0) off += (size_t)w;
                else if (w != MBEDTLS_ERR_SSL_WANT_READ && w != MBEDTLS_ERR_SSL_WANT_WRITE) { werr = 1; break; }
            }
            if (werr) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0;
                continue;
            }

            /* Leer cabeceras hasta \r\n\r\n */
            size_t htot = 0;
            char *hend = NULL;
            while (htot < 16380u) {
                int r = mbedtls_ssl_read(&ssl, (unsigned char *)hdr_buf + htot, 16380u - htot);
                if (r > 0) {
                    htot += (size_t)r;
                    hdr_buf[htot] = '\0';
                    hend = strstr(hdr_buf, "\r\n\r\n");
                    if (hend) break;
                } else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    continue;
                } else {
                    break;
                }
            }
            if (!hend) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0;
                continue;
            }

            *hend = '\0';
            int st_code = 0;
            (void)sscanf(hdr_buf, "HTTP/%*s %d", &st_code);
            last_status = st_code;
            if (out_http) *out_http = st_code;
            char cl_s[48] = "", conn_s[64] = "";
            extract_header_value(hdr_buf, "Content-Length:", cl_s, sizeof(cl_s));
            extract_header_value(hdr_buf, "Connection:", conn_s, sizeof(conn_s));
            unsigned long clen = cl_s[0] ? strtoul(cl_s, NULL, 10) : 0ul;
            int srv_close = (strcasestr_local(conn_s, "close") != NULL || !cl_s[0]);

            const uint8_t *body_start = (const uint8_t *)(hend + 4);
            size_t pre_len = htot - (size_t)(body_start - (const uint8_t *)hdr_buf);

            if (st_code != 200 || clen < 188ul) {
                if (srv_close) {
                    mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                    close(fd); fd = -1; tls_open = 0;
                }
                break;
            }
            if (total + (size_t)clen > max_bytes) {
                seg_ok = 1;
                i = url_count; /* stop cleanly at max_bytes */
                break;
            }
            if (total + (size_t)clen > cap) {
                size_t ncap = cap;
                while (ncap < total + (size_t)clen) ncap *= 2u;
                if (ncap > max_bytes) ncap = max_bytes;
                uint8_t *nout = (uint8_t *)realloc(out, ncap);
                if (!nout) { seg_ok = 0; break; }
                out = nout;
                cap = ncap;
            }

            size_t take_pre = (pre_len <= (size_t)clen) ? pre_len : (size_t)clen;
            if (take_pre > 0) memcpy(out + total, body_start, take_pre);
            size_t got = take_pre;
            while (got < (size_t)clen) {
                int r = mbedtls_ssl_read(&ssl, out + total + got, (size_t)clen - got);
                if (r > 0) got += (size_t)r;
                else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
                else break;
            }
            if (got == (size_t)clen && out[total] == 0x47u) {
                total += got;
                got_segs++;
                seg_ok = 1;
            }
            if (srv_close || !seg_ok) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0;
            }
        }
        if (!seg_ok && got_segs == 0) break;
    }

    free(hdr_buf);
    if (tls_open) {
        (void)mbedtls_ssl_close_notify(&ssl);
        mbedtls_entropy_free(&entropy);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ssl_free(&ssl);
        if (fd >= 0) close(fd);
    }

    if (total < 188u) {
        free(out);
        return (last_status > 0 && last_status != 200) ? last_status : 502;
    }
    *out_buf = out;
    *out_len = total;
    return 0;
}

int psn_http_stream_urls(const char *const *urls,
                         int url_count,
                         psn_http_chunk_cb_t cb,
                         void *cb_ctx,
                         volatile int *cancel_flag) {
    if (!urls || url_count <= 0 || !cb) return -1;
    mbedtls_x509_crt *cacert = get_shared_ca_roots();
    if (!cacert) return -1;

    int fd = -1;
    char cur_host[192] = "";
    uint16_t cur_port = 0;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    int tls_open = 0;
    char *hdr_buf = (char *)malloc(16384u);
    uint8_t *chunk = (uint8_t *)malloc(32768u);
    if (!hdr_buf || !chunk) { free(hdr_buf); free(chunk); return -1; }

    int got_any = 0;
    for (int i = 0; i < url_count && !(cancel_flag && *cancel_flag); ++i) {
        char host[192], path[4096];
        uint16_t port = 443;
        if (parse_https_url(urls[i], host, sizeof(host), &port, path, sizeof(path)) != 0) break;

        int seg_ok = 0;
        for (int attempt = 0; attempt < 2 && !seg_ok && !(cancel_flag && *cancel_flag); ++attempt) {
            if (!tls_open || strcmp(host, cur_host) != 0 || port != cur_port) {
                if (tls_open) {
                    mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                    if (fd >= 0) { close(fd); fd = -1; }
                    tls_open = 0;
                }
                uint32_t ip_be = 0;
                if (psn_dns_resolve_ipv4(host, &ip_be, NULL, 0) != 0) break;
                fd = socket(AF_INET, SOCK_STREAM, 0);
                if (fd < 0) break;
                struct timeval tv = { 10, 0 };
                (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
                (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
                struct sockaddr_in sa;
                memset(&sa, 0, sizeof(sa));
                sa.sin_family = AF_INET; sa.sin_port = htons(port); sa.sin_addr.s_addr = ip_be;
                if (connect(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) { close(fd); fd = -1; break; }
                mbedtls_ssl_init(&ssl); mbedtls_ssl_config_init(&conf);
                mbedtls_ctr_drbg_init(&drbg); mbedtls_entropy_init(&entropy);
                int ok = (mbedtls_entropy_add_source(&entropy, urandom_entropy_cb, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG) == 0 &&
                          mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"hls_st", 6) == 0 &&
                          mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) == 0);
                if (ok) {
                    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
                    mbedtls_ssl_conf_ca_chain(&conf, cacert, NULL);
                    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
                    ok = (mbedtls_ssl_setup(&ssl, &conf) == 0);
                }
                if (ok) {
                    (void)mbedtls_ssl_set_hostname(&ssl, host);
                    mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);
                    int hrc;
                    while ((hrc = mbedtls_ssl_handshake(&ssl)) != 0) {
                        if (hrc != MBEDTLS_ERR_SSL_WANT_READ && hrc != MBEDTLS_ERR_SSL_WANT_WRITE) { ok = 0; break; }
                    }
                }
                if (!ok) {
                    mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                    close(fd); fd = -1; break;
                }
                snprintf(cur_host, sizeof(cur_host), "%s", host); cur_port = port; tls_open = 1;
            }

            char req_hdr[4608];
            int hlen = snprintf(req_hdr, sizeof(req_hdr),
                                "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: keep-alive\r\n\r\n", path, host);
            if (hlen <= 0 || (size_t)hlen >= sizeof(req_hdr)) break;
            size_t off = 0; int werr = 0;
            while (off < (size_t)hlen) {
                int w = mbedtls_ssl_write(&ssl, (const unsigned char *)req_hdr + off, (size_t)hlen - off);
                if (w > 0) off += (size_t)w;
                else if (w != MBEDTLS_ERR_SSL_WANT_READ && w != MBEDTLS_ERR_SSL_WANT_WRITE) { werr = 1; break; }
            }
            if (werr) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0; continue;
            }

            size_t htot = 0; char *hend = NULL;
            while (htot < 16380u && !(cancel_flag && *cancel_flag)) {
                int r = mbedtls_ssl_read(&ssl, (unsigned char *)hdr_buf + htot, 16380u - htot);
                if (r > 0) {
                    htot += (size_t)r; hdr_buf[htot] = '\0';
                    hend = strstr(hdr_buf, "\r\n\r\n");
                    if (hend) break;
                } else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
                else break;
            }
            if (!hend) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0; continue;
            }
            *hend = '\0';
            int st_code = 0; (void)sscanf(hdr_buf, "HTTP/%*s %d", &st_code);
            char cl_s[48] = "", conn_s[64] = "";
            extract_header_value(hdr_buf, "Content-Length:", cl_s, sizeof(cl_s));
            extract_header_value(hdr_buf, "Connection:", conn_s, sizeof(conn_s));
            unsigned long clen = cl_s[0] ? strtoul(cl_s, NULL, 10) : 0ul;
            int srv_close = (strcasestr_local(conn_s, "close") != NULL || !cl_s[0]);
            const uint8_t *body_start = (const uint8_t *)(hend + 4);
            size_t pre_len = htot - (size_t)(body_start - (const uint8_t *)hdr_buf);
            if (st_code != 200 || clen < 188ul) {
                if (srv_close) {
                    mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                    mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                    close(fd); fd = -1; tls_open = 0;
                }
                break;
            }
            size_t take_pre = (pre_len <= (size_t)clen) ? pre_len : (size_t)clen;
            if (take_pre > 0) {
                if (cb(body_start, take_pre, cb_ctx) != 0) { seg_ok = 0; break; }
            }
            size_t got = take_pre;
            while (got < (size_t)clen && !(cancel_flag && *cancel_flag)) {
                size_t want = (size_t)clen - got;
                if (want > 32768u) want = 32768u;
                int r = mbedtls_ssl_read(&ssl, chunk, want);
                if (r > 0) {
                    if (cb(chunk, (size_t)r, cb_ctx) != 0) break;
                    got += (size_t)r;
                } else if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
                else break;
            }
            if (got == (size_t)clen) { seg_ok = 1; got_any = 1; }
            if (srv_close || !seg_ok) {
                mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
                mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
                close(fd); fd = -1; tls_open = 0;
            }
        }
        if (!seg_ok && !got_any) break;
    }

    free(hdr_buf); free(chunk);
    if (tls_open) {
        (void)mbedtls_ssl_close_notify(&ssl);
        mbedtls_entropy_free(&entropy); mbedtls_ctr_drbg_free(&drbg);
        mbedtls_ssl_config_free(&conf); mbedtls_ssl_free(&ssl);
        if (fd >= 0) close(fd);
    }
    return got_any ? 0 : -1;
}

#else

int psn_http_request(const char *method,
                     const char *url,
                     const char *extra_headers,
                     const char *body,
                     size_t body_len,
                     psn_http_response_t *resp) {
    (void)method; (void)url; (void)extra_headers; (void)body; (void)body_len;
    if (resp) memset(resp, 0, sizeof(*resp));
    return -1;
}

int psn_http_get_concat(const char *const *urls,
                        int url_count,
                        size_t max_bytes,
                        uint8_t **out_buf,
                        size_t *out_len,
                        int *out_http) {
    (void)urls; (void)url_count; (void)max_bytes; (void)out_buf; (void)out_len; (void)out_http;
    return 502;
}

int psn_http_stream_urls(const char *const *urls,
                         int url_count,
                         psn_http_chunk_cb_t cb,
                         void *cb_ctx,
                         volatile int *cancel_flag) {
    (void)urls; (void)url_count; (void)cb; (void)cb_ctx; (void)cancel_flag;
    return -1;
}

#endif
