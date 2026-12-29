#include "../src/mobile.h"
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int psn_api_login_npsso(const char *code){
    return strcmp(code,"TestFixtureCode1234");
}
void plnk_event(const char *event,int value) {
    fprintf(stderr,"%s %d\n",event,value);
}
int main(void) {
    signal(SIGPIPE,SIG_IGN);
    plnk_mobile_tick(0,100);
    int status;
    for (int attempt=0;attempt<200;++attempt) {
        status=plnk_mobile_status();
        if(status!=1) break;
        usleep(10000);
    }
    char url[64];
    plnk_mobile_url(url,sizeof(url));
    if(plnk_mobile_is_secure()){
        char qr[128];plnk_mobile_qr_url(qr,sizeof(qr));
        printf("%d %s %s\n",status,url,qr);
    }else printf("%d %s\n",status,url);
    fflush(stdout);
    if(status<0) return 0;
    for(int cmd;(cmd=getchar())!=EOF;) {
        if(cmd=='q') break;
        plnk_mobile_tick(cmd=='y',1000);
        puts("updated");
        fflush(stdout);
    }
    return 0;
}
