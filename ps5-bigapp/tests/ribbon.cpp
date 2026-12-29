#define PARTY_PREVIEW
#define main console_main
#include "../src/main.cpp"
#undef main
#include <chrono>
#include <cassert>
int main(int argc,char **){
    init_srgb_lut();
    auto *fb=(std::uint8_t*)std::calloc(1,kFrameBytes);assert(fb);
    FILE *screen=std::fopen("build/social.bgra","rb");assert(screen);
    assert(std::fread(g_canvas,1,sizeof(g_canvas),screen)==sizeof(g_canvas));std::fclose(screen);
    for(int py=ribbon::y;py<ribbon::y+ribbon::h;py++)
        for(int px=ribbon::x;px<ribbon::x+ribbon::w;px++)
            g_canvas[py*kW+px]=g_canvas[py*kW+ribbon::x];
    ribbon::render(0,true);
    auto start=std::chrono::steady_clock::now();
    for(int i=0;i<400;i++){
        ribbon::render(i*40,false);
        blit_rect_fb(fb,ribbon::x,ribbon::y,ribbon::w,ribbon::h);
        if(argc>1)for(int row=0;row<200;row++)
            std::fwrite(&g_canvas[(188+row)*kW+56],4,886,stdout);
    }
    auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    std::fprintf(stderr,"400 frames, %.3f ms/frame, %d pixels\n",elapsed/400,ribbon::w*ribbon::h);
    std::free(fb);
}
