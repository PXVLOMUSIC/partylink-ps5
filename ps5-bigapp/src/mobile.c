#ifdef PLNK_EMBEDDED
#include "mobile.h"
#include "mobile_pair.h"
#include "mobile_cert.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static atomic_int status, linked, secure;
static _Atomic(const char *) failure_step;
void plnk_event(const char *, int);
static char url[64], certificate_fingerprint[65];

#ifdef __FreeBSD__
// Standard libSceNet imports, as used by native PS5 applications. The
// private social service continues to use its existing BSD socketpair.
extern int sceNetInit(void);
extern int *sceNetErrnoLoc(void);
extern int sceNetSocket(const char *,int,int,int);
extern int sceNetSetsockopt(int,int,int,const void *,socklen_t);
extern int sceNetBind(int,const struct sockaddr *,socklen_t);
extern int sceNetListen(int,int);
extern int sceNetAccept(int,struct sockaddr *,socklen_t *);
extern int sceNetSend(int,const void *,size_t,int);
extern int sceNetRecv(int,void *,size_t,int);
extern int sceNetSocketClose(int);

static int network_result(int result) {
    if (result >= 0) return result;
    int *error = sceNetErrnoLoc();
    const unsigned encoded = (unsigned)result;
    if ((encoded & 0xffffff00u) == 0x80410100u && (encoded & 255u))
        errno = encoded & 255u;
    else if (error && *error > 0 && *error < 256)
        errno = *error;
    else
        errno = EIO;
    return -1;
}

static void mobile_socket_init(void) {
    static int initialized;
    if (initialized) return;
    const int result = sceNetInit();
    plnk_event("mobile_net_init",result);
    initialized = 1;
}

#define mobile_open() network_result(sceNetSocket("PartyLink",AF_INET,SOCK_STREAM,0))
#define mobile_option(fd,level,opt,val,len) network_result(sceNetSetsockopt(fd,level,opt,val,len))
#define mobile_bind(fd,addr,len) network_result(sceNetBind(fd,addr,len))
#define mobile_listen(fd,backlog) network_result(sceNetListen(fd,backlog))
#define mobile_accept(fd) network_result(sceNetAccept(fd,NULL,NULL))
#define mobile_send(fd,buf,len) network_result(sceNetSend(fd,buf,len,0))
#define mobile_recv(fd,buf,len) network_result(sceNetRecv(fd,buf,len,0))
#define mobile_close(fd) sceNetSocketClose(fd)
#else
static void mobile_socket_init(void) {}
#define mobile_open() socket(AF_INET,SOCK_STREAM,0)
#define mobile_option setsockopt
#define mobile_bind bind
#define mobile_listen listen
#define mobile_accept(fd) accept(fd,NULL,NULL)
#define mobile_send(fd,buf,len) send(fd,buf,len,0)
#define mobile_recv(fd,buf,len) recv(fd,buf,len,0)
#define mobile_close close
#endif

static pthread_mutex_t url_lock = PTHREAD_MUTEX_INITIALIZER;

static const char page[] =
    "<!doctype html><html lang=es><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width, initial-scale=1'>"
    "<title>Cuenta PSN · PartyLink</title>"
    "<style>body{background:#0d1220;color:#e8edf7;font:17px/1.6 system-ui;"
    "max-width:34rem;margin:10vh auto;padding:0 1.4rem}main{background:#171f30;"
    "border:1px solid #303d55;border-radius:20px;padding:1.6rem}h1{line-height:1.15}"
    "a{color:#b4ceff}li{margin:1rem 0}a:focus-visible{outline:2px solid white}</style>"
    "<main><p>PartyLink</p><h1>Cuenta PSN</h1>";
static const char guide[] =
    "<ol><li><a href='https://account.sonyentertainmentnetwork.com/' target=_blank rel=noopener>"
    "Inicia sesión en PlayStation</a>.</li>"
    "<li>En el mismo navegador, <a href='https://ca.account.sony.com/api/v1/ssocookie' target=_blank rel=noopener>"
    "abre la página de NPSSO de Sony</a>. Copia solo el valor de <b>npsso</b>.</li>"
    "<li>En PartyLink para PS5, ve a <b>Ajustes → Introducir código</b>. "
    "Introduce el NPSSO en la consola y vuelve a cargar esta página.</li></ol>"
    "<p>Trata el NPSSO como una contraseña.</p>";

static int send_all(int fd, const char *data, size_t size) {
    while (size) {
        ssize_t sent = mobile_send(fd, data, size);
        if (sent <= 0) return -1;
        data += sent;
        size -= (size_t)sent;
    }
    return 0;
}

static void respond(int fd) {
#ifdef SO_NOSIGPIPE
    int yes = 1;
    (void)mobile_option(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    const struct timeval timeout = {0, 300000};
    if (mobile_option(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        mobile_option(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout))) return;

    // Read bounded headers and dispatch by the request line. The panel never accepts a body.
    char request[4096] = {0};
    size_t used = 0;
    for (unsigned attempt = 0; attempt < 4 && used < sizeof(request)-1; ++attempt) {
        ssize_t n = mobile_recv(fd, request+used, sizeof(request)-1-used);
        if (n <= 0) return;
        used += (size_t)n;
        if (strstr(request, "\r\n\r\n")) break;
    }
    if (!strstr(request, "\r\n\r\n")) return;
    char *end = strstr(request, "\r\n");
    if (!end) return;
    *end = 0;
    const int account = !strcmp(request, "GET / HTTP/1.1") ||
        !strcmp(request, "GET /cuenta HTTP/1.1") ||
        !strcmp(request, "GET / HTTP/1.0") ||
        !strcmp(request, "GET /cuenta HTTP/1.0");
    const int health = !strcmp(request, "GET /health HTTP/1.1") ||
        !strcmp(request, "GET /health HTTP/1.0");
    const char *details = atomic_load(&linked)
        ? "<p>Cuenta vinculada. Ya puedes usar PartyLink en tu PS5.</p>" : guide;
    const char *body = account ? page : health ? "PartyLink listo\n" : "Ruta no disponible\n";
    const char *ending = "</main></html>";
    size_t length = strlen(body);
    if (account) length += strlen(details) + strlen(ending);

    char header[480];
    int n = snprintf(header, sizeof(header),
        "HTTP/1.1 %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nReferrer-Policy: no-referrer\r\n"
        "X-Content-Type-Options: nosniff\r\nContent-Security-Policy: default-src 'none'; "
        "style-src 'unsafe-inline'; frame-ancestors 'none'; form-action 'none'\r\n\r\n",
        (account || health) ? "200 OK" : "404 Not Found",
        account ? "text/html" : "text/plain", length);
    if (n <= 0 || (size_t)n >= sizeof(header) || send_all(fd, header, (size_t)n) ||
        send_all(fd, body, strlen(body))) return;
    if (account && !send_all(fd, details, strlen(details))) (void)send_all(fd, ending, strlen(ending));
}

static int lan_address(struct sockaddr_in *address) {
    const int probe = socket(AF_INET, SOCK_DGRAM, 0);
    if (probe < 0) return -1;
    // UDP connect selects the interface through the routing table. It sends no datagram.
    struct sockaddr_in route = {0};
    route.sin_family = AF_INET;
    route.sin_port = htons(443);
    route.sin_addr.s_addr = htonl(0x01010101);
    socklen_t len = sizeof(*address);
    int rc = connect(probe, (const struct sockaddr *)&route, sizeof(route));
    if (!rc) rc = getsockname(probe, (struct sockaddr *)address, &len);
    const int error = errno;
    close(probe);
    errno = error;
    if (rc) return -1;
    unsigned ip = ntohl(address->sin_addr.s_addr);
    if ((ip >> 24) == 10 || (ip >> 20) == 0xac1 ||
        (ip >> 16) == 0xc0a8 || (ip >> 16) == 0xa9fe) return 0;
    errno = EADDRNOTAVAIL;
    return -1;
}

static void fail(const char *event, int error) {
    plnk_event(event, error);
    atomic_store(&failure_step,event);
    atomic_store(&status,error ? -error : -EIO);
}

static int tls_send_socket(void *ctx,const unsigned char *data,size_t size) {
    const ssize_t sent=mobile_send(*(int *)ctx,data,size);
    return sent<0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)sent;
}
static int tls_recv_socket(void *ctx,unsigned char *data,size_t size) {
    const ssize_t n=mobile_recv(*(int *)ctx,data,size);
    return n<0 ? MBEDTLS_ERR_SSL_TIMEOUT : (int)n;
}
static void respond_tls(int fd,plnk_pair_tls *tls,const char *origin) {
#ifdef SO_NOSIGPIPE
    int yes=1;
    (void)mobile_option(fd,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
#endif
    const struct timeval timeout={1,0};
    if(mobile_option(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout)) ||
       mobile_option(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout)))return;
    plnk_pair_serve(tls,&fd,tls_send_socket,tls_recv_socket,origin,atomic_load(&linked));
}

static void *mobile_thread(void *unused) {
    (void)unused;
    struct sockaddr_in address = {0};
    if (lan_address(&address)) {
        fail("mobile_address", errno);
        return NULL;
    }
    mobile_socket_init();
    int fd = mobile_open();
    if (fd < 0) {
        fail("mobile_socket", errno);
        return NULL;
    }
    int reuse = 1;
    (void)mobile_option(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    int port = 8095;
    address.sin_port = htons(port);
    int rc = mobile_bind(fd, (const struct sockaddr *)&address, sizeof(address));
    if (rc && errno == EADDRINUSE) {
        address.sin_port = htons(++port);
        rc = mobile_bind(fd, (const struct sockaddr *)&address, sizeof(address));
    }
    const char *event = "mobile_bind";
    if (!rc) {
        event = "mobile_listen";
        rc = mobile_listen(fd, 4);
    }
    char ip[INET_ADDRSTRLEN];
    if (!rc && !inet_ntop(AF_INET, &address.sin_addr, ip, sizeof(ip))) {
        event = "mobile_address";
        rc = -1;
    }
    if (rc) {
        int error = errno;
        mobile_close(fd);
        fail(event, error);
        return NULL;
    }
    plnk_pair_tls tls;
    const int tls_result=plnk_pair_setup(&tls,(const unsigned char *)&address.sin_addr.s_addr);
    const int use_tls=tls_result==0;
    if(tls_result!=1)plnk_event("mobile_tls",tls_result);
    char origin[48];
    snprintf(origin,sizeof(origin),"%s://%s:%d",use_tls?"https":"http",ip,port);
    pthread_mutex_lock(&url_lock);
    snprintf(url,sizeof(url),"%s",origin);
    certificate_fingerprint[0]=0;
    if(use_tls)plnk_pair_fingerprint(&tls,certificate_fingerprint);
    atomic_store(&secure,use_tls);
    if(use_tls)plnk_pair_rotate();
    pthread_mutex_unlock(&url_lock);
    plnk_event("mobile_ready", port);
    atomic_store(&status, port);
    for (;;) {
        int client = mobile_accept(fd);
        if (client < 0) {
            if (errno == EINTR || errno == ECONNABORTED) continue;
            int error = errno;
            mobile_close(fd);
            atomic_store(&secure,0);
            plnk_pair_free(&tls);
            fail("mobile_accept", error);
            return NULL;
        }
        if(use_tls) respond_tls(client,&tls,origin);
        else respond(client);
        mobile_close(client);
    }
}

void plnk_mobile_tick(int is_linked, unsigned long long now_ms) {
    static unsigned long long retry_at;
    const int was_linked=atomic_exchange(&linked,!!is_linked);
    if(atomic_load(&secure) && !is_linked){
        if(was_linked)plnk_pair_reset();
        plnk_pair_rotate();
    }
    int current = atomic_load(&status);
    if (current > 0 || now_ms < retry_at) return;
    retry_at = now_ms + 8000;
    atomic_store(&status, 1);
    pthread_t thread;
    pthread_attr_t attributes;
    int rc = pthread_attr_init(&attributes);
    if (!rc) {
        rc = pthread_attr_setstacksize(&attributes, 256u * 1024u);
        if (!rc) rc = pthread_create(&thread, &attributes, mobile_thread, NULL);
        pthread_attr_destroy(&attributes);
    }
    if (rc) fail("mobile_thread", rc);
    else pthread_detach(thread);
}

const char *plnk_mobile_stage(void) {
    const char *event = atomic_load(&failure_step);
    return event ? event + sizeof("mobile_") - 1 : "";
}

int plnk_mobile_status(void) {
    return atomic_load(&status);
}

void plnk_mobile_url(char *out, size_t size) {
    pthread_mutex_lock(&url_lock);
    if(plnk_mobile_status()>=8095) snprintf(out,size,"%s/cuenta",url);
    else if(size)out[0]=0;
    pthread_mutex_unlock(&url_lock);
}

int plnk_mobile_is_secure(void) { return atomic_load(&secure); }
unsigned plnk_mobile_revision(void) { return plnk_pair_revision(); }
void plnk_mobile_qr_url(char *out,size_t size) {
    pthread_mutex_lock(&url_lock);
    if(plnk_mobile_status()<8095) { if(size)out[0]=0; }
    else if(atomic_load(&secure)) plnk_pair_address(out,size,url);
    else snprintf(out,size,"%s/cuenta",url);
    pthread_mutex_unlock(&url_lock);
}
void plnk_mobile_fingerprint(char *out,size_t cap){
    pthread_mutex_lock(&url_lock);
    snprintf(out,cap,"%s",certificate_fingerprint);
    pthread_mutex_unlock(&url_lock);
}
#endif
