#include "psn_srtp.h"

#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xffu);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

static void put_be64(uint8_t *p, uint64_t v) {
    put_be32(p, (uint32_t)(v >> 32));
    put_be32(p + 4, (uint32_t)(v & 0xffffffffu));
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xedb88320u & mask);
        }
    }
    return crc ^ 0xffffffffu;
}

static void hmac_sha1(const uint8_t *key, size_t klen,
                      const uint8_t *data, size_t dlen,
                      uint8_t out[20]) {
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    (void)mbedtls_md_hmac(md, key, klen, data, dlen, out);
}

int psn_stun_is_packet(const uint8_t *buf, size_t len) {
    if (!buf || len < 20u) return 0;
    if ((buf[0] & 0xc0u) != 0u) return 0;
    return (buf[4] == 0x21u && buf[5] == 0x12u && buf[6] == 0xa4u && buf[7] == 0x42u);
}

static size_t append_stun_attr(uint8_t *buf, size_t pos, uint16_t type,
                               const uint8_t *val, uint16_t vlen) {
    put_be16(buf + pos, type);
    put_be16(buf + pos + 2, vlen);
    if (vlen > 0 && val) memcpy(buf + pos + 4, val, vlen);
    size_t pad = (4u - (vlen & 3u)) & 3u;
    for (size_t i = 0; i < pad; ++i) buf[pos + 4 + vlen + i] = 0;
    return pos + 4 + vlen + pad;
}

static size_t finalize_stun(uint8_t *out, size_t pos, const char *pwd) {
    if (pwd && pwd[0] != '\0') {
        /* MESSAGE-INTEGRITY (0x0008): length field temporarily includes 24 bytes */
        put_be16(out + 2, (uint16_t)(pos + 24u - 20u));
        uint8_t mac[20];
        hmac_sha1((const uint8_t *)pwd, strlen(pwd), out, pos, mac);
        pos = append_stun_attr(out, pos, 0x0008u, mac, 20u);
    }
    /* FINGERPRINT (0x8028): length field includes 8 bytes */
    put_be16(out + 2, (uint16_t)(pos + 8u - 20u));
    uint32_t fp = crc32_ieee(out, pos) ^ 0x5354554eu;
    uint8_t fp_b[4];
    put_be32(fp_b, fp);
    pos = append_stun_attr(out, pos, 0x8028u, fp_b, 4u);
    put_be16(out + 2, (uint16_t)(pos - 20u));
    return pos;
}

size_t psn_stun_build_binding_req(const uint8_t txn_id[12],
                                  const char *username,
                                  const char *remote_pwd,
                                  uint64_t tie_breaker,
                                  uint8_t *out,
                                  size_t cap) {
    if (!txn_id || !out || cap < 128u) return 0;
    put_be16(out + 0, 0x0001u); /* Binding Request */
    put_be16(out + 2, 0u);
    put_be32(out + 4, 0x2112a442u);
    memcpy(out + 8, txn_id, 12);
    size_t pos = 20u;

    if (username && username[0]) {
        pos = append_stun_attr(out, pos, 0x0006u, (const uint8_t *)username, (uint16_t)strlen(username));
    }
    uint8_t prio[4];
    put_be32(prio, 1862270975u);
    pos = append_stun_attr(out, pos, 0x0024u, prio, 4u); /* PRIORITY */

    uint8_t tie[8];
    put_be64(tie, tie_breaker);
    pos = append_stun_attr(out, pos, 0x8029u, tie, 8u); /* ICE-CONTROLLED */

    return finalize_stun(out, pos, remote_pwd);
}

size_t psn_stun_build_binding_resp(const uint8_t txn_id[12],
                                   uint32_t mapped_ip_be,
                                   uint16_t mapped_port_be,
                                   const char *local_pwd,
                                   uint8_t *out,
                                   size_t cap) {
    if (!txn_id || !out || cap < 96u) return 0;
    put_be16(out + 0, 0x0101u); /* Binding Success */
    put_be16(out + 2, 0u);
    put_be32(out + 4, 0x2112a442u);
    memcpy(out + 8, txn_id, 12);
    size_t pos = 20u;

    uint8_t xma[8];
    xma[0] = 0x00u;
    xma[1] = 0x01u; /* IPv4 */
    xma[2] = (uint8_t)(((const uint8_t *)&mapped_port_be)[0] ^ 0x21u);
    xma[3] = (uint8_t)(((const uint8_t *)&mapped_port_be)[1] ^ 0x12u);
    const uint8_t *ipb = (const uint8_t *)&mapped_ip_be;
    xma[4] = (uint8_t)(ipb[0] ^ 0x21u);
    xma[5] = (uint8_t)(ipb[1] ^ 0x12u);
    xma[6] = (uint8_t)(ipb[2] ^ 0xa4u);
    xma[7] = (uint8_t)(ipb[3] ^ 0x42u);
    pos = append_stun_attr(out, pos, 0x0020u, xma, 8u); /* XOR-MAPPED-ADDRESS */

    return finalize_stun(out, pos, local_pwd);
}

static int srtp_kdf(const uint8_t master_key[16],
                    const uint8_t master_salt[14],
                    uint8_t label,
                    uint8_t *out,
                    size_t out_len) {
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_enc(&aes, master_key, 128) != 0) {
        mbedtls_aes_free(&aes);
        return -1;
    }

    uint8_t x[16];
    uint8_t block[16];
    size_t pos = 0;
    uint16_t blk_idx = 0;

    while (pos < out_len) {
        memset(x, 0, sizeof(x));
        memcpy(x, master_salt, 14);
        x[7] ^= label;
        x[14] = (uint8_t)(blk_idx >> 8);
        x[15] = (uint8_t)(blk_idx & 0xffu);
        if (mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, x, block) != 0) {
            mbedtls_aes_free(&aes);
            return -1;
        }
        size_t take = (out_len - pos < 16u) ? (out_len - pos) : 16u;
        memcpy(out + pos, block, take);
        pos += take;
        blk_idx++;
    }

    mbedtls_aes_free(&aes);
    return 0;
}

static int init_dir(psn_srtp_dir_t *d, const uint8_t key[16], const uint8_t salt[14]) {
    memset(d, 0, sizeof(*d));
    if (srtp_kdf(key, salt, 0x00u, d->enc_key, 16u) != 0 ||
        srtp_kdf(key, salt, 0x01u, d->auth_key, 20u) != 0 ||
        srtp_kdf(key, salt, 0x02u, d->salt, 14u) != 0 ||
        srtp_kdf(key, salt, 0x03u, d->rtcp_enc_key, 16u) != 0 ||
        srtp_kdf(key, salt, 0x04u, d->rtcp_auth_key, 20u) != 0 ||
        srtp_kdf(key, salt, 0x05u, d->rtcp_salt, 14u) != 0) {
        return -1;
    }
    d->initialized = 1;
    return 0;
}

int psn_srtp_init(psn_srtp_ctx_t *ctx, const uint8_t key_mat[60], int is_client) {
    if (!ctx || !key_mat) return -1;
    /* RFC 5764: client_key[16], server_key[16], client_salt[14], server_salt[14] */
    const uint8_t *ck = key_mat;
    const uint8_t *sk = key_mat + 16;
    const uint8_t *cs = key_mat + 32;
    const uint8_t *ss = key_mat + 46;

    if (is_client) {
        if (init_dir(&ctx->tx, ck, cs) != 0) return -1;
        if (init_dir(&ctx->rx, sk, ss) != 0) return -1;
    } else {
        if (init_dir(&ctx->tx, sk, ss) != 0) return -1;
        if (init_dir(&ctx->rx, ck, cs) != 0) return -1;
    }
    return 0;
}

static int rtp_header_len(const uint8_t *rtp, size_t len) {
    if (len < 12u) return -1;
    uint8_t cc = rtp[0] & 0x0fu;
    size_t hlen = 12u + (size_t)cc * 4u;
    if (hlen > len) return -1;
    if (rtp[0] & 0x10u) { /* X bit */
        if (hlen + 4u > len) return -1;
        uint16_t ext_words = get_be16(rtp + hlen + 2u);
        hlen += 4u + (size_t)ext_words * 4u;
        if (hlen > len) return -1;
    }
    return (int)hlen;
}

static psn_srtp_ssrc_t *get_ssrc_state(psn_srtp_dir_t *d, uint32_t ssrc) {
    for (int i = 0; i < d->ssrc_count; ++i) {
        if (d->ssrcs[i].ssrc == ssrc) return &d->ssrcs[i];
    }
    if (d->ssrc_count < PSN_SRTP_MAX_SSRC) {
        psn_srtp_ssrc_t *st = &d->ssrcs[d->ssrc_count++];
        memset(st, 0, sizeof(*st));
        st->ssrc = ssrc;
        return st;
    }
    psn_srtp_ssrc_t *st = &d->ssrcs[0];
    memset(st, 0, sizeof(*st));
    st->ssrc = ssrc;
    return st;
}

static uint64_t estimate_index(psn_srtp_ssrc_t *d, uint16_t seq, uint32_t *out_roc) {
    if (!d->have_seq) {
        *out_roc = d->roc;
        return ((uint64_t)d->roc << 16) | seq;
    }
    uint32_t v = d->roc;
    if (d->s_l < 32768u) {
        if ((int32_t)seq - (int32_t)d->s_l > 32768) v = d->roc - 1u;
    } else {
        if ((int32_t)d->s_l - 32768 > (int32_t)seq) v = d->roc + 1u;
    }
    *out_roc = v;
    return ((uint64_t)v << 16) | seq;
}

static void update_seq(psn_srtp_ssrc_t *d, uint16_t seq, uint32_t v) {
    if (!d->have_seq) {
        d->s_l = seq;
        d->have_seq = 1;
        return;
    }
    if (v > d->roc) {
        d->roc = v;
        d->s_l = seq;
    } else if (v == d->roc && seq > d->s_l) {
        d->s_l = seq;
    }
}

static int aes_cm_crypt(const uint8_t enc_key[16],
                        const uint8_t salt[14],
                        uint32_t ssrc,
                        uint64_t idx,
                        const uint8_t *in,
                        uint8_t *out,
                        size_t len) {
    uint8_t iv[16];
    memset(iv, 0, sizeof(iv));
    memcpy(iv, salt, 14);

    uint8_t ssrc_b[4];
    put_be32(ssrc_b, ssrc);
    for (int i = 0; i < 4; ++i) iv[4 + i] ^= ssrc_b[i];

    uint8_t idx_b[8];
    put_be64(idx_b, idx);
    for (int i = 0; i < 6; ++i) iv[8 + i] ^= idx_b[2 + i];

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (mbedtls_aes_setkey_enc(&aes, enc_key, 128) != 0) {
        mbedtls_aes_free(&aes);
        return -1;
    }
    size_t nc_off = 0;
    uint8_t sb[16];
    memset(sb, 0, sizeof(sb));
    int rc = mbedtls_aes_crypt_ctr(&aes, len, &nc_off, iv, sb, in, out);
    mbedtls_aes_free(&aes);
    return (rc == 0) ? 0 : -1;
}

int psn_srtp_protect(psn_srtp_ctx_t *ctx,
                     const uint8_t *rtp,
                     size_t rtp_len,
                     uint8_t *out,
                     size_t out_cap,
                     size_t *out_len) {
    if (!ctx || !ctx->tx.initialized || !rtp || !out || !out_len) return -1;
    int hlen = rtp_header_len(rtp, rtp_len);
    if (hlen < 12 || rtp_len + 10u > out_cap) return -1;

    uint16_t seq = get_be16(rtp + 2);
    uint32_t ssrc = get_be32(rtp + 8);
    psn_srtp_ssrc_t *ss = get_ssrc_state(&ctx->tx, ssrc);
    uint32_t roc = 0;
    uint64_t idx = estimate_index(ss, seq, &roc);

    memcpy(out, rtp, (size_t)hlen);
    size_t plen = rtp_len - (size_t)hlen;
    if (plen > 0) {
        if (aes_cm_crypt(ctx->tx.enc_key, ctx->tx.salt, ssrc, idx,
                         rtp + hlen, out + hlen, plen) != 0) {
            return -1;
        }
    }

    /* HMAC-SHA1 over (encrypted_rtp || ROC_BE), truncated to 10 bytes */
    uint8_t auth_buf[1600];
    if (rtp_len + 4u > sizeof(auth_buf)) return -1;
    memcpy(auth_buf, out, rtp_len);
    put_be32(auth_buf + rtp_len, roc);
    uint8_t mac[20];
    hmac_sha1(ctx->tx.auth_key, 20u, auth_buf, rtp_len + 4u, mac);
    memcpy(out + rtp_len, mac, 10u);

    update_seq(ss, seq, roc);
    *out_len = rtp_len + 10u;
    return 0;
}

int psn_srtp_unprotect(psn_srtp_ctx_t *ctx,
                       const uint8_t *srtp,
                       size_t srtp_len,
                       uint8_t *out,
                       size_t out_cap,
                       size_t *out_len) {
    if (!ctx || !ctx->rx.initialized || !srtp || !out || !out_len) return -1;
    if (srtp_len < 22u) return -1; /* min 12B RTP + 10B tag */
    size_t rtp_len = srtp_len - 10u;
    int hlen = rtp_header_len(srtp, rtp_len);
    if (hlen < 12 || rtp_len > out_cap) return -1;

    uint16_t seq = get_be16(srtp + 2);
    uint32_t ssrc = get_be32(srtp + 8);
    psn_srtp_ssrc_t *ss = get_ssrc_state(&ctx->rx, ssrc);
    uint32_t roc = 0;
    uint64_t idx = estimate_index(ss, seq, &roc);

    uint8_t auth_buf[1600];
    if (rtp_len + 4u > sizeof(auth_buf)) return -1;
    memcpy(auth_buf, srtp, rtp_len);
    put_be32(auth_buf + rtp_len, roc);
    uint8_t mac[20];
    hmac_sha1(ctx->rx.auth_key, 20u, auth_buf, rtp_len + 4u, mac);

    uint8_t diff = 0;
    for (int i = 0; i < 10; ++i) diff |= (uint8_t)(mac[i] ^ srtp[rtp_len + (size_t)i]);
    if (diff != 0) return -1;

    memcpy(out, srtp, (size_t)hlen);
    size_t plen = rtp_len - (size_t)hlen;
    if (plen > 0) {
        if (aes_cm_crypt(ctx->rx.enc_key, ctx->rx.salt, ssrc, idx,
                         srtp + hlen, out + hlen, plen) != 0) {
            return -1;
        }
    }

    update_seq(ss, seq, roc);
    *out_len = rtp_len;
    return 0;
}

int psn_srtp_protect_rtcp(psn_srtp_ctx_t *ctx,
                          const uint8_t *rtcp,
                          size_t rtcp_len,
                          uint8_t *out,
                          size_t out_cap,
                          size_t *out_len) {
    if (!ctx || !ctx->tx.initialized || !rtcp || rtcp_len < 8u || !out || !out_len) return -1;
    if (rtcp_len + 14u > out_cap) return -1; /* 4B SRTCP index + 10B HMAC tag */
    uint32_t ssrc = get_be32(rtcp + 4);
    uint32_t idx = ctx->tx.rtcp_index++ & 0x7fffffffu;
    memcpy(out, rtcp, 8u);
    if (rtcp_len > 8u) {
        if (aes_cm_crypt(ctx->tx.rtcp_enc_key, ctx->tx.rtcp_salt, ssrc, (uint64_t)idx,
                         rtcp + 8u, out + 8u, rtcp_len - 8u) != 0) {
            return -1;
        }
    }
    uint32_t e_idx = 0x80000000u | idx; /* E-bit = 1 (encrypted) */
    put_be32(out + rtcp_len, e_idx);
    uint8_t mac[20];
    hmac_sha1(ctx->tx.rtcp_auth_key, 20u, out, rtcp_len + 4u, mac);
    memcpy(out + rtcp_len + 4u, mac, 10u);
    *out_len = rtcp_len + 14u;
    return 0;
}
