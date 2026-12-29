#define main console_main
#include "../src/main.cpp"
#undef main
#include <cassert>
extern "C" int plnk_http_get(const char *route,char *out,size_t cap){
    std::size_t n=0;assert(std::scanf("%zu\n",&n)==1); assert(n<cap);
    assert(std::fread(out,1,n,stdin)==n);out[n]=0;
    std::printf("%s %zu bytes\n",route,n);return 0;
}
int main(){
    fetch_live();fetch_favs();fetch_parties();fetch_friends();fetch_groups();
    assert(g_live.daemon_ok && g_live.logged_in && g_friend_count>0 && g_group_count>0);
    load_avatars("build/avatars.dat"); int found=0;
    for(int i=0;i<g_friend_count;++i) found+=draw_avatar(g_friends[i].id,30,30,40);
    std::printf("%d friends, %d avatars, %d groups, %d visible, %d live parties\n",g_friend_count,found,g_group_count,g_vis_group_count,g_party_count);
    assert(found==g_friend_count);
    std::free(avatar_data);
}
