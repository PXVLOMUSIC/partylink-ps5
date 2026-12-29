#include "psn_share.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint8_t out[8192];
    size_t out_len;
    int packets;
    int markers;
    int is_idr;
    size_t max_pkt;
} test_ctx_t;

static void on_rtp(const uint8_t *payload, size_t len, int marker, void *user) {
    test_ctx_t *c = (test_ctx_t *)user;
    c->packets++;
    if (marker) c->markers++;
    if (len > c->max_pkt) c->max_pkt = len;
    size_t n = psn_h264_depacketize(payload, len, c->out + c->out_len,
                                    sizeof(c->out) - c->out_len, &c->is_idr);
    assert(n > 0);
    c->out_len += n;
}

int main(void) {
    /* 1) Single NAL (SPS) */
    const uint8_t sps[10] = {0x67, 0x42, 0xe0, 0x1f, 0xda, 0x01, 0x40, 0x16, 0xec, 0x04};
    test_ctx_t c1;
    memset(&c1, 0, sizeof(c1));
    int n1 = psn_h264_packetize(sps, sizeof(sps), 1200, 1, on_rtp, &c1);
    assert(n1 == 1 && c1.packets == 1 && c1.markers == 1);
    assert(c1.out_len == 4 + sizeof(sps));
    assert(memcmp(c1.out, "\x00\x00\x00\x01", 4) == 0);
    assert(memcmp(c1.out + 4, sps, sizeof(sps)) == 0);
    assert(c1.is_idr == 0);

    /* 2) Large IDR (3500 bytes, with Annex-B start code) -> FU-A <= 1200 */
    uint8_t idr[4 + 3500];
    memcpy(idr, "\x00\x00\x00\x01", 4);
    idr[4] = 0x65; /* NRI=3, type=5 (IDR) */
    for (size_t i = 1; i < 3500; ++i) idr[4 + i] = (uint8_t)((i * 37u) & 0xffu);

    test_ctx_t c2;
    memset(&c2, 0, sizeof(c2));
    int n2 = psn_h264_packetize(idr, sizeof(idr), 1200, 1, on_rtp, &c2);
    assert(n2 == 3 && c2.packets == 3 && c2.markers == 1);
    assert(c2.max_pkt <= 1200);
    assert(c2.is_idr == 1);
    assert(c2.out_len == sizeof(idr));
    assert(memcmp(c2.out, idr, sizeof(idr)) == 0);

    printf("TEST_H264_RTP OK (single=%d pkt, idr=%d pkts, max_pkt=%zu)\n",
           n1, n2, c2.max_pkt);
    return 0;
}
