#ifdef PLNK_EMBEDDED
// PartyLink's own application context only. Never require audio for the social API.
#include "ps5_audio.h"
#include "ambient_mix.h"
#include "sfx_assets.h"
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <time.h>
void plnk_event(const char *,int);
extern int sceKernelLoadStartModule(const char *,size_t,const void *,unsigned,const void *,int *);
extern int sceKernelDlsym(int,const char *,void **);
extern int sceKernelUsleep(unsigned);
extern int sceUserServiceGetInitialUser(int *);
#ifdef __FreeBSD__
extern int sceAudioInInit(void);
extern int sceAudioInOpen(int,int,int,unsigned,unsigned,unsigned);
extern int sceAudioInInput(int,void *);
extern int sceAudioInGetSilentState(int);
extern int sceAudioInClose(int);
extern int sceAudioOutInit(void);
extern int sceAudioOutOpen(int,int,int,unsigned,unsigned,unsigned);
extern int sceAudioOutOutput(int,const void *);
extern int sceAudioOutClose(int);
static int output_sample(int handle,void *samples){return sceAudioOutOutput(handle,samples);}
#endif
typedef struct {
    int module, (*init)(void), (*open)(int,int,int,unsigned,unsigned,unsigned);
    int (*io)(int,void *), (*close)(int);
} Device;
static int resolve(Device *d, int mic) {
    if(d->open && d->io && d->close && d->init) return 0;
#ifdef __FreeBSD__
    int (*init)(void)=mic?sceAudioInInit:sceAudioOutInit;
    int rc=init();
    if(rc<0 && (unsigned)rc!=0x8026000eu && (unsigned)rc!=0x8026000cu)return rc;
    d->init=init;
    d->open=mic?sceAudioInOpen:sceAudioOutOpen;
    d->io=mic?sceAudioInInput:output_sample;
    d->close=mic?sceAudioInClose:sceAudioOutClose;
    return 0;
#else
    if(d->module<=0) d->module=sceKernelLoadStartModule(mic?"libSceAudioIn.sprx":"libSceAudioOut.sprx",0,NULL,0,NULL,NULL);
    if(d->module<=0) return d->module<0?d->module:-1;
#define GET(fn,a,b) do {int r=sceKernelDlsym(d->module,mic?a:b,(void **)&d->fn); if(r<0||!d->fn)return r<0?r:-1;}while(0)
    GET(init,"sceAudioInInit","sceAudioOutInit");
    GET(io,"sceAudioInInput","sceAudioOutOutput");
    GET(close,"sceAudioInClose","sceAudioOutClose");
    GET(open,"sceAudioInOpen","sceAudioOutOpen");
#undef GET
    (void)d->init();
    return 0;
#endif
}
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static ps5_audio_stats_t st={.out_handle=-1,.in_handle=-1,.out_port_type=-1,.volume_pct=100,.mic_rms_db=-96};
static int running[2],preferred=2,err[2],chime,chime_kind=1,chime_total=1,sfx_enabled=1;
static plnk_ambient music;
static int music_enabled,music_ducked;
static time_t probe_ends;
static int testing(void){return probe_ends>time(NULL);}
#define Q_CAP 16384u
#define Q_MASK (Q_CAP - 1u)
typedef struct { int16_t data[Q_CAP]; unsigned head,n; } Queue;
static Queue capture,playback;
#define MEDIA_CAP 65536u
#define MEDIA_MASK (MEDIA_CAP - 1u)
typedef struct { int16_t data[MEDIA_CAP]; unsigned head,n; } MediaQueue;
static MediaQueue media;
static int media_muted;
static unsigned media_silence_hold;
static int pb_primed, pb_last, pb_fade_in;
static void push(Queue *q,int16_t sample){
    if(q->n==Q_CAP){q->head=(q->head+1u)&Q_MASK;--q->n;}
    q->data[(q->head+q->n++)&Q_MASK]=sample;
}
static int16_t pop(Queue *q){
    if(!q->n)return 0;
    int16_t v=q->data[q->head];q->head=(q->head+1u)&Q_MASK;--q->n;return v;
}
static void mpush(int16_t sample){
    if(media.n==MEDIA_CAP){media.head=(media.head+1u)&MEDIA_MASK;--media.n;}
    media.data[(media.head+media.n++)&MEDIA_MASK]=sample;
}
static int16_t mpop(void){
    if(!media.n)return 0;
    int16_t v=media.data[media.head];media.head=(media.head+1u)&MEDIA_MASK;--media.n;return v;
}
// Closing an idle port is independent of enabling short cues on demand.
static int enabled(int mic) {
    if(mic)return ((st.mode==1||st.mode==2)&&!st.muted)||testing();
    return (!st.deafened && (st.mode==1||st.mode==2||chime)) || media.n ||
        music.tick || music.gain || (music_enabled&&music.frames);
}
static int current_output(void) {
    // Voice is for a call only. The system routes music, effects and local
    // echo through its game output, which also works with a headset.
    return st.mode==2?preferred:preferred==1?1:0;
}
static int resolve_audio_user(int out_ids[2]){
    int primary=-1;
    (void)sceUserServiceGetInitialUser(&primary);
    out_ids[0]=primary>0?primary:0xff;
    out_ids[1]=0xff;
    return (out_ids[0]==0xff)?1:2;
}
static void *stream(void *arg){
    int mic=(int)(intptr_t)arg;
    static Device devices[2];
    Device *d=&devices[mic];
    int h=-1,rate=48000,port=-1,requested=-1;
    unsigned grain=512;
    int16_t buf[1024];
    for(;;){
        pthread_mutex_lock(&lock);
        /* Audio mode only gates the microphone; app music/UI audio stays active and follows preferred output. */
        int wanted=enabled(mic),pref=current_output();
        if(!wanted||(!mic&&h>=0&&requested!=pref)){
            if(mic){st.in_handle=-1;st.in_rate=0;st.in_grain=0;st.hw_muted=0;capture.n=0;st.mic_peak=0;st.mic_rms_db=-96;}
            else {st.out_handle=-1;st.out_port_type=-1;playback.n=0;}
            pthread_mutex_unlock(&lock);
            if(h>=0)d->close(h);
            h=-1;
            if(!wanted){sceKernelUsleep(50000);continue;}
            continue;
        }
        pthread_mutex_unlock(&lock);
        if(h<0){
            int uids[2]={0xff,0xff},n_uid=0,r=resolve(d,mic);
            if(!r) n_uid=resolve_audio_user(uids);
            if(!r){
                if(mic){
                    const struct { int rate; unsigned grain; int port; } profs[4]={
                        {48000,512,0},{48000,768,0},{16000,256,0},{48000,512,1}
                    };
                    for(int ui=0;ui<n_uid && h<0;++ui){
                        for(int pi=0;pi<4 && h<0;++pi){
                            rate=profs[pi].rate;
                            grain=profs[pi].grain;
                            h=d->open(uids[ui],profs[pi].port,0,grain,rate,0);
                        }
                    }
                }else{
                    requested=pref;
                    const int ports[]={pref,pref==0?1:0,1};
                    const int count=pref==2?3:2;
                    for(int i=0;i<count && h<0;++i){
                        port=ports[i];
                        // MAIN and BGM use the console's selected output.
                        if(port!=2)h=d->open(0xff,port,0,512,48000,1);
                        if(h<0 && (port==2 || uids[0]!=0xff))
                            h=d->open(uids[0],port,0,512,48000,1);
                    }
                }
            }
            pthread_mutex_lock(&lock);
            int prior=err[mic],result=r?r:(h<0?h:0);
            err[mic]=result;
            if(mic){st.in_handle=h;st.in_rate=h>=0?rate:0;st.in_grain=h>=0?grain:0;}
            else {st.out_handle=h;st.out_port_type=h>=0?port:-1;if(h<0){chime=0;music.tick=0;}}
            pthread_mutex_unlock(&lock);
            if(result!=prior || h>=0)plnk_event(mic?"mic_open":"speaker_open",result);
            if(h<0){sceKernelUsleep(1500000);continue;}
            continue;
        }
        if(!mic){
            pthread_mutex_lock(&lock);
            if(media.n > 0) media_silence_hold = 24000u; /* keep BGM silent for 0.5s after last media PCM */
            else if(media_silence_hold > 512u) media_silence_hold -= 512u;
            else media_silence_hold = 0;
            const int target=(music_enabled && media_silence_hold == 0)?(music_ducked?MUSIC_DUCKED:MUSIC_LEVEL):0;
            if(!pb_primed && playback.n >= 2400u) {
                pb_primed = 1;
                pb_fade_in = 32;
            }
            for(int i=0;i<512;i++){
                int v=0;
                if(pb_primed) {
                    if(playback.n > 0) {
                        v = pop(&playback);
                        if(pb_fade_in > 0) {
                            v = (v * (33 - pb_fade_in)) / 32;
                            pb_fade_in--;
                        }
                        pb_last = v;
                    } else {
                        pb_primed = 0;
                        pb_last = (pb_last * 7) / 8;
                        v = pb_last;
                    }
                } else if(pb_last != 0) {
                    pb_last = (pb_last * 7) / 8;
                    v = pb_last;
                }
                if(chime>0){
                    /* Layered studio-mastered 24kHz PCM chimes upsampled 2x linearly to 48kHz */
                    int kidx = (chime_kind >= 1 && chime_kind <= 4) ? (chime_kind - 1) : 0;
                    const int16_t *src = kSfxData[kidx];
                    int slen = kSfxLen24k[kidx];
                    int pos48 = chime_total - chime;
                    int p24 = pos48 >> 1;
                    if (p24 >= 0 && p24 < slen) {
                        int s0 = src[p24];
                        int s1 = (p24 + 1 < slen) ? src[p24 + 1] : 0;
                        int samp = (pos48 & 1) ? ((s0 + s1) >> 1) : s0;
                        v += samp;
                    }
                    --chime;
                }
                if(st.deafened)v=0;
                v=(v+mpop())*st.volume_pct/100;
                plnk_mix_ambient(&music,v,target,buf+2*i);
            }
            pthread_mutex_unlock(&lock);
        }
        int rc=d->io(h,buf);
        int silent=0;
#ifdef __FreeBSD__
        if(mic && rc>=0){
            /* Treat GetSilentState as advisory only; negative return must NOT kill capture. */
            int s=sceAudioInGetSilentState(h);
            silent=(s>0)?s:0;
        }
#endif
        pthread_mutex_lock(&lock);
        if(rc<0){
            err[mic]=rc;
            if(mic){st.in_handle=-1;st.in_rate=0;capture.n=0;}else{st.out_handle=-1;st.out_port_type=-1;playback.n=0;}
            pthread_mutex_unlock(&lock);plnk_event(mic?"mic_io":"speaker_io",rc);d->close(h);h=-1;sceKernelUsleep(500000);continue;
        }
        if(mic&&enabled(1)){
            int peak=0,n=(int)grain;
            st.hw_muted=!!(silent&5);
            if(st.hw_muted)capture.n=0;
            const int send_voice=(st.mode==2) && !st.muted && !st.hw_muted;
            const int echo_voice=(st.mode==1) && !st.muted && !st.hw_muted;
            double power=0;
            for(int i=0;i<n;++i){
                int value=st.hw_muted?0:buf[i],a=value<0?-value:value;
                if(a>peak)peak=a;
                power+=(double)value*value;
                if(send_voice)for(int j=0;j<(rate==48000?1:3);++j)push(&capture,value);
                if(echo_voice)for(int j=0;j<(rate==48000?1:3);++j)push(&playback,value);
            }
            st.mic_peak=peak;st.mic_rms_db=power?10*log10(power/n/1073741824.0):-96;st.in_frames++;
        }else if(!mic)st.out_frames++;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}
static void start_locked(void){
    for(int i=0;i<2;i++)if(enabled(i)&&!running[i]){
        pthread_t tid;
        int rc=pthread_create(&tid,NULL,stream,(void*)(intptr_t)i);
        if(!rc){pthread_detach(tid);running[i]=1;}else err[i]=rc;
    }
}
void plnk_audio_probe_mic(void){
    pthread_mutex_lock(&lock);
    probe_ends=time(NULL)+8;
    start_locked();
    pthread_mutex_unlock(&lock);
}
void plnk_audio_music_asset(const int16_t *samples,size_t frames){
    pthread_mutex_lock(&lock);
    music.samples=samples;
    music.frames=frames;
    music.cursor=music.half=0;
    start_locked();
    pthread_mutex_unlock(&lock);
}
void plnk_audio_music_state(int enabled,int ducked){
    pthread_mutex_lock(&lock);
    music_enabled=!!enabled;
    music_ducked=!!ducked;
    start_locked();
    pthread_mutex_unlock(&lock);
}
void plnk_audio_button(void){
    pthread_mutex_lock(&lock);
    music.tick=BUTTON_SAMPLES;
    start_locked();
    pthread_mutex_unlock(&lock);
}
void ps5_audio_set_mode(int v){pthread_mutex_lock(&lock);st.mode=(v==1||v==2)?v:0;capture.n=playback.n=0;pb_primed=pb_last=pb_fade_in=0;start_locked();pthread_mutex_unlock(&lock);}
void ps5_audio_set_muted(int v){pthread_mutex_lock(&lock);st.muted=!!v;capture.n=0;start_locked();pthread_mutex_unlock(&lock);}
void ps5_audio_set_deafened(int v){pthread_mutex_lock(&lock);st.deafened=!!v;playback.n=0;pb_primed=pb_last=pb_fade_in=0;chime=0;start_locked();pthread_mutex_unlock(&lock);}
void ps5_audio_set_volume(int v){pthread_mutex_lock(&lock);st.volume_pct=v<0?0:v>200?200:v;pthread_mutex_unlock(&lock);}
void ps5_audio_set_out_port(int v){
    pthread_mutex_lock(&lock);
    preferred=(v==0||v==1||v==2)?v:2;
    pthread_mutex_unlock(&lock);
}
int plnk_audio_output_preference(void){
    pthread_mutex_lock(&lock);
    int selected=preferred;
    pthread_mutex_unlock(&lock);
    return selected;
}
void ps5_audio_set_sfx_enabled(int en){pthread_mutex_lock(&lock);sfx_enabled=!!en;if(!sfx_enabled)chime=0;pthread_mutex_unlock(&lock);}
void ps5_audio_trigger_sfx(int kind){
    pthread_mutex_lock(&lock);
    if(!st.deafened && sfx_enabled){
        chime_kind=(kind>=1 && kind<=4)?kind:1;
        chime_total=kSfxLen24k[chime_kind - 1] * 2;
        chime=chime_total;
        start_locked();
    }
    pthread_mutex_unlock(&lock);
}
void ps5_audio_trigger_chime(void){ps5_audio_trigger_sfx(1);}
size_t ps5_audio_read_mic(int16_t *out,size_t n){
    pthread_mutex_lock(&lock);
    if(st.mode!=2) n=0;
    else if(st.muted||st.hw_muted||st.in_handle<0) memset(out,0,n*sizeof(*out));
    else {
        /* Drain whatever samples are already available so 960-sample Opus frames accumulate smoothly
           instead of stalling whenever hardware grain (512) < 960. */
        size_t take=capture.n<n?capture.n:n;
        for(size_t i=0;i<take;i++) out[i]=pop(&capture);
        n=take;
    }
    pthread_mutex_unlock(&lock);
    return n;
}
size_t ps5_audio_write_spk(const int16_t *data,size_t n){
    pthread_mutex_lock(&lock);
    if(enabled(0)){
        if(playback.n > 9600u){
            unsigned drop = playback.n - 3840u;
            playback.head = (playback.head + drop) & Q_MASK;
            playback.n -= drop;
        }
        for(size_t i=0;i<n;i++)push(&playback,data[i]);
    }
    pthread_mutex_unlock(&lock);return n;
}
void plnk_audio_write_media(const int16_t *data,size_t n){
    pthread_mutex_lock(&lock);
    if(!media_muted && n){
        for(size_t i=0;i<n;i++)mpush(data[i]);
        start_locked();
    }
    pthread_mutex_unlock(&lock);
}
void plnk_audio_flush_media(void){
    pthread_mutex_lock(&lock);
    media.n=0;
    pthread_mutex_unlock(&lock);
}
void plnk_audio_mute_media(int muted){
    pthread_mutex_lock(&lock);
    media_muted=!!muted;
    media.n=0;
    pthread_mutex_unlock(&lock);
}
void ps5_audio_get_stats(ps5_audio_stats_t *o){pthread_mutex_lock(&lock);*o=st;pthread_mutex_unlock(&lock);}
void ps5_audio_get_stats_and_bands(ps5_audio_stats_t *o,uint8_t b[16],int wanted){
    ps5_audio_get_stats(o);memset(b,0,16);
    if(wanted&&o->mic_peak)for(int i=0;i<16;++i)b[i]=o->mic_peak>i*2048?100:0;
}
int plnk_audio_error(int mic){pthread_mutex_lock(&lock);int r=err[!!mic];pthread_mutex_unlock(&lock);return r;}
#endif
