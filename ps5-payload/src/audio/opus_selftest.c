#include "net_log.h"
#include "psn_opus.h"

#include <math.h>
#include <opus/opus.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

int main(void) {
    (void)net_log_init(NULL, 9099);
    net_log_printf("[opus_selftest] FASE 2 - PASO 1: %s", opus_get_version_string());

    int err = 0;
    psn_opus_ctx_t *ctx = psn_opus_create(PSN_OPUS_DEFAULT_BITRATE, &err);
    if (!ctx) {
        net_log_printf("[opus_selftest] FAIL psn_opus_create err=%d", err);
        net_log_close();
        return 1;
    }

    int16_t pcm_in[PSN_OPUS_FRAME_SAMPLES];
    int16_t pcm_out[PSN_OPUS_FRAME_SAMPLES];
    uint8_t pkts[50][PSN_OPUS_MAX_PACKET_BYTES];
    int pkt_lens[50];

    const double two_pi = 6.28318530717958647692;
    uint32_t sample_idx = 0;

    int min_b = 999999, max_b = 0, sum_b = 0;
    uint64_t t_enc0 = now_us();

    for (int f = 0; f < 50; ++f) {
        for (int i = 0; i < PSN_OPUS_FRAME_SAMPLES; ++i) {
            double s = sin(two_pi * 440.0 * ((double)sample_idx / (double)PSN_OPUS_SAMPLE_RATE));
            pcm_in[i] = (int16_t)(s * 8000.0); /* ~ -12 dBFS */
            sample_idx++;
        }
        int n = psn_opus_encode(ctx, pcm_in, pkts[f], PSN_OPUS_MAX_PACKET_BYTES);
        if (n <= 0 || n >= 200) {
            net_log_printf("[opus_selftest] FAIL encode f=%d n=%d", f, n);
            psn_opus_destroy(ctx);
            net_log_close();
            return 1;
        }
        pkt_lens[f] = n;
        if (n < min_b) min_b = n;
        if (n > max_b) max_b = n;
        sum_b += n;
    }
    uint64_t enc_us = now_us() - t_enc0;

    int32_t dec_peak = 0;
    double sum_sq = 0.0;
    uint64_t n_sq = 0;
    int plc_samples = 0;

    uint64_t t_dec0 = now_us();
    for (int f = 0; f < 50; ++f) {
        int n = (f == 25)
                    ? psn_opus_decode(ctx, NULL, 0, pcm_out) /* PLC frame 25 */
                    : psn_opus_decode(ctx, pkts[f], pkt_lens[f], pcm_out);
        if (n != PSN_OPUS_FRAME_SAMPLES) {
            net_log_printf("[opus_selftest] FAIL decode f=%d n=%d", f, n);
            psn_opus_destroy(ctx);
            net_log_close();
            return 1;
        }
        if (f == 25) {
            plc_samples = n;
        }
        if (f >= 10) {
            for (int i = 0; i < n; ++i) {
                int32_t a = pcm_out[i] < 0 ? -pcm_out[i] : pcm_out[i];
                if (a > dec_peak) dec_peak = a;
                sum_sq += (double)pcm_out[i] * (double)pcm_out[i];
                n_sq++;
            }
        }
    }
    uint64_t dec_us = now_us() - t_dec0;

    double rms = sqrt(sum_sq / (double)n_sq);
    double rms_db = (rms > 1.0) ? (20.0 * log10(rms / 32768.0)) : -96.0;
    double avg_b = (double)sum_b / 50.0;
    double ratio = ((double)(PSN_OPUS_FRAME_SAMPLES * 2)) / avg_b;

    net_log_printf("[opus_selftest] enc 50x20ms: min=%d avg=%.1f max=%d B (ratio=%.1fx) time=%lluus (%.1fus/frame)",
                   min_b, avg_b, max_b, ratio,
                   (unsigned long long)enc_us, (double)enc_us / 50.0);
    net_log_printf("[opus_selftest] dec 50x20ms (incl PLC=%d): peak=%d rms=%.1fdB time=%lluus (%.1fus/frame)",
                   plc_samples, dec_peak, rms_db,
                   (unsigned long long)dec_us, (double)dec_us / 50.0);

    int pass = (dec_peak > 3000);
    net_log_printf("[opus_selftest] RESULT: %s", pass ? "PASS" : "FAIL");

    psn_opus_destroy(ctx);
    net_log_close();
    return pass ? 0 : 1;
}
