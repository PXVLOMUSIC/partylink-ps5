#ifdef PLNK_EMBEDDED
#include "psn_config.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#ifndef PLNK_STORE
#define PLNK_STORE "/download0"
#endif
#ifndef PLNK_IMPORT_DIR
#define PLNK_IMPORT_DIR "/app0/assets"
#endif
#define RECORD PLNK_IMPORT_DIR "/PartyLink.restore"
#define LOG_FILE PLNK_STORE "/PartyLink.log"
static pthread_mutex_t io_lock=PTHREAD_MUTEX_INITIALIZER;
static int save_error,log_error,restored;
int plnk_storage_status(void){
    pthread_mutex_lock(&io_lock);
    int status=save_error?-1:log_error?-2:restored;
    pthread_mutex_unlock(&io_lock);
    return status;
}
// Only fixed event names and integer results. Never forward printf messages or response bodies.
void plnk_event(const char *event,int value){
    int original=errno;
    char line[120];
    int n=snprintf(line,sizeof(line),"%lld %s %d\n",(long long)time(NULL),event,value);
    pthread_mutex_lock(&io_lock);
    if(!strcmp(event,"session_saved") || !strcmp(event,"initial_save")) save_error=value;
    if(!strcmp(event,"preferences_restored") && !value)restored=1;
    int fd=open(LOG_FILE,O_CREAT|O_WRONLY|O_APPEND,0600);
    if(fd>=0 && lseek(fd,0,SEEK_END)>32768){
        close(fd);
        fd=open(LOG_FILE,O_CREAT|O_WRONLY|O_TRUNC,0600);
    }
    log_error=fd<0 || n<=0 || (size_t)n>=sizeof(line) || write(fd,line,n)!=n;
    if(fd>=0)close(fd);
    pthread_mutex_unlock(&io_lock);
    errno=original;
}
int plnk_export_voice_log(void) {
    static const char export_path[] = PLNK_STORE "/PartyLink-voz.txt";
    static const char temporary[] = PLNK_STORE "/PartyLink-voz.tmp";
    pthread_mutex_lock(&io_lock);
    FILE *source = fopen(LOG_FILE,"r");
    if (!source) {
        pthread_mutex_unlock(&io_lock);
        return -1;
    }
    int fd = open(temporary,O_CREAT|O_WRONLY|O_TRUNC,0644);
    int rc = fd < 0 ? -1 : 0;
    char line[120];
    while (rc == 0 && fgets(line,sizeof(line),source)) {
        long long time_value;
        int result;
        char event[48], extra;
        if (sscanf(line,"%lld %47[a-z_] %d %c",&time_value,event,&result,&extra)!=3) continue;
        if (strncmp(event,"voice_",6) && strncmp(event,"rtc_",4) &&
            strncmp(event,"mic_",4) && strncmp(event,"speaker_",8)) continue;
        int n = snprintf(line,sizeof(line),"%lld %s %d\n",time_value,event,result);
        if (n <= 0 || (size_t)n >= sizeof(line) || write(fd,line,n) != n) rc = -1;
    }
    if (ferror(source)) rc = -1;
    fclose(source);
    if (fd >= 0 && close(fd) != 0) rc = -1;
    if (rc == 0 && rename(temporary,export_path) != 0) rc = -1;
    if (rc != 0) (void)unlink(temporary);
    pthread_mutex_unlock(&io_lock);
    return rc;
}
// Format: PLP1, volume, then just three arrays of opaque identifiers.
static int identifiers(const char **ptr,const char *prefix){
    const char *s=*ptr;
    if(strncmp(s,prefix,strlen(prefix)))return 0;
    s+=strlen(prefix);
    if(*s!=']')for(;;){
        if(*s++!='"')return 0;
        size_t len=strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.~");
        if(!len || len>120 || s[len]!='"')return 0;
        s+=len+1;
        if(*s!=',')break;
        ++s;
    }
    if(*s!=']')return 0;
    *ptr=s+1;return 1;
}
static int apply_record(char *buf,psn_config_t *cfg){
    if(strncmp(buf,"PLP1\n",5))return -1;
    char *end=NULL;
    long v=strtol(buf+5,&end,10);
    if(end==buf+5 || v<0 || v>200 || *end!='\n')return -1;
    const char *json=end+1,*s=json;
    if(!identifiers(&s,"{\"friends\":[") || !identifiers(&s,",\"groups\":[") ||
       !identifiers(&s,",\"hidden_groups\":[") || strcmp(s,"}"))return -1;
    if(psn_favorites_save_json(json,strlen(json)))return -2;
    psn_config_t next=*cfg;
    next.volume_pct=(int)v;
    next.preferences_imported=1;
    if(psn_config_save(&next))return -3;
    *cfg=next;
    return 0;
}
void plnk_restore_preferences(psn_config_t *cfg){
    if(cfg->preferences_imported)return;
    FILE *f=fopen(RECORD,"rb");
    if(!f)return;
    char *buf=malloc(16385);
    if(!buf){fclose(f);return;}
    size_t n=fread(buf,1,16384,f);
    int bad=ferror(f)||n==16384||memchr(buf,0,n)!=NULL;
    fclose(f);buf[n]=0;
    int rc=bad?-1:apply_record(buf,cfg);
    free(buf);

    plnk_event("preferences_restored",rc);
}
#endif
