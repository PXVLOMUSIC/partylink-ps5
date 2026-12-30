#ifndef PSN_VOICE_FX_H
#define PSN_VOICE_FX_H

#include <stddef.h>
#include <stdint.h>

#define PSN_FX_MAX_CUSTOM_PROFILES 16
#define PSN_FX_MAX_SOUNDS          48

typedef struct {
    char  name[32];
    int   enabled;       /* 0 = bypass, 1 = active */
    int   pitch_cents;   /* -1200 .. +1200 (semitones * 100) */
    int   robot_hz;      /* 0 .. 200 */
    int   robot_mix;     /* 0 .. 100 */
    int   radio_mix;     /* 0 .. 100 */
    int   echo_ms;       /* 20 .. 350 */
    int   echo_mix;      /* 0 .. 100 */
    int   drive_pct;     /* 0 .. 100 */
    int   reverb_mix;    /* 0 .. 100 (long cathedral/cave reverb) */
} psn_voice_fx_params_t;

/* Initialize DSP state, load saved custom profiles and soundboard catalog */
void psn_voice_fx_init(void);
void psn_voice_fx_shutdown(void);

/* Real-time 48 kHz mono PCM processing (called on 20 ms TX frames before opus_encode) */
void psn_voice_fx_process_mic(int16_t *pcm, size_t n);

/* Mix active soundboard clip into TX buffer (and optional local monitor buffer).
 * Returns 1 if a soundboard clip contributed audio to this frame, 0 otherwise. */
int psn_soundboard_mix(int16_t *tx_pcm, int16_t *mon_pcm, size_t n, int *want_monitor);

/* Parameter / preset controls */
void psn_voice_fx_get_params(psn_voice_fx_params_t *out);
void psn_voice_fx_set_params(const psn_voice_fx_params_t *p);
int  psn_voice_fx_apply_preset_by_name(const char *name);
int  psn_voice_fx_save_custom_profile(const char *name, const psn_voice_fx_params_t *p);
int  psn_voice_fx_delete_custom_profile(const char *name);

/* Soundboard controls */
int  psn_soundboard_play(const char *sound_id);
void psn_soundboard_stop(void);
void psn_soundboard_set_config(int vol_pct, int monitor_local);
void psn_soundboard_get_config(int *vol_pct, int *monitor_local);
int  psn_soundboard_save_custom_wav(const char *name, const uint8_t *wav_data, size_t wav_len);
int  psn_soundboard_delete_custom_wav(const char *sound_id);

/* Local FX preview (works even outside a PSN call so user can test voice & sounds) */
void psn_voice_fx_voice_route(int mode);
void psn_voice_fx_set_gain(int pct);
int psn_voice_fx_get_gate(void);
int psn_voice_fx_get_rnnoise(void);
void psn_voice_fx_set_rnnoise(int on);
void psn_voice_fx_set_gate(int db);
void psn_voice_fx_set_preview(int on);
int  psn_voice_fx_get_preview(void);

/* Full JSON state for REST API (/api/fx/state) */
int  psn_voice_fx_state_json(char *out, size_t cap);

#endif /* PSN_VOICE_FX_H */
