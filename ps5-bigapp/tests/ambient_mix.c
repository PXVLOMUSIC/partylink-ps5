#include "../src/ambient_mix.h"
#include <assert.h>
#include <stdio.h>
int main(void){
    static const int16_t source[]={10000,-10000,10000,-10000};
    plnk_ambient mixer={.samples=source,.frames=2};
    int16_t out[2];
    for(int i=0;i<3000;i++)plnk_mix_ambient(&mixer,1200,MUSIC_LEVEL,out);
    assert(out[0]==4200 && out[1]==-1800);
    for(int i=0;i<2500;i++)plnk_mix_ambient(&mixer,1200,MUSIC_DUCKED,out);
    assert(out[0]==1950 && out[1]==450);
    for(int i=0;i<1000;i++)plnk_mix_ambient(&mixer,1200,0,out);
    assert(out[0]==1200 && out[1]==1200);
    mixer.tick=BUTTON_SAMPLES;
    int audible=0;
    for(int i=0;i<BUTTON_SAMPLES;i++){
        plnk_mix_ambient(&mixer,0,0,out);
        audible|=out[0]!=0;
        assert(out[0]==out[1] && out[0]>-1600 && out[0]<1600);
    }
    assert(audible && mixer.tick==0);
    plnk_mix_ambient(&mixer,0,0,out);
    assert(!out[0] && !out[1]);
    puts("PASS music: gain, ducking, mute, speech preserved, and bounded button tap");
}
