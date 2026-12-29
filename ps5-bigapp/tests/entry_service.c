#define _GNU_SOURCE
// Adapt pointer-sized FreeBSD pthread objects and socket options to Linux.
// No account files, microphone, system module or Internet access in this test.
#include <pthread.h>
#include <stdio.h>
#include <assert.h>
#include <stdint.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include <unistd.h>
#include <sys/time.h>
int __isthreaded=1;
uintptr_t __stack_chk_guard;
__attribute__((constructor)) static void guard(void){assert(!getentropy(&__stack_chk_guard,sizeof(__stack_chk_guard)));}
int sceKernelLoadStartModule(void){return -1;}
int sceAudioInInit(void){return 0;}
int sceAudioInOpen(int user,int port,int index,unsigned frames,unsigned rate,unsigned format){
    assert(user==1 && port>=0 && index==0 && (frames==512||frames==256) &&
           (rate==48000 || rate==16000) && format==0);
    return 23;
}
int sceAudioInInput(int handle,void *samples){assert(handle==23 && samples);return -1;}
int sceAudioInGetSilentState(int handle){assert(handle==23);return 0;}
int sceAudioInClose(int handle){assert(handle==23);return 0;}
int sceAudioOutInit(void){return 0;}
int sceAudioOutOpen(int user,int port,int index,unsigned frames,unsigned rate,unsigned format){
    assert((user==1||user==0xff) && port>=0 && index==0 && frames==512 && rate==48000 && format==1);
    return 17;
}
int sceAudioOutOutput(int handle,const void *samples){
    assert(handle==17 && samples);
    usleep(10000);
    return 0;
}
int sceAudioOutClose(int handle){assert(handle==17);return 0;}
int sceKernelDlsym(void){abort();}
static atomic_int failed_socket;
int host_bind(int,const unsigned char *,unsigned);
int host_setsockopt(int,int,int,const void *,socklen_t);
int sceNetInit(void){return 0;}
int *sceNetErrnoLoc(void){return &errno;}
int sceNetSocket(const char *name,int domain,int type,int protocol){
    assert(!strcmp(name,"PartyLink"));
    if(getenv("MOBILE_NO_API")){
        atomic_store(&failed_socket,1);
        errno=EAFNOSUPPORT;
        return -1;
    }
    return socket(domain,type,protocol);
}
int sceNetSetsockopt(int fd,int level,int opt,const void *val,socklen_t len){return host_setsockopt(fd,level,opt,val,len);}
int sceNetBind(int fd,const unsigned char *addr,unsigned len){return host_bind(fd,addr,len);}
int sceNetListen(int fd,int backlog){return listen(fd,backlog);}
int sceNetAccept(int fd,struct sockaddr *addr,socklen_t *len){return accept(fd,addr,len);}
int sceNetRecv(int fd,void *buf,size_t len,int flags){return (int)recv(fd,buf,len,flags);}
int sceNetSend(int fd,const void *buf,size_t len,int flags){return (int)send(fd,buf,len,flags);}
int sceNetSocketClose(int fd){return close(fd);}
int host_sysctl(void){errno=ENOSYS;return -1;}
int host_stat(const char *path,void *result){
    (void)result;
    assert(!strncmp(path,"/download0/partylink/pair-",25));
    errno=ENOENT;return -1;
}
__uint128_t host_udiv(__uint128_t a,__uint128_t b){return a/b;}
static pthread_mutex_t init=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *mutex(pthread_mutex_t **v){
    pthread_mutex_lock(&init);
    if(!*v){*v=calloc(1,sizeof(**v));assert(!pthread_mutex_init(*v,NULL));}
    pthread_mutex_unlock(&init);return *v;
}
int host_pthread_mutex_lock(pthread_mutex_t **v){return pthread_mutex_lock(mutex(v));}
int host_pthread_mutex_unlock(pthread_mutex_t **v){return pthread_mutex_unlock(mutex(v));}
int host_pthread_mutex_trylock(pthread_mutex_t **v){return pthread_mutex_trylock(mutex(v));}
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
int host_pthread_cond_signal(void *c){return pthread_cond_signal(&cv);}
int host_pthread_cond_wait(void *c,pthread_mutex_t **v){return pthread_cond_wait(&cv,mutex(v));}
int host_pthread_attr_init(pthread_attr_t **a){*a=malloc(sizeof(**a));return pthread_attr_init(*a);}
int host_pthread_attr_setstacksize(pthread_attr_t **a,size_t n){return pthread_attr_setstacksize(*a,n);}
int host_pthread_attr_destroy(pthread_attr_t **a){int r=pthread_attr_destroy(*a);free(*a);return r;}
int host_pthread_create(pthread_t *t,pthread_attr_t **a,void *(*f)(void *),void *v){return pthread_create(t,a?*a:NULL,f,v);}
FILE *host_fopen(const char *p,const char *mode){
    if(!strcmp(p,"/download0/PartyLink.themes") || !strcmp(p,"/download0/PartyLink.audio"))return NULL;
    if(!strcmp(p,"/app0/assets/PartyLink.restore")){
        if(!getenv("RESTORE"))return NULL;
        FILE *input=tmpfile();assert(input);
        fputs("PLP1\n126\n{\"friends\":[\"f1\",\"f2\",\"f3\",\"f4\"],\"groups\":[\"abc\"],\"hidden_groups\":[",input);
        for(int i=0;i<49;i++)fprintf(input,"%s\"hidden~%02d\"",i?",":"",i);
        fputs("]}",input);rewind(input);return input;
    }
    assert(!strcmp(mode,"rb") && strstr(p,"/config.json"));
    if(getenv("PRIVATE_STORAGE") && !strncmp(p,"/data/",6))return NULL;
    FILE *f=tmpfile();assert(f);
    fprintf(f,"{\"duid\":\"%0122d\",\"volume_pct\":80}",0);rewind(f);return f;
}
int host_setsockopt(int fd,int level,int opt,const void *p,socklen_t n){
    if(level==65535 && (opt==0x1005||opt==0x1006))
        return setsockopt(fd,SOL_SOCKET,opt==0x1005?SO_SNDTIMEO:SO_RCVTIMEO,p,n);
    return 0;
}
static int pairs,live;
int host_socketpair(int a,int t,int p,int fd[2]){
    assert(a==1 && t==1);++pairs;if(pairs==1 && getenv("RETRY_PRIVATE")){errno=EMFILE;return -1;}return socketpair(AF_UNIX,SOCK_STREAM,0,fd);
}
// Translate the target IPv4 structure. Keep the hardware simulation on loopback.
int host_connect(int fd,const void *addr,unsigned len){
    assert(getenv("MOBILE_LAN") && len==16 && ((const char *)addr)[1]==AF_INET);
    (void)fd;
    return 0;
}
int host_getsockname(int fd,void *addr,unsigned *len){
    assert(getenv("MOBILE_LAN") && *len==16);
    (void)fd;
    unsigned char simulated[16]={16,AF_INET,0,0,192,168,1,50};
    memcpy(addr,simulated,sizeof(simulated));
    return 0;
}
static _Atomic unsigned short mobile_port;
int host_bind(int fd,const unsigned char *addr,unsigned len){
    assert(getenv("MOBILE_LAN") && len==16 && addr[1]==AF_INET);
    struct sockaddr_in local={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    int rc=bind(fd,(struct sockaddr *)&local,sizeof(local));
    if(!rc){
        socklen_t len=sizeof(local);
        assert(!getsockname(fd,(struct sockaddr *)&local,&len));
        atomic_store(&mobile_port,local.sin_port);
    }
    return rc;
}
static void check_mobile(void){
    struct sockaddr_in to={.sin_family=AF_INET,.sin_addr.s_addr=htonl(INADDR_LOOPBACK)};
    int fd=-1;
    for(int tries=0;tries<50;++tries){
        to.sin_port=atomic_load(&mobile_port);
        if(!to.sin_port){usleep(10000);continue;}
        fd=socket(AF_INET,SOCK_STREAM,0);
        assert(fd>=0);
        if(!connect(fd,(struct sockaddr *)&to,sizeof(to)))break;
        close(fd);
        fd=-1;
        usleep(10000);
    }
    assert(fd>=0);
    const char request[]="GET /cuenta HTTP/1.1\r\nHost: localhost\r\n\r\n";
    assert(write(fd,request,sizeof(request)-1)==sizeof(request)-1);
    char body[4096]={0};
    size_t used=0;
    ssize_t n;
    while((n=read(fd,body+used,sizeof(body)-1-used))>0)used+=(size_t)n;
    assert(strstr(body,"200 OK") && strstr(body,"NPSSO"));
    close(fd);
    puts("PASS native private API and LAN account page in the same ELF process");
}
void host_check_pairs(void){
    if(getenv("MOBILE_NO_API")){
        for(int tries=0; tries<50 && !atomic_load(&failed_socket); ++tries) usleep(10000);
        assert(atomic_load(&failed_socket));
        puts("PASS native interface survives unavailable HTTP listener");
    }else if(getenv("MOBILE_LAN"))check_mobile();
    assert(pairs>=2 && live>=2);
    printf("Private transport used %d times\n",pairs);
}

ssize_t host_recv(int fd, void *b, size_t n, int flags){
    ssize_t r=recv(fd,b,n,flags);
    if(r>0 && memmem(b,r,"\"logged_in\":0",13) && memmem(b,r,getenv("RESTORE")?"\"volume_pct\":126":"\"volume_pct\":80",getenv("RESTORE")?16:15))++live;
    return r;
}

int host_mkdir(const char *p,unsigned mode){assert(!strcmp(p,"/download0/partylink"));return 0;}
int host_rename(const char *src,const char *dst){
    assert(!strncmp(src,"/download0/partylink/",21) && !strncmp(dst,"/download0/partylink/",21));
    return 0;
}
