// No external connections. Link only against the HTTP stub and API under test.
#include "../src/psn/psn_api.c"
#include <assert.h>
static int downloads;
int psn_http_request(const char *method,const char *url,const char *headers,
                     const char *body,size_t length,psn_http_response_t *r) {
    (void)body;(void)length;
    assert(!strcmp(method,"GET"));
    memset(r,0,sizeof(*r));r->status_code=200;
    const char *text="{}";
    if(strstr(url,"/friends?")) text="{\"friends\":[\"1\",\"2\"]}";
    else if(strstr(url,"/profiles?")) text="{\"profiles\":[{\"accountId\":\"2\",\"onlineId\":\"Test2\",\"avatars\":[{\"url\":\"https://psn-rsc.prod.dl.playstation.net/b.png\"}]},{\"accountId\":\"1\",\"onlineId\":\"Test1\",\"avatars\":[{\"url\":\"https://psn-rsc.prod.dl.playstation.net/a.png\"}]}]}";
    else if(strstr(url,"/items/")) text="{\"url\":\"https://psn-rsc.prod.dl.playstation.net/test.mp4\"}";
    else if(media_cdn(url)) {
        assert(!headers);++downloads;
        text=strstr(url,"test.mp4")?"1234ftypabcde":"\x89PNG123456789";
    }
    r->body=strdup(text);r->body_len=strlen(text);return 0;
}
int main(void) {
    assert(!media_cdn("http://psn-rsc.prod.dl.playstation.net/a"));
    assert(!media_cdn("https://psn-rsc.prod.dl.playstation.net.example.org/a"));
    assert(!media_cdn("https://psn-rsc.prod.dl.playstation.net/a\r\n"));
    psn_http_response_t r;
    memset(&r,0xfe,sizeof(r));
    assert(psn_authed_req("GET","",NULL,NULL,&r)<0 && !r.body && !r.body_len);
    psn_http_free_response(&r);
    strcpy(g_account_id,"99");strcpy(g_access_token,"demo");g_token_expiry=time(NULL)+120;
    size_t n; char *list=NULL;uint8_t *b=NULL;
    assert(!psn_api_get_friends_json(&list,&n));free(list);
    assert(strstr(avatar_index[0].url,"/a.png") && strstr(avatar_index[1].url,"/b.png"));
    assert(!psn_api_avatar("1",&b,&n));free(b);
    assert(psn_api_avatar("3",&b,&n)<0);
    assert(!psn_api_clip("group","movie",&b,&n));free(b);
    strcpy(g_account_id,"other");assert(psn_api_avatar("2",&b,&n)<0 && downloads==2);
    const char *valid="3\r\nabc\r\n0\r\n\r\n";
    assert(!psn_http_decode_chunked(valid,strlen(valid),&list,&n) && n==3);free(list);
    assert(psn_http_decode_chunked(valid,8,&list,&n)<0);
    puts("Media service OK");
}
void net_log_printf(const char *fmt,...) {(void)fmt;}
int psn_config_set_session(const char *a,const char *b,const char *c){abort();}
