/* Exercise the actual signaling code without a remote socket or console credentials. */
#include "../src/net/psn_webrtc.c"
#include <assert.h>

void net_log_printf(const char *format, ...) { (void)format; }

static void make_offer(char *sdp, size_t cap, const char *session_direction,
                       const char *media_direction, int payload, const char *ufrag) {
    int n = snprintf(sdp, cap,
        "v=0\r\no=- 1 1 IN IP4 192.0.2.1\r\ns=-\r\nt=0 0\r\n"
        "%s"
        "m=audio 10000 UDP/TLS/RTP/SAVPF %d\r\na=mid:audio\r\n"
        "a=ice-ufrag:%s\r\na=ice-pwd:fixtureOnlyPassword\r\n"
        "a=fingerprint:sha-256 AA:BB:CC\r\n"
        "a=rtpmap:%d opus/48000/2\r\n%s"
        "a=candidate:1 1 udp 2130706431 192.0.2.1 10000 typ host\r\n",
        session_direction, payload, ufrag, payload, media_direction);
    assert(n > 0 && (size_t)n < cap);
}

int main(void) {
    const struct { const char *offer, *answer; int send; } cases[] = {
        {"", "a=sendrecv\r\n", 1},
        {"a=recvonly\r\n", "a=sendonly\r\n", 1},
        {"a=sendonly\r\n", "a=recvonly\r\n", 0},
        {"a=inactive\r\n", "a=inactive\r\n", 0}
    };
    rtc_session_t session = {0};
    char sdp[1024], answer[2048];
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        make_offer(sdp, sizeof(sdp), cases[i].offer, "", 111, "fixture");
        for (int app = 0; app < 2; ++app) {
            if (app) strcat(sdp, "m=application 9 DTLS/SCTP 5000\r\na=mid:data\r\n");
            assert(psn_webrtc_parse_offer(sdp, &session.offer) == 0);
            assert(session.offer.has_app == app);
            assert(psn_webrtc_build_answer(&session.offer, "u", "p", "AA:BB", 42, answer, sizeof(answer)) == 0);
            assert(strstr(answer, cases[i].answer));
            assert((strstr(answer, "a=ssrc:") != NULL) == cases[i].send);
        }
    }
    make_offer(sdp, sizeof(sdp), "a=sendonly\r\n", "a=recvonly\r\n", 111, "fixture");
    assert(psn_webrtc_parse_offer(sdp, &session.offer) == 0);
    assert(session.offer.audio_dir == WEBRTC_RECVONLY);

    session.origin_version = session.pending_origin_version = 2u;
    session.pending_media_format = media_format(&session.offer);
    atomic_init(&session.media_format, session.pending_media_format);
    atomic_init(&session.answered, 0);
    g_sess = &session;
    g_rtc_running = 1;
    psn_webrtc_mark_answered();
    assert(g_rtc_stats.can_send && !g_rtc_stats.can_receive);

    make_offer(sdp, sizeof(sdp), "", "a=sendrecv\r\n", 115, "fixture");
    assert(psn_webrtc_renegotiate(sdp, answer, sizeof(answer)) == 0);
    assert(strstr(answer, "a=rtpmap:115 opus/48000/2"));
    assert(strstr(answer, "o=- 0 3 IN IP4"));
    assert((atomic_load(&session.media_format) >> 2) == 111 && !g_rtc_stats.can_receive);
    psn_webrtc_mark_answered();
    assert((atomic_load(&session.media_format) >> 2) == 115);
    assert(g_rtc_stats.can_send && g_rtc_stats.can_receive);
    assert(psn_webrtc_renegotiate(sdp, answer, sizeof(answer)) == 0);
    assert(strstr(answer, "o=- 0 3 IN IP4"));

    make_offer(sdp, sizeof(sdp), "", "a=inactive\r\n", 116, "different");
    assert(psn_webrtc_renegotiate(sdp, answer, sizeof(answer)) != 0);
    assert((atomic_load(&session.media_format) >> 2) == 115 && g_rtc_stats.can_receive);
    puts("PASS offer directions, bundled answer, acknowledged renegotiation and incompatible transport update");
}
