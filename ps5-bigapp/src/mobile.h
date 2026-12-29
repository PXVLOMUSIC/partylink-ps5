#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void plnk_mobile_tick(int linked, unsigned long long now_ms);
int plnk_mobile_status(void);
const char *plnk_mobile_stage(void);
void plnk_mobile_url(char *out, size_t size);
void plnk_mobile_qr_url(char *out,size_t size);
int plnk_mobile_is_secure(void);
unsigned plnk_mobile_revision(void);
void plnk_mobile_fingerprint(char *out,size_t cap);
#ifdef __cplusplus
}
#endif
