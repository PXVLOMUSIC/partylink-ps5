#include "psn_opus.h"
#include "net_log.h"

#include <opus/opus.h>
#include <stdlib.h>

struct psn_opus_ctx {
    OpusEncoder *enc;
    OpusDecoder *dec;
};

psn_opus_ctx_t *psn_opus_create(int bitrate_bps, int *out_err) {
    int err = OPUS_OK;
    if (bitrate_bps <= 0) {
        bitrate_bps = PSN_OPUS_DEFAULT_BITRATE;
    }

    psn_opus_ctx_t *ctx = (psn_opus_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) {
        if (out_err) *out_err = OPUS_ALLOC_FAIL;
        return NULL;
    }

    ctx->enc = opus_encoder_create(PSN_OPUS_SAMPLE_RATE, PSN_OPUS_CHANNELS,
                                   OPUS_APPLICATION_VOIP, &err);
    if (!ctx->enc || err != OPUS_OK) {
        net_log_printf("[opus] opus_encoder_create error: %s (%d)",
                       opus_strerror(err), err);
        if (out_err) *out_err = err;
        psn_opus_destroy(ctx);
        return NULL;
    }

    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_BITRATE(bitrate_bps));
    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_COMPLEXITY(5));
    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_INBAND_FEC(1));
    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_PACKET_LOSS_PERC(5));
    (void)opus_encoder_ctl(ctx->enc, OPUS_SET_DTX(0));

    ctx->dec = opus_decoder_create(PSN_OPUS_SAMPLE_RATE, PSN_OPUS_CHANNELS, &err);
    if (!ctx->dec || err != OPUS_OK) {
        net_log_printf("[opus] opus_decoder_create error: %s (%d)",
                       opus_strerror(err), err);
        if (out_err) *out_err = err;
        psn_opus_destroy(ctx);
        return NULL;
    }

    if (out_err) *out_err = OPUS_OK;
    return ctx;
}

int psn_opus_encode(psn_opus_ctx_t *ctx, const int16_t *pcm960,
                    uint8_t *out_pkt, int max_bytes) {
    if (!ctx || !ctx->enc || !pcm960 || !out_pkt || max_bytes <= 0) {
        return OPUS_BAD_ARG;
    }
    int n = opus_encode(ctx->enc, pcm960, PSN_OPUS_FRAME_SAMPLES,
                        out_pkt, max_bytes);
    if (n < 0) {
        net_log_printf("[opus] opus_encode error: %s (%d)", opus_strerror(n), n);
    }
    return n;
}

int psn_opus_decode(psn_opus_ctx_t *ctx, const uint8_t *pkt, int pkt_len,
                    int16_t *out_pcm960) {
    if (!ctx || !ctx->dec || !out_pcm960) {
        return OPUS_BAD_ARG;
    }
    int n = opus_decode(ctx->dec, pkt, pkt_len, out_pcm960,
                        PSN_OPUS_FRAME_SAMPLES, 0);
    if (n < 0) {
        net_log_printf("[opus] opus_decode error: %s (%d)", opus_strerror(n), n);
    }
    return n;
}

void psn_opus_destroy(psn_opus_ctx_t *ctx) {
    if (!ctx) {
        return;
    }
    if (ctx->enc) {
        opus_encoder_destroy(ctx->enc);
        ctx->enc = NULL;
    }
    if (ctx->dec) {
        opus_decoder_destroy(ctx->dec);
        ctx->dec = NULL;
    }
    free(ctx);
}
