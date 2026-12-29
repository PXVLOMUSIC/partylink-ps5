/* Exercise invitation discovery without a network or a PSN account. */
#include "../src/psn/psn_api.c"
#include <assert.h>

static int scanned[48], join_count;
static void reply(psn_http_response_t *r,const char *body) {
    r->status_code=200;
    r->body=strdup(body);
    assert(r->body);
    r->body_len=strlen(body);
}
void net_log_printf(const char *fmt,...) {(void)fmt;}
void psn_http_free_response(psn_http_response_t *r) {free(r->body);r->body=NULL;}
int psn_http_request(const char *method,const char *url,const char *headers,
                     const char *body,size_t size,psn_http_response_t *r) {
    assert(strstr(headers,"Bearer fixture-access"));
    if(strstr(url,"/threads/")) {
        const char *group=strstr(url,"/groups/group-");
        assert(group);
        int index=atoi(group+strlen("/groups/group-"));
        assert(index>=0 && index<48 && strstr(url,"?limit=12"));
        scanned[index]++;
        if(index==40) reply(r,"{\"messages\":[{\"openPartySessionInvitationMessageDetail\": {\"sessionId\":\"party-seven\"}}]}");
        else if(index==39) reply(r,"{\"messages\":[{\"partySessionInvitationMessageDetail\":{}},{\"sessionId\":\"not-an-invite\"}]}");
        else reply(r,"{\"messages\":[]}");
    } else if (strstr(url,"/users/me/partySessions")) {
        reply(r,"{\"partySessions\":[]}");
    } else if(strstr(url,"?view=v3")) {
        assert(strstr(headers,"party-seven") && !strstr(headers,"not-an-invite"));
        reply(r,"{\"v2PartySessions\":[{\"sessionId\":\"party-seven\",\"sessionName\":\"Another account\"}]}");
    } else if (strstr(url,"/partySessions/party-seven/members")) {
        assert(!strcmp(method,"POST") && body && size);
        ++join_count;
        reply(r,"{}");
    } else assert(!"Unexpected request");
    return 0;
}
int main(void) {
    strcpy(g_access_token,"fixture-access");
    strcpy(g_account_id,"fixture-owner");
    g_token_expiry=time(NULL)+120;
    for(int i=0;i<48;i++) {
        char gid[16],tid[16];
        snprintf(gid,sizeof(gid),"group-%d",i);snprintf(tid,sizeof(tid),"thread-%d",i);
        record_known_group_locked(gid,tid,0,0);
    }
    char *result=NULL;size_t len=0;
    assert(!psn_api_get_parties_json(&result,&len));
    assert(strstr(result,"v2PartySessions\":[]") && !scanned[40]);
    free(result);
    assert(!psn_api_get_parties_for_group_json("group-39",&result,&len));
    assert(strstr(result,"v2PartySessions\":[]") && scanned[39]==1);
    free(result);
    assert(!psn_api_get_parties_for_group_json("group-40",&result,&len));
    assert(scanned[40]==1 && strstr(result,"party-seven") && strstr(result,"\"linkedGroupId\":\"group-40\""));
    free(result);
    assert(!psn_api_get_parties_json(&result,&len));
    assert(scanned[40]==1 && strstr(result,"party-seven"));
    free(result);
    assert(psn_api_join_party("party-seven")==0 && join_count==1);
    puts("PASS remote party discovery beyond the first slice, scoped invitation, persistent listing and join");
}
