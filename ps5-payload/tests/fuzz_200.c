#include "psn_http.h"
#include "psn_share.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_rng = 0x12345678u;
static uint32_t rng_next(void) {
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static int g_emit_cnt = 0;
static void dummy_emit(const uint8_t *p, size_t len, int marker, void *user) {
    (void)marker;
    uint8_t *out = (uint8_t *)user;
    if (out) {
        int is_idr = 0;
        (void)psn_h264_depacketize(p, len, out, 2048, &is_idr);
    }
    g_emit_cnt++;
}

int main(void) {
    int scenarios = 0;
    uint8_t depkt_out[2048];

    /* 1) 80 escenarios fuzz en H.264 packetize + depacketize */
    for (int i = 0; i < 80; ++i) {
        size_t len = (i < 10) ? (size_t)i : (size_t)(rng_next() % 5000u + 1u);
        uint8_t *buf = (uint8_t *)malloc(len + 1u);
        if (!buf) continue;
        for (size_t k = 0; k < len; ++k) buf[k] = (uint8_t)(rng_next() & 0xffu);
        if (i % 3 == 0 && len >= 4) { buf[0] = 0; buf[1] = 0; buf[2] = 0; buf[3] = 1; }
        else if (i % 3 == 1 && len >= 3) { buf[0] = 0; buf[1] = 0; buf[2] = 1; }
        size_t mtu = (i % 5 == 0) ? (size_t)(rng_next() % 5u) : (size_t)(rng_next() % 1400u + 3u);
        (void)psn_h264_packetize(buf, len, mtu, i & 1, dummy_emit, depkt_out);

        int is_idr = 0;
        (void)psn_h264_depacketize(buf, len, depkt_out, (i % 4 == 0) ? 4u : sizeof(depkt_out), &is_idr);
        free(buf);
        scenarios++;
    }

    /* 2) 60 escenarios fuzz en psn_http_decode_chunked (incl. bordes maliciosos) */
    const char *bad_chunks[] = {
        "",
        "0\r\n\r\n",
        "FFFFFFFFFFFFFFFF\r\nabc\r\n0\r\n\r\n",
        "100000000\r\n",
        "5;ext=val\r\nhello\r\n0\r\n\r\n",
        "a\r\n12345\r\n",
        "-5\r\nhello\r\n",
        "   3\r\nabc\r\n0\r\n\r\n",
        "1\r\na",
        "ZZZ\r\nhello\r\n",
        "0",
        "4\r\nTEST\r\n0\r\n\r\n"
    };
    for (size_t i = 0; i < sizeof(bad_chunks) / sizeof(bad_chunks[0]); ++i) {
        char *out = NULL;
        size_t olen = 0;
        if (psn_http_decode_chunked(bad_chunks[i], strlen(bad_chunks[i]), &out, &olen) == 0) {
            free(out);
        }
        scenarios++;
    }
    for (int i = 0; i < 48; ++i) {
        size_t len = (size_t)(rng_next() % 512u);
        char *buf = (char *)malloc(len + 1u);
        for (size_t k = 0; k < len; ++k) {
            uint32_t r = rng_next() % 20u;
            if (r == 0) buf[k] = '\r';
            else if (r == 1) buf[k] = '\n';
            else if (r == 2) buf[k] = ';';
            else buf[k] = (char)('0' + (r % 16u));
        }
        buf[len] = '\0';
        char *out = NULL;
        size_t olen = 0;
        if (psn_http_decode_chunked(buf, len, &out, &olen) == 0) free(out);
        free(buf);
        scenarios++;
    }

    /* 3) 60 escenarios fuzz en psn_dns_build_query + psn_dns_parse_a_response */
    const char *hosts[] = {
        "", ".", "..", "a", "m.np.playstation.com",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.com",
        "a.b.c.d.e.f.g.h.i.j.k.l.m.n.o.p.q.r.s.t.u.v.w.x.y.z"
    };
    uint8_t qbuf[512];
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); ++i) {
        (void)psn_dns_build_query(hosts[i], (uint16_t)(i + 1), qbuf, (i == 0) ? 10u : sizeof(qbuf));
        scenarios++;
    }
    for (int i = 0; i < 53; ++i) {
        size_t len = (size_t)(rng_next() % 256u);
        uint8_t *pkt = (uint8_t *)malloc(len + 1u);
        for (size_t k = 0; k < len; ++k) pkt[k] = (uint8_t)(rng_next() & 0xffu);
        if (i < 5 && len >= 14) {
            /* Compresion DNS en bucle sobre si misma */
            pkt[0] = 0x12; pkt[1] = 0x34; pkt[2] = 0x81; pkt[3] = 0x80;
            pkt[5] = 1; pkt[7] = 1;
            pkt[12] = 0xc0; pkt[13] = 12;
        }
        uint32_t ip = 0;
        (void)psn_dns_parse_a_response(pkt, len, 0x1234, &ip);
        free(pkt);
        scenarios++;
    }

    printf("FUZZ_200 OK: %d scenarios passed with ASan+UBSan (emits=%d)\n", scenarios, g_emit_cnt);
    return 0;
}
