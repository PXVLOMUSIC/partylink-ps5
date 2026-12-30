// Host-only audio and routing tests. No console, network or real microphone.
#include <assert.h>
#include "../src/audio/psn_voice_fx.c"
static atomic_int route, frames, changed;
void ps5_audio_set_mode(int mode) { atomic_store(&route,mode); }
size_t ps5_audio_read_mic(int16_t *samples,size_t count) {
    assert(route==AUDIO_MODE_BRIDGE);
    for(size_t i=0;i<count;i++) samples[i]=(i%48<24)?3000:-3000;
    return count;
}
size_t ps5_audio_write_spk(const int16_t *samples,size_t count) {
    assert(route==AUDIO_MODE_BRIDGE);
    for(size_t i=0;i<count;i++)
        if(samples[i]!=((i%48<24)?3000:-3000)) { changed=1; break; }
    frames++;
    return count;
}
int main(void) {
    int16_t samples[4800];
    for(int db=-54;db<=-30;db+=3) {
        double threshold=32768*pow(10,db/20.0);
        for(int pass=0;pass<2;pass++) {
            gate=(gate_state_t){.gain=0.1f};
            int amplitude=(int)(threshold*(pass?1.1:0.9));
            for(int i=0;i<4800;i++) samples[i]=(int16_t)amplitude;
            for(int i=0;i<4800;i+=160) gate_mic(samples+i,160,db);
            assert(pass ? samples[4799]>amplitude*.97 : samples[4799]<=amplitude*.11);
        }
    }
    gate=(gate_state_t){.gain=0.1f};
    memset(samples,0,sizeof(samples));samples[88]=16000;
    gate_mic(samples,4800,-42);
    assert(samples[88]==1600 && !gate.hold);
    samples[0]=1234;gate_mic(samples,4800,0);assert(samples[0]==1234);
    puts("PASS all nine gate thresholds, impulse -20 dB, bypass and irregular frames");
    g_gate_db=0;
    g_fx_cur=kFactoryPresets[0];
    assert(!pthread_create(&g_preview_tid,NULL,fx_preview_thread,NULL));
    g_preview_started=1;
    psn_voice_fx_set_preview(1);
    for(int i=0;i<200 && frames<3;i++) usleep(2000);
    assert(frames>=3 && !changed);
    assert(!psn_voice_fx_apply_preset_by_name("Robot"));
    for(int i=0;i<200 && !changed;i++) usleep(2000);
    assert(changed);
    psn_voice_fx_voice_route(AUDIO_MODE_BRIDGE);
    int end=frames;
    usleep(60000);
    assert(frames==end && !psn_voice_fx_get_preview());
    psn_voice_fx_set_preview(1);
    usleep(40000);
    assert(frames==end && psn_voice_fx_get_preview());
    psn_voice_fx_set_preview(0);
    assert(route==AUDIO_MODE_BRIDGE);
    psn_voice_fx_voice_route(AUDIO_MODE_IDLE);
    assert(route==AUDIO_MODE_IDLE);
    psn_voice_fx_set_preview(1);
    for(int i=0;i<200 && frames==end;i++) usleep(2000);
    assert(frames>end);
    psn_voice_fx_set_preview(0);
    assert(route==AUDIO_MODE_IDLE);
    g_denoiser=rnnoise_create(NULL);
    assert(g_denoiser && rnnoise_get_frame_size()==480);
    g_rn_on=1;
    g_rn_reset=1;
    int16_t input[4800],out[4800];
    unsigned seed=123456;
    for(int i=0;i<4800;i++) {
        seed=1664525u*seed+1013904223u;
        input[i]=(int16_t)((seed>>20)-2048);
    }
    memcpy(samples,input,sizeof(samples));
    suppress_noise(samples,4800);
    g_rn_reset=1;
    memcpy(out,input,sizeof(out));
    for(int i=0;i<4800;i+=160) suppress_noise(out+i,160);
    assert(!memcmp(samples,out,sizeof(samples)));
    double raw=0,clean=0;
    for(int j=0;j<20;j++){
        memcpy(out,input,sizeof(out));suppress_noise(out,4800);
        for(int i=0;i<4800;i++){raw+=(double)input[i]*input[i];clean+=(double)out[i]*out[i];}
    }
    assert(clean>0 && clean<raw);
    printf("PASS RNNoise 48 kHz, chunk invariance and synthetic noise attenuation %.1f dB\n",10*log10(clean/raw));
    g_rn_on=0;
    memcpy(out,input,sizeof(out));suppress_noise(out,4800);
    assert(!memcmp(input,out,sizeof(out)));
    psn_voice_fx_shutdown();
    puts("PASS local preview DSP, handover to voice, no double reader, stop and restart");
}
