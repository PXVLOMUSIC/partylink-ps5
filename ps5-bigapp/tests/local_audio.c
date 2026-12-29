#include "ps5_audio.h"
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <stdatomic.h>
#include <string.h>
int plnk_audio_error(int mic);
int plnk_audio_output_preference(void);
void plnk_audio_button(void);
void plnk_audio_probe_mic(void);
void plnk_audio_mute_media(int muted);
void plnk_audio_write_media(const int16_t *samples,size_t count);
static atomic_int fail_in=1,fail_out=1,opens,inputs,outputs,nonzero,last_out_port;
int sceKernelUsleep(unsigned n){return usleep(n>50000?50000:n);}
int sceUserServiceGetInitialUser(int *u){*u=1;return 0;}
int sceKernelLoadStartModule(const char *n,size_t s,const void *a,unsigned b,const void *c,int *r){return strstr(n,"AudioIn")?1:2;}
static int init(void){return 0;}
static int open_in(int u,int type,int index,unsigned n,unsigned rate,unsigned param){
    ++opens;
    if(fail_in||rate==48000)return -42;
    assert(rate==16000&&n==256);return 55;
}
static int open_out(int u,int type,int index,unsigned n,unsigned rate,unsigned param){
    assert(n==512 && rate==48000 && param==1);
    if(fail_out||type==2)return -43;
    last_out_port=type;return 56;
}
static int io(int h,void *b){
    usleep(3000);
    int16_t *p=b;
    if(h==55){++inputs;for(int i=0;i<256;i++)p[i]=765;}
    else{assert(h==56);++outputs;for(int i=0;i<1024;i++)if(p[i])nonzero=1;}
    return 0;
}
static int stop(int h){return 0;}
int sceKernelDlsym(int m,const char *sym,void **o){
    if(strstr(sym,"Init"))*o=init;
    else if(strstr(sym,"Open"))*o=m==1?open_in:open_out;
    else if(strstr(sym,"Close"))*o=stop;
    else *o=io;
    return 0;
}
#define WAIT(c) do{int count=0;while(!(c)&&count++<200)usleep(5000);assert(c);}while(0)
int main(void){
    int16_t data[960];
    ps5_audio_set_volume(100);
    ps5_audio_set_muted(1);
    ps5_audio_set_mode(2);
    WAIT(plnk_audio_error(0)==-43);
    assert(!opens);
    ps5_audio_set_muted(0);
    WAIT(plnk_audio_error(1)==-42);
    fail_out=0;WAIT(outputs>2);assert(!inputs);
    fail_in=0;WAIT(inputs>3);
    WAIT(!plnk_audio_error(1)&&!plnk_audio_error(0));
    usleep(30000);
    assert(ps5_audio_read_mic(data,960)==960);
    for(int i=0;i<960;i++)assert(data[i]==765);
    assert(ps5_audio_write_spk(data,960)==960);
    WAIT(nonzero);
    ps5_audio_set_muted(1);
    assert(ps5_audio_read_mic(data,960)==960);
    for(int i=0;i<960;i++)assert(!data[i]);
    ps5_audio_set_mode(0);
    usleep(60000);
    ps5_audio_stats_t st;ps5_audio_get_stats(&st);
    assert(st.in_handle<0&&st.out_handle<0);
    ps5_audio_set_out_port(1);
    assert(plnk_audio_output_preference()==1);
    int before=outputs;
    plnk_audio_button();
    WAIT(outputs>before);
    assert(last_out_port==1);
    ps5_audio_set_out_port(2);
    usleep(60000);
    before=outputs;
    plnk_audio_button();
    WAIT(outputs>before);
    assert(last_out_port==0);
    puts("PASS idle UI tap never opens the voice output port");
    usleep(60000);
    nonzero=0;
    for(int i=0;i<960;i++)data[i]=765;
    ps5_audio_set_deafened(1);
    plnk_audio_mute_media(1);
    plnk_audio_write_media(data,960);
    usleep(60000);
    assert(!nonzero);
    plnk_audio_mute_media(0);
    plnk_audio_write_media(data,960);
    WAIT(nonzero);
    ps5_audio_get_stats(&st);
    assert(st.deafened);
    puts("PASS media playback and mute are independent of group audio");
    plnk_audio_probe_mic();
    WAIT((ps5_audio_get_stats(&st), st.in_handle>=0));
    assert(ps5_audio_read_mic(data,960)==0);
    puts("PASS mic probe during idle does not supply voice packets");
    puts("AUDIO OK: absent devices, independent recovery, 16k fallback, stereo playback, mute, close");
}

void plnk_event(const char *event,int rc){(void)event;(void)rc;}
