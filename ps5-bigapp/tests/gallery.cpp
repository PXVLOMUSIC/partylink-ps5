// Offline preview. Supply build/demo/atlas.png (4x3) and build/demo/race.png.
#define PARTY_PREVIEW
#define PLNK_EMBEDDED
#define main console_main
#include "../src/main.cpp"
#undef main
extern "C" int plnk_internal_active(void){return 1;}
extern "C" int plnk_storage_status(void){return 1;}
extern "C" int plnk_service_error(void){return 0;}
extern "C" int plnk_audio_error(int){return 0;}
#include <cassert>
extern "C" int plnk_http_get_bin(const char*,unsigned char *out,size_t cap,size_t *len) {
    auto *p=load_file_bytes("build/demo/race.png",len);
    assert(p && *len<=cap);
    std::memcpy(out,p,*len); std::free(p); return 0;
}
extern "C" void plnk_cancel_media() {}
extern "C" int plnk_media_step(const char *path,size_t cap,unsigned char **out,size_t *len){
    *out=static_cast<unsigned char*>(std::malloc(cap));
    return !plnk_http_get_bin(path,*out,cap,len)?1:-1;
}
static void save(const char *file){
    render_ui();
    auto *fp=std::fopen(file,"wb"); assert(fp);
    assert(std::fwrite(g_canvas,1,sizeof(g_canvas),fp)==sizeof(g_canvas));
    std::fclose(fp);
}
int main(){
    size_t n;
    g_font_reg_buf=load_file_bytes("assets/fonts/font_reg.ttf",&n);
    g_font_bold_buf=load_file_bytes("assets/fonts/font_bold.ttf",&n);
    g_has_reg=stbtt_InitFont(&g_font_reg,g_font_reg_buf,0);
    g_has_bold=stbtt_InitFont(&g_font_bold,g_font_bold_buf,0);
    assert(g_has_reg && g_has_bold);
    build_background();
    g_live.daemon_ok=g_live.logged_in=g_live.audio_mode=1;
    g_live.voice_state=3;g_live.audio_mode=2;g_live.out_port_type=2;
    g_live.volume_pct=126;g_live.mic_peak=12420;g_pad_ok=true;
    std::strcpy(g_live.online_id,"PXVLO");
    const char *names[]={"FoxRush","LunaByte","Kuro_7","OrbitKid","NovaPilot","Michi","ZeroSky","LoboAzul","Pulsar","Coco","Kai","Drako"};
    const char *games[]={"Gran Turismo 7","Astro Bot","Helldivers 2","En línea","No Man’s Sky","En línea"};
    auto *png=load_file_bytes("build/demo/atlas.png",&n);int w,h,ch;
    auto *im=stbi_load_from_memory(png,int(n),&w,&h,&ch,4);assert(im);
    g_friend_count=avatar_count=g_vis_friend_count=12; g_online_count=6;
    for(int i=0;i<12;++i){
        auto &f=g_friends[i]; std::strcpy(f.name,names[i]);
        std::snprintf(f.id,sizeof(f.id),"%d",i+1);
        f.online=i<6; f.fav=i<2;
        if(f.online) std::strcpy(f.game,games[i]);
        g_vis_friends[i]=f;
        auto &a=avatars[i];a.id=i+1;a.tried=a.valid=true;
        for(int s=40;s<=64;s+=24)for(int y=0;y<s;++y)for(int x=0;x<s;++x){
            int sx=i%4*w/4+x*(w/4)/s,sy=i/4*h/3+y*(h/3)/s;
            std::memcpy((s==40?a.small:a.large)+4*(y*s+x),im+4*(sy*w+sx),4);
        }
    }
    stbi_image_free(im);std::free(png);
    g_party_count=2;
    std::strcpy(current_session,"a");std::strcpy(g_parties[0].sid,"a");std::strcpy(g_parties[1].sid,"b");
    std::strcpy(g_parties[0].name,"Curva 7");std::strcpy(g_parties[1].name,"Escuadrón orbital");
    g_parties[0].count=1;std::strcpy(g_parties[0].streams[0].name,names[0]);
    const char *groups[]={"Curva 7","Escuadrón orbital","La sobremesa","Mundos abiertos","Noche de indies","Cooperativo","Los del viernes","Sala arcade","Café y partidas","Equipo rojo","Torneos"};
    const char *snips[]={"¿Otra vuelta?","En diez minutos estoy.","Mañana repetimos"};
    g_vis_group_count=g_group_count=11;
    for(int j=0;j<11;++j){
        auto &g=g_vis_groups[j]; std::strcpy(g.name,groups[j]);g.fav=j<2;
        std::snprintf(g.gid,sizeof(g.gid),"mock%d",j);
        std::strcpy(g.last_sender,names[(j*3+1)%12]);std::strcpy(g.last_text,snips[j%3]);
        std::snprintf(g.last_time,sizeof(g.last_time),"22:%02d",48-j*4);
        std::strcpy(g.members_preview,"FoxRush, LunaByte, Kuro_7 y tú");
        g_groups[j]=g;
    }
    std::strcpy(loaded_group,"mock0");
    g_msg_count=4;
    const char *msgs[]={"¿Otra vuelta?","Esa curva con la luna de fondo…","","Mira cómo ha quedado la foto de la carrera."};
    for(int j=0;j<4;++j){
        auto &m=g_msgs[j];std::strcpy(m.sender,j==0?names[1]:j==1?"PXVLO":names[0]);
        std::strcpy(m.body,msgs[j]);std::snprintf(m.time_str,sizeof(m.time_str),"22:%02d",48-j);
    }
    g_msgs[2].is_img=1;std::strcpy(g_msgs[2].res_id,"race");
    assert(load_one_pending_thumb() && g_thumbs[0].ok);
    g_peer_count=3;
    for(int i=0;i<3;++i){g_peers[i].vol_pct=100-i*15;g_peers[i].speaking=i==0;}
    int levels[]={12,25,41,20,36,49,32,20,14,24,36,44,31,16,9,5};
    for(int i=0;i<16;++i)g_live.bands[i]=levels[i];
    g_tab=0; save("build/social.bgra");
    g_profile_idx=0; save("build/perfil.bgra");g_profile_idx=-1;
    g_tab=1; save("build/chat.bgra");assert(photo_count==1);
    open_photo(2);assert(photo); save("build/foto.bgra");stbi_image_free(photo);photo=nullptr;
    g_tab=2; save("build/voz.bgra");
    g_tab=3;g_sel=g_theme; save("build/ajustes.bgra");
}
