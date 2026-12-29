#ifndef PSN_API_H
#define PSN_API_H

#include "psn_config.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int logged_in;
    int has_npsso;
    int has_refresh;
    char account_id[32];
    char online_id[64];
    char duid_prefix[16];
    size_t duid_len;
    int64_t expires_in_sec;
    char last_error[192];
} psn_status_t;

void psn_api_init(const psn_config_t *cfg);
void psn_api_get_status(psn_status_t *out);

int psn_api_login_npsso(const char *npsso_opt);
int psn_api_refresh(void);

int psn_api_get_friends_json(char **out_json, size_t *out_len);
int psn_api_get_friends_cached_json(char **out_json, size_t *out_len);
int psn_api_get_friend_requests_json(char **out_json, size_t *out_len);
int psn_api_accept_friend_request(const char *account_id);
int psn_api_decline_friend_request(const char *account_id);
int psn_api_send_friend_request(const char *id_or_online_id);
int psn_api_remove_friend(const char *account_id);
int psn_api_block_user(const char *account_id);
int psn_api_get_profile_json(const char *account_id, char **out_json, size_t *out_len);
int psn_api_get_groups_json(char **out_json, size_t *out_len);
int psn_api_get_groups_cached_json(char **out_json, size_t *out_len);
int psn_api_get_messages_json(const char *group_id, const char *thread_id, char **out_json, size_t *out_len);
int psn_api_get_group_resource(const char *group_id, const char *resource_id,
                               uint8_t **out_buf, size_t *out_len,
                               char *ctype_out, size_t ctype_cap);
int psn_api_avatar(const char *id,uint8_t **data,size_t *len);
int psn_api_sticker_image(const char *url,uint8_t **data,size_t *len);
int psn_api_clip_thumb(const char *gid,const char *uid,uint8_t **data,size_t *len);
int psn_api_clip(const char *gid,const char *uid,uint8_t **data,size_t *len);
int psn_api_get_ugc_json(const char *group_id, const char *ugc_id, char **out_json, size_t *out_len);
int psn_api_get_sticker_packs_json(char **out_json, size_t *out_len);
int psn_api_send_message(const char *group_id, const char *thread_id, const char *text);
int psn_api_send_sticker(const char *group_id, const char *thread_id,
                         const char *package_id, const char *number,
                         const char *manifest_url, const char *image_url);
int psn_api_open_dm(const char *account_id, char *out_gid, size_t gcap, char *out_tid, size_t tcap);
int psn_api_get_parties_json(char **out_json, size_t *out_len);
int psn_api_get_parties_for_group_json(const char *group_id, char **out_json, size_t *out_len);
int psn_api_create_party(const char *invitee_account_id, char *out_session_id, size_t cap);
int psn_api_create_party_named(const char *invitee_account_id, const char *session_name, char *out_session_id, size_t cap);
int psn_api_create_party_group(const char *group_id, char *out_session_id, size_t cap);
int psn_api_create_party_group_named(const char *group_id, const char *group_name, char *out_session_id, size_t cap);
int psn_api_join_party(const char *session_id);
int psn_api_leave_party(const char *session_id);
void psn_api_mark_leaving(const char *session_id);
int psn_api_invite_party(const char *session_id, const char *account_id);

int psn_api_voice_connect(const char *session_id);
void psn_api_voice_disconnect(void);
void psn_api_voice_status(int *active_out, char *session_out, size_t scap);

int psn_api_share_watch(const char *session_id, const char *streamer_account_id, const char *streamer_platform);
void psn_api_share_stop(void);

int psn_api_clip_stream_start(const char *gid, const char *uid, uint64_t *out_duration_ms);
int psn_api_clip_stream_seek(uint64_t target_ms, uint64_t *out_actual_ms);
size_t psn_api_clip_stream_read(uint8_t *out, size_t max_len, uint64_t *io_cursor, int *out_flags);
void psn_api_clip_stream_stop(void);

void psn_api_start_monitor(void);
void psn_api_stop_monitor(void);

int psn_jwt_extract_account_id(const char *jwt, char *out, size_t cap);
int psn_url_encode(const char *src, char *dst, size_t cap);

#endif /* PSN_API_H */
