#ifndef PSN_PS5_AUDIO_H
#define PSN_PS5_AUDIO_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t out_handle;
    int32_t out_port_type; /* 2=VOICE, 1=BGM, 0=MAIN, -1 si cerrado */
    int32_t in_handle;
    uint32_t in_rate;      /* 48000 o 16000, 0 si cerrado */
    uint32_t in_grain;
    int32_t user_id;
    int32_t mode;          /* 0=IDLE, 1=LOOPBACK, 2=BRIDGE */
    int32_t volume_pct;    /* 0..200 */
    int32_t muted;         /* 0/1 */
    int32_t deafened;      /* 0/1 */
    uint64_t in_frames;
    uint64_t out_frames;
    uint64_t underruns;
    uint64_t trims;
    int32_t mic_peak;      /* 0..32767 */
    float mic_rms_db;      /* -96.0f..0.0f */
    int hw_muted;          /* 0/1 */
    uint32_t ring_queued_ms;
} ps5_audio_stats_t;

int ps5_audio_start(int mode, int volume_pct, int muted, int deafened);
int ps5_audio_start_loopback(float gain);
void ps5_audio_set_mode(int mode);
void ps5_audio_set_volume(int volume_pct);
void ps5_audio_set_muted(int muted);
void ps5_audio_set_deafened(int deafened);
void ps5_audio_set_out_port(int port_type);
void ps5_audio_trigger_chime(void);
void ps5_audio_trigger_sfx(int kind); /* 1=join, 2=leave, 3=msg, 4=info */
void ps5_audio_set_sfx_enabled(int enabled);
void ps5_audio_get_stats(ps5_audio_stats_t *out);
void ps5_audio_get_mic_bands(uint8_t out_bands[16]);
void ps5_audio_get_stats_and_bands(ps5_audio_stats_t *out, uint8_t out_bands[16], int want_bands);
size_t ps5_audio_read_mic(int16_t *out, size_t max_samples);
size_t ps5_audio_write_spk(const int16_t *in, size_t count);
void ps5_audio_request_stop(void);
void ps5_audio_stop(void);

#endif /* PSN_PS5_AUDIO_H */
