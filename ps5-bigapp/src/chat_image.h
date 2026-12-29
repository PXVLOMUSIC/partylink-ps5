#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int plnk_image_is_webp(const uint8_t *,size_t);
int plnk_webp_info(const uint8_t *,size_t,int *,int *);
uint8_t *plnk_webp_decode(const uint8_t *,size_t,int channels,int *,int *);
#ifdef __cplusplus
}
#endif
