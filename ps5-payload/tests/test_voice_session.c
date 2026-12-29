/* Exercise the party voice lifecycle against a local, scripted HTTP boundary. */
#include "../src/psn/psn_api.c"
#include <assert.h>

static enum { FAIL_ATTACH, FAIL_COMBINED, FAIL_ENABLE, SPLIT_OK, COMBINED_OK } scenario;
static int create_count, added, removed, activated, disabled, marked, bound;
static int mode, saw_attach, saw_enable;

void net_log_printf(const char *fmt, ...) { (void)fmt; }
int psn_webrtc_start(const char *offer, char *answer, size_t cap) {
    assert(!strcmp(offer,"v=0"));
    snprintf(answer,cap,"v=0");
    return 0;
}
void psn_webrtc_mark_answered(void) { ++marked; }
int psn_webrtc_renegotiate(const char *offer, char *answer, size_t cap) {
    return psn_webrtc_start(offer,answer,cap);
}
void psn_webrtc_stop(void) {}
void ps5_audio_set_mode(int value) { mode=value; }

static void reply(psn_http_response_t *r, int status, const char *body) {
    r->status_code=status;
    if(body) { r->body=strdup(body); assert(r->body); r->body_len=strlen(body); }
}
void psn_http_free_response(psn_http_response_t *r) { free(r->body); r->body=NULL; }

int psn_http_request(const char *method, const char *url, const char *headers,
                     const char *body, size_t size, psn_http_response_t *r) {
    assert(strstr(headers,"Bearer fixture-access"));
    assert(!body || size == strlen(body));
    if (!strcmp(method,"GET") && strstr(url,"partySessions?")) {
        reply(r,200,"{}");
    } else if (!strcmp(method,"POST") && strstr(url,"rtcBridge/v1/bridges") && !strstr(url,"/peers")) {
        ++create_count;
        reply(r,201,"{\"bridgeId\":\"fixture-bridge\",\"bridgeToken\":\"fixture-bridge-token\"}");
    } else if (!strcmp(method,"POST") && strstr(url,"partySessions/fixture/bridges")) {
        ++saw_attach;
        assert(!strstr(headers,"IGNORE-CONFLICT"));
        reply(r,scenario == FAIL_ATTACH ? 409 : 204,NULL);
    } else if (!strcmp(method,"POST") && strstr(url,"/peers?")) {
        ++added;
        reply(r,201,"{\"peerId\":\"fixture-peer\",\"sdp\":\"v=0\"}");
    } else if (!strcmp(method,"DELETE") && strstr(url,"/peers/fixture-peer")) {
        assert(strstr(headers,"X-PSN-BRIDGE-TOKEN: fixture-bridge-token"));
        ++removed;
        reply(r,204,NULL);
    } else if (!strcmp(method,"POST") && strstr(url,"/answer")) {
        reply(r,204,NULL);
    } else if (!strcmp(method,"POST") && strstr(url,"/offer")) {
        reply(r,200,"{\"sdp\":\"v=0\"}");
    } else if (!strcmp(method,"GET") && strstr(url,"?fields=peer.peerId")) {
        reply(r,200,"{\"peerId\":\"fixture-peer\"}");
    } else if (!strcmp(method,"PATCH") && strstr(url,"/members/me")) {
        assert(body);
        if (strstr(body,"false")) { ++disabled; reply(r,204,NULL); }
        else if (strstr(body,"customData4") && strstr(body,"voiceChatActivated")) {
            ++activated;
            reply(r,scenario == FAIL_COMBINED ? 403 : scenario == COMBINED_OK ? 204 : 422,NULL);
        } else if (strstr(body,"customData4")) { ++bound; reply(r,204,NULL); }
        else { ++saw_enable; reply(r,scenario == FAIL_ENABLE ? 503 : 204,NULL); }
    } else assert(!"Unexpected request");
    return 0;
}

int main(void) {
    strcpy(g_access_token,"fixture-access");
    g_token_expiry = time(NULL) + 3600;
    for (scenario=FAIL_ATTACH; scenario<=COMBINED_OK; ++scenario) {
        create_count=added=removed=activated=disabled=marked=bound=mode=saw_attach=saw_enable=0;
        int rc=psn_api_voice_connect("fixture");
        int success=scenario==SPLIT_OK || scenario==COMBINED_OK;
        assert((rc==0)==success && g_voice_active==success);
        assert(create_count==1 && saw_attach==1);
        assert(added==(scenario!=FAIL_ATTACH));
        assert(activated==(scenario!=FAIL_ATTACH));
        assert(bound==(scenario==FAIL_ENABLE || scenario==SPLIT_OK));
        assert(saw_enable==bound);
        assert(mode==(success?AUDIO_MODE_BRIDGE:AUDIO_MODE_IDLE));
        assert(disabled==0);
        if (success) psn_api_voice_disconnect();
        assert(!g_voice_active && removed==added);
        assert(disabled==success);
    }
    puts("PASS voice lifecycle: rejected bridge, authorization response, split activation failure, split and combined success, cleanup");
}
