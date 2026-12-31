#include "net_log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static int g_log_sock = -1;
static struct sockaddr_in g_log_addr;

#define NET_LOG_RING_CAP 24576u
#define NET_LOG_ERR_FILE "/data/partylink/last_error.log"
#define NET_LOG_ERR_MAX  32768l
static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_log_ring[NET_LOG_RING_CAP];
static size_t g_ring_head = 0;
static size_t g_ring_len = 0;

static int is_important_log(const char *s) {
    if (!s) return 0;
    return strstr(s, "error") || strstr(s, "Error") || strstr(s, "ERROR") ||
           strstr(s, "fail") || strstr(s, "Fail") || strstr(s, "FAIL") ||
           strstr(s, "[share]") || strstr(s, "oauth") || strstr(s, "npsso") ||
           strstr(s, "bind(") || strstr(s, "timeout") || strstr(s, "status=4") ||
           strstr(s, "status=5") || strstr(s, "[ota]");
}

static void persist_error_line(const char *stamped, size_t slen) {
#ifndef PLNK_EMBEDDED
    struct stat st;
    const char *mode = "ab";
    if (stat(NET_LOG_ERR_FILE, &st) == 0 && st.st_size > NET_LOG_ERR_MAX) {
        mode = "wb";
    }
    FILE *f = fopen(NET_LOG_ERR_FILE, mode);
    if (f) {
        (void)fwrite(stamped, 1, slen, f);
        fclose(f);
    }
#else
    (void)stamped;
    (void)slen;
#endif
}

static void ring_append(const char *line, size_t len) {
    if (!line || len == 0) return;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    unsigned sec = (unsigned)(tv.tv_sec % 3600);
    unsigned ms = (unsigned)(tv.tv_usec / 1000);
    char stamped[544];
    int sn = snprintf(stamped, sizeof(stamped), "[%02u:%02u.%03u] %.*s%s",
                      sec / 60u, sec % 60u, ms,
                      (int)(len > 500u ? 500u : len), line,
                      (line[len - 1] == '\n') ? "" : "\n");
    if (sn <= 0) return;
    size_t slen = (size_t)sn;
    if (slen >= sizeof(stamped)) slen = sizeof(stamped) - 1;
    int save_disk = is_important_log(stamped);

    pthread_mutex_lock(&g_ring_lock);
    for (size_t i = 0; i < slen; ++i) {
        g_log_ring[g_ring_head] = stamped[i];
        g_ring_head = (g_ring_head + 1u) % NET_LOG_RING_CAP;
        if (g_ring_len < NET_LOG_RING_CAP) g_ring_len++;
    }
    if (save_disk) {
        persist_error_line(stamped, slen);
    }
    pthread_mutex_unlock(&g_ring_lock);
}

size_t net_log_copy_recent(char *out, size_t cap) {
    if (!out || cap < 2u) return 0;
    pthread_mutex_lock(&g_ring_lock);
    size_t avail = g_ring_len;
    size_t to_copy = (avail < cap - 1u) ? avail : (cap - 1u);
    size_t start = (g_ring_head + NET_LOG_RING_CAP - to_copy) % NET_LOG_RING_CAP;
    size_t first = NET_LOG_RING_CAP - start;
    if (first > to_copy) first = to_copy;
    memcpy(out, g_log_ring + start, first);
    if (to_copy > first) {
        memcpy(out + first, g_log_ring, to_copy - first);
    }
    out[to_copy] = '\0';
    pthread_mutex_unlock(&g_ring_lock);
    return to_copy;
}

int net_log_init(const char *target_ip, uint16_t port) {
    net_log_close();

    if (port == 0) {
        port = 9099;
    }

    const char *ip = (target_ip != NULL && target_ip[0] != '\0')
                         ? target_ip
                         : "255.255.255.255";

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        fprintf(stderr, "[net_log] socket() error: %s (errno=%d)\n",
                strerror(errno), errno);
        return -1;
    }

    if (strcmp(ip, "255.255.255.255") == 0) {
        int bcast = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast)) < 0) {
            fprintf(stderr, "[net_log] setsockopt(SO_BROADCAST) error: %s (errno=%d)\n",
                    strerror(errno), errno);
            close(fd);
            return -1;
        }
    }

    memset(&g_log_addr, 0, sizeof(g_log_addr));
    g_log_addr.sin_family = AF_INET;
    g_log_addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &g_log_addr.sin_addr) != 1) {
        fprintf(stderr, "[net_log] IP invalida '%s'\n", ip);
        close(fd);
        return -1;
    }

    g_log_sock = fd;
    return 0;
}

void net_log_printf(const char *fmt, ...) {
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n < 0) {
        return;
    }

    size_t len = (size_t)n;
    if (len >= sizeof(buf)) {
        len = sizeof(buf) - 1;
        buf[len] = '\0';
    }

    ring_append(buf, len);

    fputs(buf, stdout);
    if (len == 0 || buf[len - 1] != '\n') {
        fputc('\n', stdout);
    }
    fflush(stdout);

    if (g_log_sock >= 0 && len > 0) {
        ssize_t sent = sendto(g_log_sock, buf, len, MSG_DONTWAIT,
                              (const struct sockaddr *)&g_log_addr,
                              sizeof(g_log_addr));
        (void)sent; /* No bloquear ni abortar si la red local descarta UDP */
    }
}

void net_log_close(void) {
    if (g_log_sock >= 0) {
        close(g_log_sock);
        g_log_sock = -1;
    }
}
