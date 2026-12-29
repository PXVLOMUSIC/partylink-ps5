#include "psn_share.h"
#include "psn_ws.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* 1. RFC 6455 WebSocket masking + header parse */
    const uint8_t mk[4] = {0xaa, 0xbb, 0xcc, 0xdd};
    const char *msg = "protoo-hello";
    uint8_t frame[64];
    size_t flen = psn_ws_build_frame(0x1u, (const uint8_t *)msg, strlen(msg), mk, frame, sizeof(frame));
    assert(flen == 6u + strlen(msg));

    uint8_t op = 0;
    uint64_t plen = 0;
    size_t hlen = 0;
    assert(psn_ws_parse_frame_hdr(frame, flen, &op, &plen, &hlen) == 0);
    assert(op == 0x1u && plen == strlen(msg) && hlen == 6u);

    /* 2. RFC 6184 H.264 Single NAL (IDR=5) */
    const uint8_t idr[4] = {0x65, 0x88, 0x84, 0x21};
    uint8_t out[64];
    int is_idr = 0;
    size_t n = psn_h264_depacketize(idr, sizeof(idr), out, sizeof(out), &is_idr);
    assert(n == 8u && is_idr == 1);
    assert(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 1 && out[4] == 0x65);

    /* 3. RFC 6184 H.264 FU-A (S=1 then S=0) */
    const uint8_t fua1[4] = {0x7c, 0x85, 0x11, 0x22}; /* NRI=3, type=5 (IDR) */
    const uint8_t fua2[4] = {0x7c, 0x45, 0x33, 0x44};
    is_idr = 0;
    size_t n1 = psn_h264_depacketize(fua1, sizeof(fua1), out, sizeof(out), &is_idr);
    assert(n1 == 7u && is_idr == 1 && out[4] == 0x65 && out[5] == 0x11 && out[6] == 0x22);
    size_t n2 = psn_h264_depacketize(fua2, sizeof(fua2), out + n1, sizeof(out) - n1, &is_idr);
    assert(n2 == 2u && out[7] == 0x33 && out[8] == 0x44);

    printf("ALL_SHARE_TESTS_PASSED\n");
    return 0;
}
