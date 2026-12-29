#define main console_main
#include "../src/main.cpp"
#undef main
#include <cassert>

static const char *identity=nullptr;
static bool fail_join=false;
static const char *party_discovery=nullptr;
static int discovery_requests=0;
static int joins=0,connects=0;
extern "C" int plnk_http_get(const char *path,char *out,size_t cap) {
    if(identity && std::strstr(path,"/live")) {
        std::snprintf(out,cap,"{\"psn\":{\"logged_in\":1,\"online_id\":\"%s\"}}",identity);return 0;
    }
    if(party_discovery && std::strstr(path,"/api/psn/parties?groupId=")) {
        assert(std::strstr(path,"groupId=target-chat"));
        ++discovery_requests;
        std::snprintf(out,cap,"%s",party_discovery);
        return 0;
    }
    if(std::strstr(path,"messages")) return -1;
    std::snprintf(out,cap,"{\"voice\":{\"state\":3}}");return 0;
}
extern "C" int plnk_http_post(const char *path,const char *body,char *out,size_t cap) {
    if(std::strstr(path,"join")) { ++joins;if(fail_join) return -1; }
    if(std::strstr(path,"voice/connect")) { assert(std::strstr(body,"group-two"));++connects; }
    if(std::strstr(path,"share/start")) assert(std::strstr(body,"player-two"));
    std::snprintf(out,cap,"{\"ok\":true}");return 0;
}
extern "C" int plnk_http_get_bin(const char*,unsigned char*,size_t,size_t*) {return -1;}
static int mock_stage=0;
extern "C" void plnk_cancel_media() {}
extern "C" int plnk_media_diag(char *out,size_t cap) {if(cap)out[0]=0;return 0;}
extern "C" int plnk_media_step(const char *path,size_t cap,unsigned char **out,size_t *len) {
    if(!mock_stage++) return 0;
    *out=load_file_bytes(std::strstr(path,"resourceId=webp")?"build/test.webp":"sce_sys/icon0.png",len);
    assert(*out && *len<=cap && std::strstr(path,"/api/psn/"));return 1;
}
int main() {
    g_group_count=2;
    std::strcpy(g_groups[0].gid,"unrelated-chat");std::strcpy(g_groups[0].name,"Same label");
    std::strcpy(g_groups[1].gid,"target-chat");std::strcpy(g_groups[1].name,"Same label");
    rebuild_vis_groups();g_cur_chat=1;
    party_discovery="{\"v2PartySessions\":[{\"sessionId\":\"group-two\",\"linkedGroupId\":\"target-chat\",\"sessionName\":\"Same label\"}]}";
    join_or_find_chat_party();
    assert(discovery_requests==1 && g_party_count==1 && find_active_party_for(g_groups[0])<0);
    assert(find_active_party_for(g_vis_groups[g_cur_chat])==0 && !joins);
    assert(std::strstr(g_toast_msg,"Llamada disponible"));
    puts("PASS targeted chat discovery shows a joinable party without joining another chat with the same name");
    party_discovery=nullptr;g_group_count=g_vis_group_count=g_party_count=g_cur_chat=0;
    char escaped[48];
    assert(escape_chat_text("comillas \"texto\" y \\",escaped,sizeof(escaped)));
    assert(std::strstr(escaped,"\\\"texto\\\""));
    assert(!escape_chat_text("falso\nmensaje",escaped,sizeof(escaped)));
    FriendItem test_friend{};std::strcpy(test_friend.id,"999");test_friend.has_avatar=true;
    assert(!refresh_portrait(test_friend));
    assert(refresh_portrait(test_friend));assert(draw_avatar("999",0,0,64));
    assert(!refresh_portrait(test_friend));
    avatar_count=0;
    g_vis_friend_count=2;g_vis_friends[0]=g_vis_friends[1]=test_friend;
    std::strcpy(g_vis_friends[1].id,"1000");
    mock_stage=0;assert(!visible_avatars() && active_media[0]);
    assert(visible_avatars() && !active_media[0]);
    std::strcpy(g_vis_friends[1].id,"1001");
    mock_stage=0;assert(!visible_avatars() && active_media[0]);
    g_vis_friend_count=0;
    assert(!visible_avatars() && !active_media[0]);
    avatar_count=0;

    std::strcpy(loaded_group,"demo");g_vis_group_count=g_msg_count=1;
    std::strcpy(g_vis_groups[0].gid,"demo");
    g_msgs[0].is_img=1;std::strcpy(g_msgs[0].res_id,"picture");
    mock_stage=0;assert(!load_one_pending_thumb());assert(load_one_pending_thumb());
    assert(find_thumb("picture")->ok);open_attachment(0);assert(photo);
    free_photo();
    std::free(g_thumbs[0].compressed);std::free(g_thumbs[0].rgba);g_thumbs[0]={};
    std::strcpy(g_msgs[0].res_id,"webp");
    mock_stage=0;assert(!load_one_pending_thumb());assert(load_one_pending_thumb());
    assert(find_thumb("webp")->ok);open_attachment(0);
    assert(photo && photo_w==13 && photo_h==11);
    free_photo();
    auto *webp=find_thumb("webp");
    std::free(webp->compressed);std::free(webp->rgba);*webp={};
    std::puts("PASS WebP chat thumbnail and full-size viewer");
    g_msgs[0].is_img=0;g_msgs[0].video=true;std::strcpy(g_msgs[0].res_id,"clip");
    open_attachment(0);assert(!std::strcmp(movie_path,"/api/psn/clip/demo/clip"));
    close_movie(nullptr);assert(!movie_path[0]);
    g_msgs[0]={};g_msg_count=g_vis_group_count=0;loaded_group[0]=0;
    g_vis_groups[0]={};g_thumb_next=0;
    identity="Alice";fetch_live();assert(g_live.logged_in);
    g_vis_group_count=g_msg_count=g_peer_count=1;
    g_osk_mode=1;std::strcpy(g_osk_buf,"draft");
    std::strcpy(loaded_group,"previous");
    std::strcpy(current_session,"previous");
    std::strcpy(active_media,"/api/psn/media?groupId=previous");
    g_thumbs[0].used=true;g_thumbs[0].compressed=(std::uint8_t*)std::malloc(64);
    fetch_live();assert(g_osk_mode && g_msg_count && g_thumbs[0].used);
    identity="Bob";fetch_live();
    assert(!g_osk_mode && !*g_osk_buf && !g_msg_count && !g_vis_group_count && !g_peer_count);
    assert(reload_session && !*loaded_group && !*current_session && !*active_media && !g_thumbs[0].compressed);
    identity=nullptr;g_live=LiveState{};reload_session=false;
    std::puts("ACCOUNT SWITCH, AVATAR QUEUE AND CANCELLATION OK");

    MsgItem sample[4]{};
    const char *chat=R"({"messages" : [
        {"sender":{"onlineId":"Test"},"body":"hola } [ mundo","messageUid":"1"},
        {"messageUid":"2","messageDetail":{"imageMessageDetail" : {"resourceId":"foto"}}},
        {"videoMessageDetail":{"ugcId":"clip"},"messageUid":"3"},
        {"imageMessageDetail":{},"other":{"resourceId":"wrong"}}
    ]})";
    assert(parse_messages_buf(chat,sample,4)==3);
    assert(!std::strcmp(sample[0].body,"hola } [ mundo") && !sample[0].is_img);
    assert(sample[1].is_img && !std::strcmp(sample[1].res_id,"foto"));
    assert(sample[2].video && !sample[2].is_img && !std::strcmp(sample[2].res_id,"clip"));
    assert(parse_messages_buf(chat,sample,1)==1);
    assert(parse_messages_buf("{\"messages\":[{\"body\":\"cut",sample,4)==0);
    assert(parse_messages_buf("{\"messages\":[]}",sample,4)==0);

    char sessions[]=R"({"v2PartySessions":[{"sessionId":"group-one","sessionName":"A","members":[{"accountId":"player-one","isOnShareScreen":false}]},{"sessionId":"group-two","members":[{"onlineId":"Player 2","accountId":"player-two","platform":"PS5","isOnShareScreen":true}],"sessionName":"B"}]})";
    parse_parties(sessions);
    assert(g_party_count==2 && !g_parties[0].count && g_parties[1].count==1);
    fail_join=true;enter_voice("group-one",true);
    assert(joins==1 && connects==0 && !*current_session);
    fail_join=false;enter_voice("group-two",true);
    assert(joins==2 && connects==1 && !std::strcmp(current_session,"group-two"));
    enter_voice("group-one",true);
    assert(joins==2 && connects==1 && !std::strcmp(selected_stream()->account,"player-two"));
    watch_video();assert(watching);assert(pump_video()==-1);stop_video("Done");assert(!watching);
    g_live=LiveState{}; current_session[0]=0; g_toast_msg[0]=0; g_status_msg[0]=0;

    load_avatars("build/avatars.dat");
    for(int i=0;i<avatar_count;++i) {
        char id[40];std::snprintf(id,sizeof(id),"%llu",(unsigned long long)avatars[i].id);
        assert(draw_avatar(id,20,20,40));assert(draw_avatar(id,20,20,64));
    }
    std::printf("AVATARS %d OK\n",avatar_count);
    for(int start=0; start<23; ++start) {
        for(int d:{-1,1}) {
            int nx=setting_move(start,d,0),ny=setting_move(start,0,d);
            assert(nx>=0 && nx<23 && ny>=0 && ny<23);
            assert(setting_move(nx,-d,0)==start);
        }
    }
    for(int delta : {5,10,20,40}) {
        Motion m;
        assert(!m.move(10,-10,.01f));
        int scroll=0;
        for(int ms=0;ms<1000;ms+=delta) {
            m.move(64,0,delta*.001f);
            scroll+=m.scroll(127,delta*.001f);
        }
        assert(scroll>=20 && scroll<=21 && m.x>1400 && m.x<1420);
        assert(m.scroll(-30,.01f)==-1 && !m.scroll(0,.01f));
    }
    std::size_t n=0;
    g_font_reg_buf=load_file_bytes("assets/fonts/font_reg.ttf",&n);
    assert(g_font_reg_buf && stbtt_InitFont(&g_font_reg,g_font_reg_buf,0));
    g_has_reg=true;
    for(int size=10; size<60;++size) for(int c=32;c<256;++c) assert(get_glyph(c,size,0));
    assert(measure_ttf("Revalidar sesión -10% +10%",19,true)>100);
    g_live.daemon_ok=g_live.logged_in=g_pad_ok=true;
    std::strcpy(g_live.online_id,"Player");
    g_live.volume_pct=163;
    std::strcpy(g_groups[0].name,"Equipo azul");
    std::strcpy(g_groups[0].gid,"a");
    std::strcpy(g_groups[1].name,"Equipo verde");
    std::strcpy(g_groups[1].gid,"b");
    g_group_count=2; rebuild_vis_groups();
    std::strcpy(loaded_group,"a"); g_msg_count=1;
    std::strcpy(g_fav_groups,"\"b\""); rebuild_vis_groups();
    assert(g_cur_chat==1 && g_msg_count==1);
    std::strcpy(g_hidden_groups,"\"a\""); rebuild_vis_groups();
    assert(g_msg_count==0 && g_cur_chat==0);
    std::strcpy(g_friends[0].name,"Player 2"); g_friends[0].online=1;
    g_friend_count=1; rebuild_vis_friends();
    auto *photo_bytes=load_file_bytes("assets/images/banner.jpg",&n);
    assert(photo_bytes); g_thumbs[0].compressed=photo_bytes; g_thumbs[0].bytes=int(n);
    g_thumbs[0].used=g_thumbs[0].ok=true;
    std::strcpy(g_thumbs[0].rid,"photo"); std::strcpy(g_msgs[0].res_id,"photo");
    g_msg_count=1; g_msgs[0].is_img=1; open_photo(0); assert(photo); render_ui();
    free_photo(); g_msgs[0].is_img=0;
    std::strcpy(g_msgs[0].body,"¿Jugamos esta noche?"); std::strcpy(g_msgs[0].sender,"Player 2");
    build_background();
    g_osk_mode=1; g_osk_row=1;
    handle_cursor_click(480,410);assert(!g_osk_buf[0]);
    g_osk_mode=0;
    for(g_tab=0;g_tab<4;g_tab++) {
        g_sel=g_tab==3?1:0; render_ui();
        char name[64]; std::snprintf(name,sizeof(name),"build/tab%d.bgra",g_tab);
        auto *f=std::fopen(name,"wb"); assert(f);
        std::fwrite(g_canvas,1,sizeof(g_canvas),f); std::fclose(f);
    }
    fetch_msgs(0,true); assert(g_msg_count==1);
    fetch_msgs(0);assert(chat_failed && g_msg_count==0 && loaded_group[0]==0);
    g_peer_count=8;g_live.voice_state=3;g_live.audio_mode=2;
    for(int i=0;i<8;i++) { g_peers[i].ssrc=i+1; g_peers[i].speaking=i%2; }
    adjust_peer(7,10); assert(g_peers[7].vol_pct==110);
    adjust_peer(1,0); assert(g_peers[1].muted && !g_peers[0].muted);
    for(int i=0;i<8;i++) for(int tab=0;tab<4;tab++){
        g_theme=i;g_tab=tab;g_sel=i;render_ui();
        if(tab==2 && i==1) {
            auto *fp=std::fopen("build/call.bgra","wb");assert(fp);
            std::fwrite(g_canvas,1,sizeof(g_canvas),fp);std::fclose(fp);
        }
    }
    for(g_sel=0;g_sel<20;++g_sel) render_ui();
    std::free(avatar_data); std::free(g_font_reg_buf);std::free(photo_bytes);std::free(g_icon_rgba);
    std::puts("PARTY VIDEO-START-STOP ERRORS MOTION FONT CHAT PHOTO TABS OK");
}
