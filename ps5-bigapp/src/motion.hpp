#pragma once
#include <cmath>

struct Motion {
    float x=960, y=540, repeat=0;
    int direction=0;
    static float strength(float radius) {
        return radius<=16 ? 0 : radius>=127 ? 1 : (radius-16)/111;
    }
    bool move(int dx,int dy,float dt) {
        float r=std::sqrt(float(dx*dx+dy*dy)), t=strength(r);
        if (!t) return false;
        float scale=(28+280*t+1620*t*t)*dt/r;
        x+=dx*scale; y+=dy*scale;
        x=x<4?4:x>1900?1900:x;
        y=y<4?4:y>1058?1058:y;
        return true;
    }
    int scroll(int dy,float dt) {
        float t=strength(float(dy<0?-dy:dy));
        int d=t==0 ? 0 : dy>0 ? 1 : -1;
        if (d!=direction) { direction=d; repeat=0; return d; }
        if (!d) return 0;
        repeat+=dt*(1.6f+18.4f*t*t);
        if (repeat<1) return 0;
        repeat-=1; return d;
    }
};
