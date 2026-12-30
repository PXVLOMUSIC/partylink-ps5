#include "http_local.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifndef PLNK_DAEMON_PORT
#define PLNK_DAEMON_PORT 8095
#endif

static int send_all(int fd, const char *data, size_t len) {
    while (len) {
        ssize_t n = send(fd, data, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

// Local daemon always sends a length. Never accept a timeout as a complete reply.
static int complete(const char *raw, const char *end, size_t bytes) {
    const char *cl = strstr(raw, "\r\nContent-Length: ");
    if (!cl || cl >= end) return 0;
    cl += strlen("\r\nContent-Length: ");
    char *tail = NULL;
    unsigned long size = strtoul(cl, &tail, 10);
    return tail != cl && tail <= end && *tail == '\r' && size == bytes;
}

#ifdef PLNK_EMBEDDED
int plnk_internal_active(void);
int plnk_internal_open(int seconds);
#endif

static int g_backend_mode = 0; /* 0=auto-probe, 1=background daemon :8095, 2=embedded fallback */

int plnk_daemon_active(void) {
    return g_backend_mode == 1;
}

static int connect_tcp_port(uint16_t port, int connect_ms, int io_sec) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval tv = { io_sec, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int fl = fcntl(fd, F_GETFL, 0);
    int nb = (fl >= 0 && fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0);
    int crc = connect(fd, (const struct sockaddr *)&sa, sizeof(sa));
    if (crc != 0) {
        if (nb && errno == EINPROGRESS) {
            struct pollfd pfd = { fd, POLLOUT, 0 };
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (poll(&pfd, 1, connect_ms) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
                close(fd);
                return -1;
            }
        } else {
            close(fd);
            return -1;
        }
    }
    if (nb) (void)fcntl(fd, F_SETFL, fl);
    return fd;
}

static int try_autolaunch_daemon(void) {
    /* 1. Already running? */
    int probe = connect_tcp_port(PLNK_DAEMON_PORT, 200, 2);
    if (probe >= 0) {
        close(probe);
        return 1;
    }
    /* 2. Auto-send bundled /app0/assets/partylink.elf to local elfldr (127.0.0.1:9021) */
    int efd = open("/app0/assets/partylink.elf", O_RDONLY);
    if (efd < 0) return 0;

    int lfd = connect_tcp_port(9021u, 450, 5);
    if (lfd < 0) {
        close(efd);
        return 0;
    }
    char buf[16384];
    int send_ok = 1;
    for (;;) {
        ssize_t r = read(efd, buf, sizeof(buf));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            if (r < 0) send_ok = 0;
            break;
        }
        if (send_all(lfd, buf, (size_t)r) != 0) {
            send_ok = 0;
            break;
        }
    }
    close(efd);
    close(lfd);
    if (!send_ok) return 0;

    /* 3. Wait up to 3.0s for partylink.elf to bind 127.0.0.1:8095 */
    for (int i = 0; i < 30; ++i) {
        usleep(100000u);
        int fd = connect_tcp_port(PLNK_DAEMON_PORT, 150, 2);
        if (fd >= 0) {
            close(fd);
            return 1;
        }
    }
    return 0;
}

static int connect_local(int timeout_sec) {
    if (g_backend_mode == 0) {
        g_backend_mode = try_autolaunch_daemon() ? 1 : 2;
    }
    if (g_backend_mode == 1) {
        int fd = connect_tcp_port(PLNK_DAEMON_PORT, 1500, timeout_sec);
        if (fd >= 0) return fd;
#ifdef PLNK_EMBEDDED
        /* If external daemon stopped unexpectedly, try relaunching once or fall back */
        if (try_autolaunch_daemon()) {
            fd = connect_tcp_port(PLNK_DAEMON_PORT, 1500, timeout_sec);
            if (fd >= 0) return fd;
        }
        g_backend_mode = 2;
#else
        return -1;
#endif
    }
#ifdef PLNK_EMBEDDED
    return plnk_internal_open(timeout_sec);
#else
    return connect_tcp_port(PLNK_DAEMON_PORT, 1500, timeout_sec);
#endif
}

static char *find_hdr_end(char *buf, size_t len) {
    if (len < 4) return NULL;
    for (size_t i = 0; i + 3 < len; ++i) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n')
            return buf + i;
    }
    return NULL;
}

static int http_req(const char *method, const char *path, const char *body, char *out, size_t cap) {
    if (!method || !path || !out || cap < 2) return -1;
    out[0] = '\0';

    int tmo = (!strncmp(path, "/api/psn/clip_stream/", 21) || !strncmp(path, "/api/psn/voice/", 15)) ? 15 :
              (!strncmp(path, "/api/update/check", 17) ? 25 : 6);
    int fd = connect_local(tmo);
    if (fd < 0) return -1;

    size_t blen = body ? strlen(body) : 0;
    char req[1024];
    int hlen = snprintf(req, sizeof(req),
                        "%s %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%d\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n",
                        method, path, PLNK_DAEMON_PORT, blen);
    if (hlen <= 0 || (size_t)hlen >= sizeof(req)) { close(fd); return -1; }
    if (send_all(fd, req, (size_t)hlen) < 0) { close(fd); return -1; }
    if (blen > 0 && send_all(fd, body, blen) < 0) { close(fd); return -1; }

    size_t raw_cap = cap + 1024u;
    if (raw_cap > 131072u) raw_cap = 131072u;
    char *raw = (char *)malloc(raw_cap);
    if (!raw) { close(fd); return -7; }
    size_t total = 0;
    while (total < raw_cap - 1u) {
        ssize_t r = recv(fd, raw + total, raw_cap - 1u - total, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        total += (size_t)r;
    }
    raw[total] = '\0';
    close(fd);

    char *hdr_end = find_hdr_end(raw, total);
    if (!hdr_end) { free(raw); return -1; }
    size_t hdr_bytes = (size_t)(hdr_end - raw) + 4u;
    if (hdr_bytes > total) { free(raw); return -1; }
    size_t copy_len = total - hdr_bytes;
    if (!complete(raw, hdr_end, copy_len) || copy_len >= cap || !copy_len) { free(raw); return -6; }
    memcpy(out, raw + hdr_bytes, copy_len);
    out[copy_len] = '\0';
    int bad_status = (strncmp(raw, "HTTP/1.", 7) || raw[8] != ' ' || raw[9] != '2');
    free(raw);
    if (bad_status) return -5;
    if (!strncmp(out, "{\"ok\":false", 11)) return -8;
    return 0;
}

int plnk_http_get_bin(const char *path, unsigned char *out, size_t cap, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !out || cap < 16) return -1;

    int fd = connect_local(8);
    if (fd < 0) return -1;

    char req[1024];
    int hlen = snprintf(req, sizeof(req),
                        "GET %s HTTP/1.1\r\n"
                        "Host: 127.0.0.1:%d\r\n"
                        "Connection: close\r\n\r\n",
                        path, PLNK_DAEMON_PORT);
    if (hlen <= 0 || (size_t)hlen >= sizeof(req)) { close(fd); return -2; }
    if (send_all(fd, req, (size_t)hlen) < 0) { close(fd); return -2; }

    size_t raw_cap = cap + 4096u;
    unsigned char *raw = (unsigned char *)malloc(raw_cap);
    if (!raw) { close(fd); return -7; }
    size_t total = 0;
    while (total < raw_cap - 1u) {
        ssize_t r = recv(fd, raw + total, raw_cap - 1u - total, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        total += (size_t)r;
    }
    raw[total] = '\0';
    close(fd);

    char *hdr_end = find_hdr_end((char *)raw, total);
    if (!hdr_end) { free(raw); return -3; }
    if (strncmp((const char *)raw, "HTTP/1.", 7) != 0) { free(raw); return -4; }
    const char *sp = strchr((const char *)raw, ' ');
    int status = sp ? atoi(sp + 1) : 0;
    if (status != 200) { free(raw); return status > 0 ? -status : -5; }
    size_t hdr_bytes = (size_t)((unsigned char *)hdr_end - raw) + 4u;
    if (hdr_bytes >= total) { free(raw); return -6; }
    size_t body_len = total - hdr_bytes;
    if (body_len > cap || !complete((const char *)raw, hdr_end, body_len)) { free(raw); return -6; }
    memcpy(out, raw + hdr_bytes, body_len);
    free(raw);
    if (out_len) *out_len = body_len;
    return 0;
}

int plnk_http_get(const char *path, char *out, size_t cap) {
    return http_req("GET", path, NULL, out, cap);
}

int plnk_http_post(const char *path, const char *json_body, char *out, size_t cap) {
    int rc = http_req("POST", path, json_body ? json_body : "{}", out, cap);
    if (rc) return rc;
    return !strncmp(out, "{\"ok\":true", 10) && (out[10] == ',' || out[10] == '}') ? 0 : -8;
}


// Single UI-thread transfer. Bound the amount of work per frame.
// Large video clips use a dedicated static BSS buffer (0 bytes on disk, 0 libc heap pressure, 0 reallocs).
#define PLNK_CLIP_BUF_CAP (16u * 1024u * 1024u)
static unsigned char g_clip_buf[PLNK_CLIP_BUF_CAP + 4096u];
static struct {
    int fd;
    char path[512],request[640];
    size_t sent,total,limit,header,capacity,expected;
    time_t started;
    unsigned char *data;
    int is_static;
} media={.fd=-1};
static char media_last_diag[64]="";

int plnk_media_diag(char *out, size_t cap) {
    if(!out || cap<2) return 0;
    snprintf(out,cap,"%s",media_last_diag);
    return 1;
}

void plnk_media_free(void *ptr) {
    if (!ptr || ptr == g_clip_buf) return;
    free(ptr);
}

void plnk_cancel_media(void) {
    if(media.fd>=0) close(media.fd);
    if (media.data && !media.is_static) free(media.data);
    memset(&media,0,sizeof(media));media.fd=-1;
}
int plnk_media_step(const char *path,size_t limit,unsigned char **result,size_t *bytes) {
    if(!path || !result || !bytes || !limit || limit>32u*1024*1024 ||
       strlen(path)>=sizeof(media.path) || strpbrk(path,"\r\n ")) return -1;
    *result=NULL;*bytes=0;
    int failure=-1;
    int step=0, last_err=0, last_status=0;
    if(strcmp(path,media.path) || limit!=media.limit) {
        plnk_cancel_media();
        int internal=0;
#ifdef PLNK_EMBEDDED
        if (g_backend_mode == 0) g_backend_mode = try_autolaunch_daemon() ? 1 : 2;
        internal = (g_backend_mode != 1);
        if(internal) media.fd=plnk_internal_open(8);
        else
#endif
        media.fd=socket(AF_INET,SOCK_STREAM,0);
        if(media.fd<0) {step=1;last_err=errno;goto fail;}
        int is_clip = (strncmp(path, "/api/psn/clip/", 14) == 0);
        struct timeval mtv={is_clip ? 75 : 45, 0};
        (void)setsockopt(media.fd,SOL_SOCKET,SO_RCVTIMEO,&mtv,sizeof(mtv));
        (void)setsockopt(media.fd,SOL_SOCKET,SO_SNDTIMEO,&mtv,sizeof(mtv));
        int flags=fcntl(media.fd,F_GETFL,0);
        if(flags>=0) {
            /* Best-effort O_NONBLOCK; PS5 FW 14.00 BigApp sandbox can return EACCES on fcntl. */
            (void)fcntl(media.fd,F_SETFL,flags|O_NONBLOCK);
        }
        struct sockaddr_in sa={0};sa.sin_family=AF_INET;
        sa.sin_port=htons(PLNK_DAEMON_PORT);sa.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if(!internal && connect(media.fd,(struct sockaddr*)&sa,sizeof(sa)) && errno!=EINPROGRESS) {step=3;last_err=errno;goto fail;}
        strcpy(media.path,path);media.limit=limit;media.started=time(NULL);
        snprintf(media.request,sizeof(media.request),"GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nConnection: close\r\n\r\n",path,PLNK_DAEMON_PORT);
        if (limit > 8u * 1024u * 1024u) {
            media.data = g_clip_buf;
            media.capacity = sizeof(g_clip_buf) - 1u;
            media.is_static = 1;
        } else {
            media.capacity=limit>61440?65536:limit+4096;
            media.data=malloc(media.capacity+1);
            media.is_static=0;
            if(!media.data) {step=4;last_err=errno;goto fail;}
        }
    }
    int max_sec = (strncmp(media.path, "/api/psn/clip/", 14) == 0) ? 75 : 45;
    if(time(NULL)-media.started>=max_sec){step=5;failure=PLNK_MEDIA_TIMEOUT;goto fail;}
    if(media.sent<strlen(media.request)) {
        struct pollfd p={media.fd,POLLOUT,0};
        int state=poll(&p,1,0);
        if(!state) return 0;
        if(state<0 || !(p.revents&POLLOUT) || (p.revents&POLLERR)) {step=6;last_err=errno;goto fail;}
        ssize_t sent=send(media.fd,media.request+media.sent,strlen(media.request)-media.sent,MSG_DONTWAIT);
        if(sent<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) return 0;
        if(sent<=0) {step=7;last_err=errno;goto fail;}
        media.sent+=(size_t)sent;
        return 0;
    }
    /* Drain up to 2 MB per frame so multi-MB video clips finish over localhost in ~50ms */
    size_t frame_budget = 2u * 1024u * 1024u;
    size_t frame_got = 0;
    for (;;) {
        if(media.total==media.capacity && !media.is_static && media.capacity<limit+4096) {
            size_t next=media.capacity*2;
            if(next>limit+4096) next=limit+4096;
            unsigned char *more=realloc(media.data,next+1);
            if(!more) {step=8; last_err=errno; goto fail;}
            media.data=more; media.capacity=next;
        }
        size_t n=media.capacity-media.total;
        if(n==0) {step=13;failure=PLNK_MEDIA_TOO_LARGE;goto fail;}
        if(n>262144) n=262144;
        ssize_t got=recv(media.fd,media.data+media.total,n,MSG_DONTWAIT);
        if(got<0 && (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)) return 0;
        if(got<0) {step=9;last_err=errno;goto fail;}
        media.total+=(size_t)got;
        frame_got+=(size_t)got;
        media.data[media.total]=0;
        char *raw=(char*)media.data;
        if(!media.header) {
            char *end=find_hdr_end(raw,media.total);
            if(!end) {if(!got || media.total>=4096) {step=10;last_err=(int)media.total;goto fail;}return 0;}
            media.header=(size_t)(end-raw)+4;
            if(media.header>4096 || strncmp(raw,"HTTP/1.1 ",9)) {step=11;goto fail;}
            const int status=atoi(raw+9);
            last_status=status;
            if(status!=200){
                step=12;
                if(status>=400 && status<=599)failure=PLNK_MEDIA_HTTP_BASE-status;
                goto fail;
            }
            const char *cl = strstr(raw, "\r\nContent-Length: ");
            if (cl && cl < end) {
                unsigned long clen = strtoul(cl + 18, NULL, 10);
                size_t cap_lim = media.is_static ? PLNK_CLIP_BUF_CAP : limit;
                if (clen > cap_lim) { step=13; failure=PLNK_MEDIA_TOO_LARGE; goto fail; }
                media.expected = (size_t)clen;
            }
        }
        size_t body=media.total-media.header;
        if(body > (media.is_static ? PLNK_CLIP_BUF_CAP : limit)){step=13;failure=PLNK_MEDIA_TOO_LARGE;goto fail;}
        if(!got || (media.expected > 0 && body >= media.expected)) {
            if(!body || !complete(raw,raw+media.header-4,body)) {step=14;last_err=(int)body;goto fail;}
            memmove(raw,raw+media.header,body);
            if (media.is_static) {
                *bytes = body;
                *result = g_clip_buf;
                media.data = NULL;
                media.is_static = 0;
            } else {
                unsigned char *compact=realloc(media.data,body);
                *bytes=body;*result=compact?compact:media.data;media.data=NULL;
            }
            media_last_diag[0]='\0';
            plnk_cancel_media();return 1;
        }
        if (frame_got >= frame_budget) return 0;
    }
fail:
    snprintf(media_last_diag,sizeof(media_last_diag),"s=%d e=%d st=%d tot=%zu",step,last_err,last_status,media.total);
    plnk_cancel_media();return failure;
}
