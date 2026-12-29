#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

enum { MUSIC_LEVEL=300, MUSIC_DUCKED=75, MUSIC_RAMP=1, BUTTON_SAMPLES=960 };
typedef struct {
    const int16_t *samples;
    size_t frames, cursor;
    unsigned half, ramp_phase;
    int gain, tick;
} plnk_ambient;

static inline int16_t plnk_clamp_sample(int value) {
    return (int16_t)(value>32767?32767:value< -32768?-32768:value);
}
static inline void plnk_mix_ambient(plnk_ambient *m,int voice,int target,int16_t out[2]) {
    if((m->ramp_phase++&7u)==0){
        if(m->gain<target)m->gain+=MUSIC_RAMP;
        else if(m->gain>target)m->gain-=MUSIC_RAMP;
    }
    int tick=0;
    if(m->tick>0){
        /* Silky 20ms dual-sine PS5-style UI tap (no harsh square wave) */
        float t=(float)(BUTTON_SAMPLES-m->tick)*(1.0f/48000.0f);
        float att=(t<0.002f)?(t/0.002f):1.0f;
        float env=att*expf(-t*220.0f);
        float s=sinf(2.0f*3.14159265f*920.0f*t)*0.72f + sinf(2.0f*3.14159265f*1840.0f*t)*0.28f;
        tick=(int)(s*env*2200.0f);
        --m->tick;
    }
    int left=0,right=0;
    if(m->frames && m->gain){
        size_t next=(m->cursor+1)%m->frames;
        left=m->samples[2*m->cursor];
        right=m->samples[2*m->cursor+1];
        if(m->half){
            left=(left+m->samples[2*next])/2;
            right=(right+m->samples[2*next+1])/2;
            m->cursor=next;
        }
        m->half^=1;
    }
    out[0]=plnk_clamp_sample(voice+tick+left*m->gain/1000);
    out[1]=plnk_clamp_sample(voice+tick+right*m->gain/1000);
}
