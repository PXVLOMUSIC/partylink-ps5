#include "psn_config.h"
#include "psn_api.h"
#include "psn_http.h"
static int attempt, media_case, media_attempts;
int plnk_sign_out(void);

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
void net_log_printf(const char *fmt,...){(void)fmt;}
void plnk_restore_preferences(psn_config_t *);
void plnk_event(const char *,int);
int plnk_export_voice_log(void);
// Only the network boundary is replaced. No external account or Internet.
int psn_http_request(const char *method,const char *url,const char *headers,
                     const char *body,size_t n,psn_http_response_t *r){
    (void)headers;(void)url;
    memset(r,0,sizeof(*r));
    if(!strcmp(method,"GET") && strstr(url,"/resources/")){
        assert(strstr(headers,"Accept: image/*, video/mp4"));
        ++media_attempts;
        if(media_case==0){
            if(strstr(url,"/members/me/")){r->status_code=404;return 0;}
            static const unsigned char webp[]={'R','I','F','F',4,0,0,0,'W','E','B','P'};
            r->body=malloc(sizeof(webp));assert(r->body);
            memcpy(r->body,webp,sizeof(webp));r->body_len=sizeof(webp);r->status_code=200;
        }else if(media_case==1){
            r->body=strdup("{\"error\":\"not an image\"}");
            r->body_len=strlen(r->body);r->status_code=200;
        }else r->status_code=403;
        return 0;
    }
    if(!strcmp(method,"GET")){r->status_code=200;r->body=strdup("{}");return 0;}
    assert(body && n && strstr(body,"grant_type=refresh_token"));
    ++attempt;
    if(attempt==1){r->status_code=503;return 0;}
    r->status_code=200;
    r->body=strdup(attempt==2?"{\"access_token\":\"test-access\",\"refresh_token\":\"rotated-test\",\"expires_in\":3600}":"{\"access_token\":\"test-access\",\"expires_in\":3600}");
    return 0;
}
void psn_http_free_response(psn_http_response_t *r){free(r->body);}
static void seed(const char *record){
    FILE *f=fopen(PLNK_STORE "/PartyLink.restore","w");assert(f);
    fputs(record,f);assert(!fclose(f));
}
int main(void){
    psn_config_t c;
    assert(!psn_config_load(&c));
    seed("PLP1\n126\n{\"friends\":[],\"groups\":[],\"hidden_groups\":[],\"refresh_token\":\"reject\"}");
    plnk_restore_preferences(&c);assert(c.volume_pct==85 && !c.refresh_token[0]);
    seed("PLP1\n126\n{\"friends\":[\"12\"],\"groups\":[\"4~5\"],\"hidden_groups\":[\"d-f\"]}");
    plnk_restore_preferences(&c);
    assert(c.volume_pct==126 && !c.refresh_token[0] && !c.npsso[0]);
    assert(c.preferences_imported);
    char out[256];assert(psn_favorites_get_json(out,sizeof(out))>0 && strstr(out,"4~5"));
    assert(!psn_config_set_session("synthetic-one","555","TestName"));
    assert(!psn_config_load(&c)&&!strcmp(c.refresh_token,"synthetic-one"));
    assert(!psn_config_set_session("synthetic-two","555","TestName"));
    assert(!psn_config_set_audio(-1,112,-1,-1));
    assert(!psn_config_load(&c));plnk_restore_preferences(&c);
    assert(c.volume_pct==112&&!strcmp(c.refresh_token,"synthetic-two"));
    psn_api_init(&c);
    assert(psn_api_refresh()!=0);
    assert(!psn_config_load(&c)&&!strcmp(c.refresh_token,"synthetic-two"));
    assert(!psn_api_refresh());
    assert(!psn_config_load(&c)&&!strcmp(c.refresh_token,"rotated-test"));
    psn_api_init(&c);assert(!psn_api_refresh());
    assert(!psn_config_load(&c)&&!strcmp(c.refresh_token,"rotated-test"));
    psn_status_t status;psn_api_get_status(&status);assert(status.logged_in && status.has_refresh);
    uint8_t *media=NULL; size_t media_size=0; char mime[48];
    assert(!psn_api_get_group_resource("group","attachment",&media,&media_size,mime,sizeof(mime)));
    assert(media && media_size==12 && !strcmp(mime,"image/webp") && media_attempts==2);
    free(media); media=NULL;
    media_case=1;
    assert(psn_api_get_group_resource("group","attachment",&media,&media_size,mime,sizeof(mime))==415);
    assert(!media && !media_size);
    media_case=2;
    assert(psn_api_get_group_resource("group","attachment",&media,&media_size,mime,sizeof(mime))==403);
    assert(!media && !media_size);
    puts("PASS group resource: authenticated fallback, WebP, wrong body, and permission status");
    assert(!plnk_sign_out());assert(!psn_config_load(&c)&&!c.refresh_token[0]&&c.volume_pct==112);
    puts("PASS PSN mock: 503, retry, renewal with/without rotation, reboot, sign-out");
    FILE *f=fopen(PLNK_STORE "/PartyLink.log","r");assert(f);
    char line[2048]={0};assert(fread(line,1,sizeof(line)-1,f)>0);fclose(f);
    assert(strstr(line,"preferences_restored 0") && !strstr(line,"synthetic") && !strstr(line,"TestName") && !strstr(line,"rotated-test") && !strstr(line,"test-access"));
    plnk_event("voice_group_lookup",200);
    plnk_event("voice_member_activate",403);
    plnk_event("rtc_rx_decoded",0);
    plnk_event("unrelated_event",789);
    f=fopen(PLNK_STORE "/PartyLink.log","a");assert(f);
    fputs("123 voice_debug 5 fake-token-not-for-export\n",f);assert(!fclose(f));
    assert(!plnk_export_voice_log());
    f=fopen(PLNK_STORE "/PartyLink-voz.txt","r");assert(f);
    memset(line,0,sizeof(line));assert(fread(line,1,sizeof(line)-1,f)>0);fclose(f);
    assert(strstr(line,"voice_group_lookup 200") && strstr(line,"voice_member_activate 403"));
    assert(strstr(line,"rtc_rx_decoded 0") && !strstr(line,"unrelated_event") && !strstr(line,"fake-token"));
    puts("PASS exported voice diagnostics contain only allowlisted event categories and numeric data");
    f=fopen(PLNK_STORE "/partylink/config.json","w");assert(f);fputs("{",f);fclose(f);
    assert(psn_config_load(&c)<0);
    puts("PASS preferences only, one-shot, favorites, renewal rotation, 3 opens, redaction, truncated file");
}
