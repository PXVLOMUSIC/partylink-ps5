#ifndef PSN_OPUS_H
#define PSN_OPUS_H

#include <stdint.h>

#define PSN_OPUS_SAMPLE_RATE      48000
#define PSN_OPUS_CHANNELS         1
#define PSN_OPUS_FRAME_SAMPLES    960 /* 20 ms @ 48 kHz */
#define PSN_OPUS_MAX_PACKET_BYTES 512
#define PSN_OPUS_DEFAULT_BITRATE  32000

typedef struct psn_opus_ctx psn_opus_ctx_t;

/**
 * Crea un contexto combinado OpusEncoder + OpusDecoder para VoIP (48 kHz mono, 20 ms).
 * Devuelve NULL si falla y rellena *out_err con el código de Opus.
 */
psn_opus_ctx_t *psn_opus_create(int bitrate_bps, int *out_err);

/**
 * Codifica 960 muestras PCM S16 mono en out_pkt (máx. max_bytes).
 * Devuelve el número de bytes generados (> 0) o un código de error negativo (< 0).
 */
int psn_opus_encode(psn_opus_ctx_t *ctx, const int16_t *pcm960,
                    uint8_t *out_pkt, int max_bytes);

/**
 * Decodifica un paquete Opus en 960 muestras PCM S16 mono.
 * Si pkt == NULL o pkt_len == 0, invoca PLC (Packet Loss Concealment).
 * Devuelve el número de muestras decodificadas (960) o < 0 en error.
 */
int psn_opus_decode(psn_opus_ctx_t *ctx, const uint8_t *pkt, int pkt_len,
                    int16_t *out_pcm960);

/** Libera encoder, decoder y el propio contexto. */
void psn_opus_destroy(psn_opus_ctx_t *ctx);

#endif /* PSN_OPUS_H */
