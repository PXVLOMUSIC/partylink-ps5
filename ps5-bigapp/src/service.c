#ifdef PLNK_EMBEDDED
#include "psn_config.h"
#include "psn_api.h"
#include "ps5_audio.h"
#include "psn_voice_fx.h"
#include "net_log.h"
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
int plnk_private_open(void);
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
void plnk_restore_preferences(psn_config_t *);
void plnk_event(const char *,int);
static int active, status_code;
int plnk_service_error(void){return status_code;}
static atomic_int refreshing;
static void *refresh(void *unused) {
    (void)unused;
    plnk_event("renew_start",0);
    int rc=psn_api_refresh();
    plnk_event("renew_result",rc);
    atomic_store(&refreshing,0);
    return NULL;
}
int plnk_refresh_async(void){
    if(atomic_exchange(&refreshing,1)) return 0;
    pthread_t tid;
    pthread_attr_t attr;
    int rc=pthread_attr_init(&attr);
    if(!rc){
        rc=pthread_attr_setstacksize(&attr,1024u*1024u);
        if(!rc)rc=pthread_create(&tid,&attr,refresh,NULL);
        pthread_attr_destroy(&attr);
    }
    if(!rc)pthread_detach(tid);
    else atomic_store(&refreshing,0);
    return rc;
}
int plnk_internal_active(void) { return active; }
void net_log_printf(const char *fmt,...) { (void)fmt; }
int plnk_internal_open(int seconds) {
    // The UI owns this state. Initialize once, after the first frame and user selection.
    static int initialized;
    if (!initialized) {
        psn_config_t cfg={0};
        if(psn_config_load(&cfg)) {status_code=-1;return -1;}
        plnk_restore_preferences(&cfg);
        plnk_event("renewable",!!cfg.refresh_token[0]);
        psn_api_init(&cfg);
        extern void psn_api_leave_active_on_exit(void);

        psn_api_start_monitor();
        ps5_audio_set_volume(cfg.volume_pct);
        ps5_audio_set_muted(cfg.muted);
        ps5_audio_set_deafened(cfg.deafened);
        // Voice/connect opens the bridge when the user enters a party.
        // A saved setting must not start capturing on application launch.
        ps5_audio_set_mode(0);
        psn_voice_fx_init();
        psn_voice_fx_set_gain(cfg.mic_gain_pct);
        atexit(psn_voice_fx_shutdown);
        atexit(psn_api_leave_active_on_exit);
        memset(&cfg,0,sizeof(cfg));
        initialized=1;
    }
    int fd=plnk_private_open();
    if(fd<0){status_code=errno?errno:-2;return -1;}
    struct timeval limit={seconds,0};
    if(setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&limit,sizeof(limit)) ||
       setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&limit,sizeof(limit))) {
        status_code=errno?errno:-3;close(fd); return -1;
    }
    if(!active)plnk_event("service_ready",0);
    status_code=0;active=1;
    return fd;
}
#endif
#ifdef PLNK_EMBEDDED
#include <stdio.h>
FILE *plnk_opus_stderr;
int plnk_opus_log(FILE *unused,const char *format,...) { (void)unused;(void)format;return 0; }
#endif
#ifdef PLNK_EMBEDDED
void *plnk_lib_memset(void *dst, int c, size_t n) {return memset(dst,c,n);}
#endif
