#ifndef PSN_WEBRTC_H
#define PSN_WEBRTC_H

#include <stddef.h>
#include <stdint.h>

#define WEBRTC_STATE_IDLE      0
#define WEBRTC_STATE_ICE       1
#define WEBRTC_STATE_DTLS      2
#define WEBRTC_STATE_CONNECTED 3
#define WEBRTC_STATE_ERROR     4

#define WEBRTC_MAX_CANDS 8
#define WEBRTC_MAX_AUDIO_SECS 16

typedef enum {
    WEBRTC_SENDRECV,
    WEBRTC_RECVONLY,
    WEBRTC_SENDONLY,
    WEBRTC_INACTIVE
} psn_webrtc_direction_t;

typedef struct {
    char mid[16];
    int opus_pt;
    int opus_rate;
    int opus_ch;
    psn_webrtc_direction_t dir;
} psn_webrtc_audio_sec_t;

typedef struct {
    char ip[64];
    uint16_t port;
    int is_srflx;
} psn_webrtc_cand_t;

typedef struct {
    char remote_ip[64];
    uint16_t remote_port;
    int cand_count;
    psn_webrtc_cand_t cands[WEBRTC_MAX_CANDS];
    char remote_ufrag[64];
    char remote_pwd[128];
    char remote_fp[128];
    char audio_mid[16];
    char app_mid[16];
    int opus_pt;
    int opus_rate;
    int has_app;
    int legacy_sctp;
    uint16_t remote_sctp_port;
    psn_webrtc_direction_t audio_dir;
    int audio_count;
    psn_webrtc_audio_sec_t audios[WEBRTC_MAX_AUDIO_SECS];
    int app_pos;
    int audio_level_ext_id;
} psn_webrtc_sdp_t;

#define WEBRTC_MAX_PEERS 16

typedef struct {
    uint32_t ssrc;
    int vol_pct;
    int muted;
    int speaking;
} psn_webrtc_peer_stat_t;

typedef struct {
    int state;
    int mic_gain_pct;
    uint64_t tx_packets;
    uint64_t rx_packets;
    uint64_t tx_errors;
    uint64_t rx_rtp;
    uint64_t rx_decoded;
    uint64_t rx_udp;
    int dcep_state;
    int can_send;
    int can_receive;
    uint64_t rx_stun;
    uint64_t rx_rtcp;
    uint64_t rx_srtp_err;
    uint64_t rx_opus_err;
    uint8_t last_rx_b0;
    uint8_t last_rx_pt;
    uint16_t last_rx_len;
    char remote_ip[64];
    uint16_t remote_port;
    char last_error[128];
    int peer_count;
    psn_webrtc_peer_stat_t peers[WEBRTC_MAX_PEERS];
} psn_webrtc_stats_t;

int psn_webrtc_parse_offer(const char *sdp, psn_webrtc_sdp_t *out);
int psn_webrtc_build_answer(const psn_webrtc_sdp_t *offer,
                            const char *local_ufrag,
                            const char *local_pwd,
                            const char *local_fp_colon,
                            uint32_t ssrc,
                            char *out,
                            size_t cap);

int psn_webrtc_start(const char *offer_sdp, char *answer_sdp_out, size_t answer_cap);
void psn_webrtc_mark_answered(void);
int psn_webrtc_renegotiate(const char *offer_sdp, char *answer_sdp_out, size_t answer_cap);
void psn_webrtc_set_mic_gain(int pct);
void psn_webrtc_set_peer_audio(uint32_t ssrc, int vol_pct, int muted);
void psn_webrtc_stop(void);
void psn_webrtc_get_stats(psn_webrtc_stats_t *out);
const char *psn_webrtc_last_offer_sdp(void);
int psn_webrtc_sctp_state(void);
void psn_webrtc_set_bridge_ctx(const char *own_peer_id, const char *account_id, const char *duid);
void psn_webrtc_add_remote_peer(const char *peer_id);
int psn_webrtc_take_offer_update(char *out_sdp, size_t cap);
int psn_webrtc_take_member_event(void);
int psn_webrtc_take_dc_deleted(void);
int psn_webrtc_remote_dc_events(void);
int psn_webrtc_needs_reconnect(void);
void psn_webrtc_nudge_peers(void);

#endif /* PSN_WEBRTC_H */
