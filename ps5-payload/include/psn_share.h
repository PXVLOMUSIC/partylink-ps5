#ifndef PSN_SHARE_H
#define PSN_SHARE_H

#include <stddef.h>
#include <stdint.h>

#define SHARE_STATE_IDLE      0
#define SHARE_STATE_SIGNALING 1
#define SHARE_STATE_ICE       2
#define SHARE_STATE_DTLS      3
#define SHARE_STATE_STREAMING 4
#define SHARE_STATE_ERROR     5

typedef struct {
    char hash[256];
    char session_id[128];
    char sfu_id[128];
    char sig_host[128];
    uint16_t sig_port;
    char party_session_id[96];
} psn_broadcast_info_t;

typedef struct {
    int state;
    uint64_t video_packets;
    uint64_t audio_packets;
    uint64_t video_bytes;
    char layer[24];
    char last_error[128];
} psn_share_stats_t;

/* Depaquetizador puro RFC 6184 H.264 RTP -> Annex B */
size_t psn_h264_depacketize(const uint8_t *rtp_payload,
                            size_t len,
                            uint8_t *out,
                            size_t cap,
                            int *out_is_idr);

/* Empaquetador puro RFC 6184 H.264 NAL (sin start code) -> paquetes RTP (Single / FU-A) */
typedef void (*psn_rtp_emit_cb_t)(const uint8_t *payload, size_t len, int marker, void *user);
int psn_h264_packetize(const uint8_t *nal,
                       size_t len,
                       size_t max_payload,
                       int end_of_au,
                       psn_rtp_emit_cb_t emit,
                       void *user);

int psn_share_start(const psn_broadcast_info_t *info, const char *access_token);
void psn_share_stop(void);
void psn_share_get_stats(psn_share_stats_t *out);
size_t psn_share_read_video(uint8_t *out, size_t max_len, uint64_t *cursor);

#endif /* PSN_SHARE_H */
