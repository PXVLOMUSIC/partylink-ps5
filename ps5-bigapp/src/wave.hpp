// Orthogonal screen samples of a rippling surface viewed in perspective.
// Store just this panel fragment, leaving text, modal windows and photos alone.
namespace ribbon {
constexpr int x=374,y=197,w=540,h=96;
static std::uint32_t base[w*h];
static unsigned long long last;
static bool ready;
static void render(unsigned long long ms,bool capture) noexcept {
    last=ms;
    for(int row=0;row<h;row++){
        auto p=&g_canvas[(y+row)*kW+x];
        if(capture)std::memcpy(base+row*w,p,w*4);
        else std::memcpy(p,base+row*w,w*4);
    }
    const float phase=float(ms%16000)*0.000392699082f;
    const auto theme=studio::theme();
    RGB left=theme.c1,right=theme.c2,center=(g_theme==4 && !studio::custom())?hex(0xb7adffu):lerp_rgb(left,right,1,2);
    for(int layer=0;layer<=22;++layer){
        float depth=float(layer-11)/11.f;
        float z=1.f-0.108f*depth,scale=1.f/z;
        float a=depth*1.65f+2.f*phase,b=depth*2.35f-phase;
        float s=float(__builtin_sin(a)),c=float(__builtin_cos(a));
        float t=float(__builtin_sin(b)),q=float(__builtin_cos(b));
        float step=.023f*z,fine=.037f*z;
        for(int i=0;i<w;++i){
            float u=(2.f*i/(w-1)-1.f)*z;
            float edge=1.f-u*u;
            s+=step*c;c-=step*s;t+=fine*q;q-=fine*t;
            if(edge<=0)continue;
            float env=edge*edge;
            float pos=48.f+scale*(depth*10.f+env*(17.f*s+6.f*t));
            int row=int(pos);
            if(row<1||row>=h-2)continue;
            RGB color=i<w/2?lerp_rgb(left,center,i,w/2):lerp_rgb(center,right,i-w/2,w/2);
            int alpha=int((54+layer*3+(layer==22?69:0))*env);
            int frac=int((pos-row)*256);
            blend_px(x+i,y+row,color,alpha*(256-frac)/256);
            blend_px(x+i,y+row+1,color,alpha*frac/256);
        }
    }
}
}
