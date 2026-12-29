#ifndef PSN_CONFIG_H
#define PSN_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#define PSN_CONFIG_DIR  "/data/partylink"
#define PSN_CONFIG_PATH "/data/partylink/config.json"
#define PSN_DUID_HEX_LEN 122

typedef struct {
    char npsso[256];
    char duid[160];
    char refresh_token[1024];
    char account_id[32];
    char online_id[64];
    int volume_pct;
    int mic_gain_pct;
    int muted;
    int deafened;
    int audio_mode;
    int preferences_imported;
    uint16_t web_port;
} psn_config_t;

int psn_config_load(psn_config_t *out);
int psn_config_save(const psn_config_t *cfg);
void psn_config_snapshot(psn_config_t *out);
int psn_config_set_audio(int audio_mode, int volume_pct, int muted, int deafened);
int psn_config_set_mic_gain(int mic_gain_pct);
int psn_config_set_npsso(const char *npsso);
int psn_config_set_session(const char *refresh_token, const char *account_id, const char *online_id);
void psn_config_generate_duid(char out[160]);

int psn_favorites_get_json(char *out, size_t cap);
int psn_favorites_save_json(const char *json, size_t len);
int psn_peer_prefs_get_json(char *out, size_t cap);
int psn_peer_prefs_save_json(const char *json, size_t len);

#endif /* PSN_CONFIG_H */
