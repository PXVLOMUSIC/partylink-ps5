#include "psn_srtp.h"
#include "psn_webrtc.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* 1. STUN Binding Request + Response */
    uint8_t txn[12] = {1,2,3,4,5,6,7,8,9,10,11,12};
    uint8_t sbuf[160];
    size_t slen = psn_stun_build_binding_req(txn, "rufrag:lufrag", "remotepwd",
                                             0x1122334455667788ULL, sbuf, sizeof(sbuf));
    assert(slen > 20u);
    assert(psn_stun_is_packet(sbuf, slen) == 1);

    uint8_t sresp[96];
    size_t rlen = psn_stun_build_binding_resp(txn, 0x01020304u, 0x1234u, "localpwd", sresp, sizeof(sresp));
    assert(rlen > 20u);
    assert(psn_stun_is_packet(sresp, rlen) == 1);

    /* 2. SRTP protect (client) <-> unprotect (server) */
    uint8_t km[60];
    for (size_t i = 0; i < sizeof(km); ++i) km[i] = (uint8_t)(i + 1u);

    psn_srtp_ctx_t cli, srv;
    assert(psn_srtp_init(&cli, km, 1) == 0);
    assert(psn_srtp_init(&srv, km, 0) == 0);

    uint8_t rtp[64];
    memset(rtp, 0, sizeof(rtp));
    rtp[0] = 0x80u; rtp[1] = 111u;
    rtp[2] = 0x00u; rtp[3] = 0x2au; /* seq 42 */
    rtp[8] = 0x11u; rtp[9] = 0x22u; rtp[10] = 0x33u; rtp[11] = 0x44u;
    memcpy(rtp + 12, "opus-frame-test", 15);

    uint8_t enc[128], dec[128];
    size_t elen = 0, dlen = 0;
    assert(psn_srtp_protect(&cli, rtp, 27u, enc, sizeof(enc), &elen) == 0);
    assert(elen == 37u);
    assert(memcmp(enc + 12, rtp + 12, 15) != 0);

    assert(psn_srtp_unprotect(&srv, enc, elen, dec, sizeof(dec), &dlen) == 0);
    assert(dlen == 27u);
    assert(memcmp(dec, rtp, 27u) == 0);

    /* Tamper check must fail */
    enc[15] ^= 0x01u;
    assert(psn_srtp_unprotect(&srv, enc, elen, dec, sizeof(dec), &dlen) != 0);

    /* 3. SDP Offer parse + Answer build */
    const char *offer =
        "v=0\r\n"
        "o=- 1 1 IN IP4 0.0.0.0\r\n"
        "s=-\r\n"
        "t=0 0\r\n"
        "m=audio 10000 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=mid:audio\r\n"
        "a=ice-ufrag:sonyUfrag\r\n"
        "a=ice-pwd:sonyPwd123456\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=candidate:1 1 udp 2130706431 35.180.10.20 10000 typ host\r\n"
        "m=application 10000 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "a=mid:data\r\n";

    psn_webrtc_sdp_t parsed;
    assert(psn_webrtc_parse_offer(offer, &parsed) == 0);
    assert(strcmp(parsed.remote_ip, "35.180.10.20") == 0);
    assert(parsed.remote_port == 10000);
    assert(parsed.opus_pt == 111);
    assert(parsed.has_app == 1);

    char ans[2048];
    assert(psn_webrtc_build_answer(&parsed, "lu", "lpwd", "11:22:33", 0x12345678u, ans, sizeof(ans)) == 0);
    assert(strstr(ans, "a=setup:active") != NULL);
    assert(strstr(ans, "a=mid:audio") != NULL);
    assert(strstr(ans, "a=mid:data") != NULL);

    printf("ALL_VOICE_TESTS_PASSED\n");
    return 0;
}
