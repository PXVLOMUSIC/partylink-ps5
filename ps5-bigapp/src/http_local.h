#ifndef PLNK_HTTP_LOCAL_H
#define PLNK_HTTP_LOCAL_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// One in-flight local download. 0=pending, 1=caller owns buffer, negative=failed.
void plnk_cancel_media(void);
void plnk_media_free(void *ptr);
enum { PLNK_MEDIA_TIMEOUT=-2, PLNK_MEDIA_TOO_LARGE=-3, PLNK_MEDIA_HTTP_BASE=-1000 };
int plnk_media_step(const char *path,size_t limit,unsigned char **result,size_t *bytes);
int plnk_media_diag(char *out,size_t cap);
int plnk_http_get(const char *path, char *out, size_t cap);
int plnk_http_get_bin(const char *path, unsigned char *out, size_t cap, size_t *out_len);
int plnk_http_post(const char *path, const char *json_body, char *out, size_t cap);
int plnk_daemon_active(void);

#ifdef __cplusplus
}
#endif

#endif
