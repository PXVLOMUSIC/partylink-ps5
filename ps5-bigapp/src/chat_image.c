#include "chat_image.h"
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>

int plnk_image_is_webp(const uint8_t *data,size_t size){
    return data && size>=12 && !memcmp(data,"RIFF",4) && !memcmp(data+8,"WEBP",4);
}
int plnk_webp_info(const uint8_t *data,size_t size,int *w,int *h){
    if(!plnk_image_is_webp(data,size) || !WebPGetInfo(data,size,w,h))return 0;
    return *w>0 && *h>0 && *w<=8192 && *h<=8192 && (size_t)*w * (size_t)*h<=12582912u;
}
uint8_t *plnk_webp_decode(const uint8_t *data,size_t size,int channels,int *w,int *h){
    if((channels!=3 && channels!=4) || !plnk_webp_info(data,size,w,h))return NULL;
    const int stride=*w*channels;
    const size_t total=(size_t)stride*(size_t)*h;
    uint8_t *result=malloc(total);
    if(!result)return NULL;
    uint8_t *decoded=channels==4?
        WebPDecodeRGBAInto(data,size,result,total,stride):
        WebPDecodeRGBInto(data,size,result,total,stride);
    if(!decoded){free(result);return NULL;}
    return result;
}
