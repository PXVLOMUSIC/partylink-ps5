#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>
int video_begin(void);void video_end(void);
int video_feed(const uint8_t*,int,uint32_t*);
static uint32_t canvas[1920*1080];
int movie_begin(const uint8_t *,int);
int movie_tick(uint32_t *,int64_t);
int main(){
    FILE *mp4=fopen("build/test.mp4","rb");assert(mp4);
    fseek(mp4,0,SEEK_END);int size=ftell(mp4);rewind(mp4);
    uint8_t *input=malloc(size);
    assert(input && fread(input,1,size,mp4)==(size_t)size);fclose(mp4);
    assert(movie_begin(input,6)<0);
    assert(movie_begin(input,size/2)<0);
    for(int pass=0;pass<2;++pass) {
        assert(movie_begin(input,size)==0);
        int frames=0,status=0;
        for(int ms=0;ms<2200;ms+=10) {
            status=movie_tick(canvas,ms);
            assert(status>=0);if(status==2) break;
            frames+=status;
            if(ms==500) assert(frames==16);
        }
        assert(frames==60 && status==2);video_end();
        printf("MP4: %d frames, drain and replay OK\n",frames);
    }
    free(input);
    for(int pass=0;pass<3;pass++){
        FILE *f=fopen("build/test.h264","rb");assert(f);
        assert(!video_begin());int shown=0;uint8_t data[65536];int n;
        while((n=fread(data,1,pass==0?1237:pass==1?65536:1+rand()%32768,f))>0){
            int ok=video_feed(data,n,canvas);assert(ok>=0);
            shown+=ok;
        }
        printf("pass %d: %d updates, pixel %x\n",pass,shown,canvas[10000]);
        assert(shown>10 && canvas[10000]); video_end();fclose(f);
    }
}
