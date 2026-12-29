#ifndef PSN_SRTP_H
#define PSN_SRTP_H

#include <stddef.h>
#include <stdint.h>

#define PSN_SRTP_MAX_SSRC 16

typedef struct {
    uint32_t ssrc;
    uint32_t roc;
    uint16_t s_l;
    int have_seq;
} psn_srtp_ssrc_t;

typedef struct {
    int initialized;
    uint8_t enc_key[16];
    uint8_t auth_key[20];
    uint8_t salt[14];
    uint8_t rtcp_enc_key[16];
    uint8_t rtcp_auth_key[20];
    uint8_t rtcp_salt[14];
    uint32_t rtcp_index;
    int ssrc_count;
    psn_srtp_ssrc_t ssrcs[PSN_SRTP_MAX_SSRC];
} psn_srtp_dir_t;

typedef struct {
    psn_srtp_dir_t tx;
    psn_srtp_dir_t rx;
} psn_srtp_ctx_t;

/* STUN helpers (RFC 5389) */
int psn_stun_is_packet(const uint8_t *buf, size_t len);
size_t psn_stun_build_binding_req(const uint8_t txn_id[12],
                                  const char *username,
                                  const char *remote_pwd,
                                  uint64_t tie_breaker,
                                  uint8_t *out,
                                  size_t cap);
size_t psn_stun_build_binding_resp(const uint8_t txn_id[12],
                                   uint32_t mapped_ip_be,
                                   uint16_t mapped_port_be,
                                   const char *local_pwd,
                                   uint8_t *out,
                                   size_t cap);

/* SRTP AES-128-CM + HMAC-SHA1-80 (RFC 3711) */
int psn_srtp_init(psn_srtp_ctx_t *ctx, const uint8_t key_mat[60], int is_client);
int psn_srtp_protect(psn_srtp_ctx_t *ctx,
                     const uint8_t *rtp,
                     size_t rtp_len,
                     uint8_t *out,
                     size_t out_cap,
                     size_t *out_len);
int psn_srtp_unprotect(psn_srtp_ctx_t *ctx,
                       const uint8_t *srtp,
                       size_t srtp_len,
                       uint8_t *out,
                       size_t out_cap,
                       size_t *out_len);
int psn_srtp_protect_rtcp(psn_srtp_ctx_t *ctx,
                          const uint8_t *rtcp,
                          size_t rtcp_len,
                          uint8_t *out,
                          size_t out_cap,
                          size_t *out_len);

#endif /* PSN_SRTP_H */
