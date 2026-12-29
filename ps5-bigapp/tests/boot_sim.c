// Host display, pad, time and daemon for the actual target-compiled main() object.
#include <assert.h>
#include <errno.h>
#include "../build/standalone/include/ps5_audio.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
static int refreshes,friends,short_fd=-1;
static int frames,files,tick,requested,hidden,last_buffer=-1;
static uint32_t *screens;
static uint64_t sums[4];
static int mode(void){return getenv("NO_SERVICE")!=NULL;}
int __wrap_open(const char *p,int flags,...) {
    if(!strcmp(p,"/dev/urandom")){errno=ENOENT;return -1;}
    if(!strncmp(p,"/download0/partylink/",21)){
        assert(getenv("RESTORE"));
        FILE *temp=tmpfile();assert(temp);
        int fd=dup(fileno(temp));fclose(temp);return fd;
    }
    if(!strcmp(p,"/download0/PartyLink.log"))return openat(AT_FDCWD,"/dev/null",O_WRONLY);
    assert(!strncmp(p,"/app0/",6) && !flags);
    const char *path=p+6;
    assert(hidden && frames>=1);
    if(getenv("NO_ART") && (strstr(path,"banner.jpg") || strstr(path,"icon0.png"))) return -1;
    if(strstr(path,"avatars.dat")) {
        assert(frames>0);
        if(getenv("NO_CACHE")) return -1;
        if(!getenv("STAGED_APP")) path="build/avatars.dat";
    }
    int fd=openat(AT_FDCWD,path,O_RDONLY);assert(fd>=0);files++;
    short_fd=(getenv("SHORT_FONT") && strstr(path,"font_reg.ttf")) ? fd : -1;
    return fd;
}
int __wrap_gettimeofday(struct timeval *tv,void *zone){
    (void)zone; tv->tv_sec=1000+tick/10; tv->tv_usec=tick%10*100000;return 0;
}
int sceKernelUsleep(unsigned t){(void)t;return 0;}
int sceKernelSendNotificationRequest(unsigned d,void *req,size_t sz,int b){
    fprintf(stderr,"Boot error %s\n",(char*)req+45);exit(1);
}
int sceSystemServiceGetStatus(void *data){memset(data,0,136);return 0;}
int sceSystemServiceHideSplashScreen(void){assert(frames==1 && !hidden && !files);hidden=1;return 0;}
size_t sceKernelGetDirectMemorySize(void){return 256u<<20;}
int sceKernelAllocateDirectMemory(int64_t a,int64_t b,size_t n,size_t al,int type,int64_t *p){*p=0;return 0;}
int sceKernelMapDirectMemory(void **p,size_t n,int prot,int flags,int64_t addr,size_t al){
    assert(n==32u<<20);screens=aligned_alloc(al,n);*p=screens;return screens?0:-1;
}
int sceVideoOutOpen(int a,int b,int c,void *d){return 1;}
int sceVideoOutSetFlipRate(int a,int b){return 0;}
void sceVideoOutSetBufferAttribute2(void *a,uint64_t b,unsigned c,unsigned w,unsigned h,uint64_t d,unsigned e,uint64_t f){
     assert(w==1920 && h==1080);
}
int sceVideoOutRegisterBuffers2(int a,int b,int base,void *c,int n,void *e,int f,void *g){assert(n==2);return 0;}
int sceVideoOutWaitVblank(int a){return 0;}
int sceVideoOutSubmitFlip(int a,int i,unsigned m,int64_t arg){
    assert(i==0||i==1);assert(i!=last_buffer);last_buffer=i;uint32_t *fb=screens+i*(1<<22);
    assert((fb[0]>>24)==255);++frames;
    if(tick>=20 && tick<=26 && tick%2==0){
        uint64_t sum=0;for(int j=0;j<(1<<20);j+=11)sum=sum*31+fb[j];
        sums[(tick-20)/2]=sum;
    }
    return 0;
}
int sceUserServiceInitialize(void *p){return 0;}
int sceUserServiceGetInitialUser(int *u){*u=1;return 0;}
int scePadInit(void){return 0;}
int scePadOpen(int a,int b,int c,void *d){return 1;}
int scePadRead(int p,unsigned char *s,int n){
    ++tick;
    if(tick>(getenv("SWITCH_USER")?65:36)) {
        if (getenv("EXPIRED")) {
            assert(refreshes==1);
            assert(getenv("DENIED") ? !friends : friends>0);
            printf("session recovery %s: ",getenv("DENIED")?"denied":"ok");
        }
        if(getenv("SWITCH_USER")) { assert(friends>=2);printf("account switch OK "); }
        assert(files>=5-!!getenv("NO_CACHE")-2*!!getenv("NO_ART") && frames>=7);
        for(int i=0;i<4;i++){assert(sums[i]);for(int j=0;j<i;j++)assert(sums[i]!=sums[j]);}
#ifdef ENTRY_EMBEDDED
        extern void host_check_pairs(void);host_check_pairs();
        assert(!requested);
#else
        assert(requested);
#endif
        printf("PASS mode=%s files=%d flips=%d tabs=4\n",mode()?"offline":"online",files,frames);
        free(screens);exit(0);
    }
    memset(s,0,120);memset(s+4,128,4);
    if(tick>=20&&tick<=26&&tick%2==0) s[1]=8;
    return 1;
}
int plnk_http_get(const char *path,char *out,size_t cap){
    ++requested;
    if(mode()) return -1;
    if(getenv("SWITCH_USER") && tick>28 && strstr(path,"/live")) {
        snprintf(out,cap,"{\"psn\":{\"logged_in\":1,\"online_id\":\"Other\"}}");return 0;
    }
    if(strstr(path,"friends")) ++friends;
    if(getenv("EXPIRED") && (!refreshes || getenv("DENIED"))) {
        if(strstr(path,"parties")) { ++refreshes; if(getenv("DENIED")) return -1; }
        if(strstr(path,"/live")) {
            snprintf(out,cap,"{\"psn\":{\"logged_in\":0,\"has_refresh\":1}}");
            return 0;
        }
    }
    const char *v=strstr(path,"/live")?"{\"psn\":{\"logged_in\":1,\"online_id\":\"Demo\"}}":
    strstr(path,"friends")?"{\"friends\":[]}":strstr(path,"groups")?"{\"groups\":[]}":
    strstr(path,"parties")?"{\"v2PartySessions\":[]}":"{}";
    snprintf(out,cap,"%s",v);return 0;
}
int plnk_http_get_bin(const char *p,unsigned char *o,size_t n,size_t *l){abort();}
int plnk_http_post(const char *p,const char *b,char *r,size_t n){abort();}

void plnk_cancel_media(void) {}
int plnk_media_diag(char *out,size_t cap){if(cap)out[0]=0;return 0;}
int plnk_media_step(const char *p,size_t n,unsigned char **d,size_t *l) {abort();}
#ifndef ENTRY_EMBEDDED
int plnk_internal_active(void){return 0;}
void plnk_audio_music_asset(const short *a,size_t n){(void)a;(void)n;}
void plnk_audio_music_state(int a,int b){(void)a;(void)b;}
void plnk_audio_button(void){}
void plnk_audio_probe_mic(void){}
void ps5_audio_trigger_chime(void){}
void ps5_audio_set_out_port(int port){(void)port;}
void ps5_audio_set_mode(int mode){(void)mode;}
void plnk_audio_mute_media(int muted){(void)muted;}
int plnk_audio_output_preference(void){return 0;}
int psn_webrtc_sctp_state(void){return 0;}
const char *psn_webrtc_last_offer_sdp(void){return "";}
void plnk_audio_write_media(const int16_t *samples,size_t count){(void)samples;(void)count;}
void ps5_audio_get_stats(ps5_audio_stats_t *out){memset(out,0,sizeof(*out));}
void plnk_mobile_tick(int linked,unsigned long long now){(void)linked;(void)now;}
int plnk_mobile_status(void){return -1;}
int plnk_mobile_is_secure(void){return 0;}
unsigned plnk_mobile_revision(void){return 0;}
void plnk_mobile_fingerprint(char *out,size_t cap){if(cap)out[0]=0;}
void plnk_mobile_qr_url(char *out,size_t cap){if(cap)out[0]=0;}
const char *plnk_mobile_stage(void){return "socket";}
void plnk_mobile_url(char *out,size_t cap){if(cap)out[0]=0;}
int plnk_refresh_async(void){abort();}
int plnk_audio_error(int mic){return 0;}
int plnk_service_error(void){return 0;}
int plnk_storage_status(void){return 0;}
int plnk_export_voice_log(void){return 0;}
#endif
