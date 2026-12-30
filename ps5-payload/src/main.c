#include "audio_cave_abi.h"
#include "net_log.h"
#include "ps5_audio.h"
#include "psn_api.h"
#include "psn_config.h"
#include "psn_web.h"
#include "psn_webrtc.h"
#include "psn_voice_fx.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CTRL_UDP_PORT 9098

static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_ctrl_stop = 0;
static int g_ctrl_fd = -1;

static void *shutdown_watchdog(void *arg) {
    (void)arg;
    for (int i = 0; i < 30; ++i) {
        usleep(100000u); /* 3.0s gracia maxima para cierre limpio */
    }
    ps5_audio_request_stop();
    net_log_printf("[partylink] WATCHDOG: cierre excedio 3s; forzando _exit(0)");
    _exit(0);
    return NULL;
}

static void *ctrl_udp_thread(void *arg) {
    (void)arg;
    while (!g_ctrl_stop && g_ctrl_fd >= 0) {
        char cmd[64];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t r = recvfrom(g_ctrl_fd, cmd, sizeof(cmd) - 1, MSG_DONTWAIT,
                             (struct sockaddr *)&from, &flen);
        if (r > 0) {
            cmd[r] = '\0';
            if (strncmp(cmd, "STOP", 4) == 0) {
                net_log_printf("[ctrl] Recibido STOP por UDP; cerrando");
                g_quit = 1;
                break;
            }
        }
        usleep(50000u);
    }
    return NULL;
}

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static void on_web_stop(void) {
    g_quit = 1;
}

static uint16_t parse_port(const char *env_val, uint16_t fallback) {
    if (env_val == NULL || env_val[0] == '\0') {
        return fallback;
    }
    char *end = NULL;
    long v = strtol(env_val, &end, 10);
    if (end == env_val || *end != '\0' || v <= 0 || v > 65535) {
        return fallback;
    }
    return (uint16_t)v;
}

static int parse_duration_sec(const char *env_val, int fallback) {
    if (env_val == NULL || env_val[0] == '\0') {
        return fallback;
    }
    char *end = NULL;
    long v = strtol(env_val, &end, 10);
    if (end == env_val || *end != '\0' || v < 0 || v > 86400) {
        return fallback;
    }
    return (int)v;
}

static int open_ctrl_udp(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        net_log_printf("[ctrl] socket() error: %s", strerror(errno));
        return -1;
    }
    int reuse = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        net_log_printf("[ctrl] bind(:%u) error: %s", (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    const char *log_host = getenv("PSN_LOG_HOST");
    uint16_t log_port = parse_port(getenv("PSN_LOG_PORT"), 9099);
    int run_sec = parse_duration_sec(getenv("PSN_RUN_SEC"), 0);

    if (net_log_init(log_host, log_port) != 0) {
        fprintf(stderr, "[partylink] Aviso: logger UDP inactivo, usando solo stdout\n");
    }

    psn_config_t cfg;
    (void)psn_config_load(&cfg);
    psn_webrtc_set_mic_gain(cfg.mic_gain_pct);
    psn_voice_fx_init();
    psn_api_init(&cfg);
    uint16_t web_port = parse_port(getenv("PSN_WEB_PORT"), cfg.web_port);

    net_log_printf("[partylink] Demonio nativo PS5 (pid=%d, run_sec=%d, web=:%u)",
                   (int)getpid(), run_sec, (unsigned)web_port);

    int ctrl_fd = open_ctrl_udp(CTRL_UDP_PORT);
    if (ctrl_fd >= 0) {
        net_log_printf("[ctrl] Escuchando STOP en UDP :%u", (unsigned)CTRL_UDP_PORT);
    }

    if (psn_web_start(web_port, on_web_stop) != 0) {
        net_log_printf("[partylink] No se pudo iniciar HTTP en :%u (consultar el error de socket, bind, listen o hilos)", (unsigned)web_port);
        if (ctrl_fd >= 0) close(ctrl_fd);
        net_log_close();
        return 0;
    }

    int audio_ok = 0;
    for (int tries = 0; tries < 5 && !g_quit; ++tries) {
        if (ps5_audio_start(cfg.audio_mode, cfg.volume_pct, cfg.muted, cfg.deafened) == 0) {
            audio_ok = 1;
            break;
        }
        sleep(2);
    }
    if (!audio_ok) {
        net_log_printf("[partylink] Audio no disponible. El servicio social sigue activo.");
        ps5_audio_stop();
    }

    if (cfg.refresh_token[0] != '\0') {
        (void)psn_api_refresh();
    }
    psn_api_start_monitor();

    g_ctrl_fd = ctrl_fd;
    pthread_t ctrl_tid;
    int ctrl_thr_ok = 0;
    if (ctrl_fd >= 0) {
        pthread_attr_t cattr;
        pthread_attr_init(&cattr);
        (void)pthread_attr_setstacksize(&cattr, 64u * 1024u);
        if (pthread_create(&ctrl_tid, &cattr, ctrl_udp_thread, NULL) == 0) {
            ctrl_thr_ok = 1;
        }
        pthread_attr_destroy(&cattr);
    }

    int ticks = 0;
    int max_ticks = (run_sec > 0) ? (run_sec * 10) : -1;

    while (!g_quit && (max_ticks < 0 || ticks < max_ticks)) {
        if (ticks > 0 && (ticks % 50) == 0) {
            ps5_audio_stats_t st;
            ps5_audio_get_stats(&st);
            net_log_printf(
                "[daemon t=%ds] mode=%d vol=%d%% mute=%d hwm=%d deaf=%d out(h=%d f=%llu) in(h=%d %uHz peak=%d)",
                ticks / 10, st.mode, st.volume_pct, st.muted, st.hw_muted, st.deafened,
                st.out_handle, (unsigned long long)st.out_frames,
                st.in_handle, st.in_rate, st.mic_peak);
        }

        usleep(100000u);
        ticks++;
    }

    /* Pedir parada de audio_cave de inmediato para evitar huerfanos en ScePartyDaemon */
    ps5_audio_request_stop();

    /* Watchdog de 3s para garantizar liberacion de :8095 incluso si un pthread_join se bloquea */
    pthread_t wd_tid;
    pthread_attr_t wattr;
    pthread_attr_init(&wattr);
    (void)pthread_attr_setstacksize(&wattr, 64u * 1024u);
    if (pthread_create(&wd_tid, &wattr, shutdown_watchdog, NULL) == 0) {
        (void)pthread_detach(wd_tid);
    }
    pthread_attr_destroy(&wattr);
    g_ctrl_stop = 1;

    psn_web_stop();
    ps5_audio_stop();
    psn_api_stop_monitor();
    psn_api_clip_stream_stop();
    psn_api_share_stop();
    psn_api_voice_disconnect();
    psn_voice_fx_shutdown();
    if (ctrl_thr_ok) {
        pthread_join(ctrl_tid, NULL);
    }
    if (ctrl_fd >= 0) {
        close(ctrl_fd);
        g_ctrl_fd = -1;
    }

    net_log_printf("[partylink] Demonio finalizado limpiamente");
    net_log_close();
    return 0;
}
