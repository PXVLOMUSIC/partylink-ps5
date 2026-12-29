#include "ps5_audio.h"
#include "net_log.h"

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* --- Declaraciones de Sony (enlazadas dinámicamente vía stubs del SDK) --- */
int sceUserServiceInitialize(void *settings);
int sceUserServiceGetLoginUserIdList(int32_t ids[4]);
int sceUserServiceGetInitialUser(int32_t *user_id);
int sceUserServiceGetForegroundUser(int32_t *user_id);

int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user_id, int32_t type, int32_t index,
                    uint32_t len, uint32_t freq, uint32_t param);
int sceAudioOutOutput(int32_t handle, const void *ptr);
int sceAudioOutSetVolume(int32_t handle, uint32_t flag, int32_t *vol);
int sceAudioOutClose(int32_t handle);

int32_t sceKernelLoadStartModule(const char *path, size_t args,
                                 const void *argp, uint32_t flags,
                                 void *opt, int *res);
int sceKernelDlsym(int32_t handle, const char *symbol, void **addrp);

/* --- Carga dinámica de libSceAudioIn.sprx --- */
typedef int (*fn_audio_in_init_t)(void);
typedef int (*fn_audio_in_open_t)(int32_t user_id, int32_t type, int32_t index,
                                  uint32_t len, uint32_t freq, uint32_t param);
typedef int (*fn_audio_in_input_t)(int32_t handle, void *ptr);
typedef int (*fn_audio_in_close_t)(int32_t handle);

typedef struct {
    void *dl_handle;
    int32_t k_handle;
    fn_audio_in_init_t init;
    fn_audio_in_open_t open;
    fn_audio_in_input_t input;
    fn_audio_in_close_t close;
} audio_in_api_t;

#define OUT_RATE           48000u
#define OUT_GRAIN          512u   /* 10.67 ms @ 48 kHz (múltiplo de 256) */
#define RING_CAP           8192u  /* ~170.7 ms @ 48 kHz (potencia de 2) */
#define RING_MASK          (RING_CAP - 1u)
#define RING_TRIM_LIMIT    2400u  /* 50 ms máx. en cola */
#define RING_TRIM_TARGET   960u   /* 20 ms tras recorte */
#define AUDIO_THREAD_STACK (128u * 1024u)
#define HW_MUTE_SAMPLES    (48000u * 2u + 24000u) /* ~2.5 s @ 48 kHz */

static volatile int g_running = 0;
static float g_gain = 0.85f;

static pthread_t g_spk_thread;
static pthread_t g_mic_thread;
static int g_spk_started = 0;
static int g_mic_started = 0;

static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t g_ring[RING_CAP];
static uint32_t g_rpos = 0;
static uint32_t g_wpos = 0;

static pthread_mutex_t g_stats_lock = PTHREAD_MUTEX_INITIALIZER;
static ps5_audio_stats_t g_stats;

static volatile uint32_t g_chime_left = 0;
static uint32_t g_chime_pos = 0;
static const uint32_t g_chime_total = 11520u; /* 240 ms @ 48 kHz */

static int resolve_audio_in_dl(void *h, audio_in_api_t *api) {
    api->init  = (fn_audio_in_init_t)dlsym(h, "sceAudioInInit");
    api->open  = (fn_audio_in_open_t)dlsym(h, "sceAudioInOpen");
    api->input = (fn_audio_in_input_t)dlsym(h, "sceAudioInInput");
    api->close = (fn_audio_in_close_t)dlsym(h, "sceAudioInClose");
    return (api->init && api->open && api->input && api->close) ? 0 : -1;
}

static int load_audio_in_api(audio_in_api_t *api) {
    memset(api, 0, sizeof(*api));
    api->k_handle = -1;

    const char *paths[2] = {
        "libSceAudioIn.sprx",
        "/system/common/lib/libSceAudioIn.sprx"
    };

    for (int i = 0; i < 2; ++i) {
        void *h = dlopen(paths[i], RTLD_LAZY);
        if (h != NULL) {
            if (resolve_audio_in_dl(h, api) == 0) {
                api->dl_handle = h;
                net_log_printf("[audio] libSceAudioIn cargada via dlopen('%s')", paths[i]);
                return 0;
            }
            net_log_printf("[audio] dlsym incompleto en '%s': %s",
                           paths[i], dlerror() ? dlerror() : "unknown");
            dlclose(h);
        } else {
            net_log_printf("[audio] dlopen('%s') fallo: %s",
                           paths[i], dlerror() ? dlerror() : "unknown");
        }
    }

    int32_t mod = sceKernelLoadStartModule("/system/common/lib/libSceAudioIn.sprx",
                                           0, NULL, 0, NULL, NULL);
    if (mod >= 0) {
        void *p_init = NULL, *p_open = NULL, *p_input = NULL, *p_close = NULL;
        int r1 = sceKernelDlsym(mod, "sceAudioInInit", &p_init);
        int r2 = sceKernelDlsym(mod, "sceAudioInOpen", &p_open);
        int r3 = sceKernelDlsym(mod, "sceAudioInInput", &p_input);
        int r4 = sceKernelDlsym(mod, "sceAudioInClose", &p_close);
        if (r1 == 0 && r2 == 0 && r3 == 0 && r4 == 0 &&
            p_init && p_open && p_input && p_close) {
            api->k_handle = mod;
            api->init  = (fn_audio_in_init_t)p_init;
            api->open  = (fn_audio_in_open_t)p_open;
            api->input = (fn_audio_in_input_t)p_input;
            api->close = (fn_audio_in_close_t)p_close;
            net_log_printf("[audio] libSceAudioIn cargada via sceKernelLoadStartModule (mod=0x%x)",
                           (unsigned)mod);
            return 0;
        }
        net_log_printf("[audio] sceKernelDlsym fallo: r=(0x%x,0x%x,0x%x,0x%x)",
                       (unsigned)r1, (unsigned)r2, (unsigned)r3, (unsigned)r4);
    } else {
        net_log_printf("[audio] sceKernelLoadStartModule fallo: 0x%08x", (unsigned)mod);
    }

    return -1;
}

static int32_t resolve_ps5_user_id(void) {
    int32_t ids[4] = { -1, -1, -1, -1 };
    if (sceUserServiceGetLoginUserIdList(ids) == 0) {
        for (int i = 0; i < 4; ++i) {
            if (ids[i] != -1 && ids[i] != 0) {
                return ids[i];
            }
        }
    }
    int32_t uid = 0xff;
    if (sceUserServiceGetInitialUser(&uid) == 0 && uid != -1) {
        return uid;
    }
    if (sceUserServiceGetForegroundUser(&uid) == 0 && uid != -1) {
        return uid;
    }
    return 0xff;
}

static inline int16_t soft_clip_i16(int32_t x) {
    if (x > 24000) {
        int32_t over = x - 24000;
        x = 24000 + (over * 8767) / (over + 8767);
    } else if (x < -24000) {
        int32_t over = -24000 - x;
        x = -24000 - (over * 8767) / (over + 8767);
    }
    if (x > 32767) return 32767;
    if (x < -32768) return -32768;
    return (int16_t)x;
}

static void ring_push(const int16_t *samples, uint32_t count) {
    uint64_t trims_added = 0;
    pthread_mutex_lock(&g_ring_lock);

    uint32_t queued = g_wpos - g_rpos;
    if (queued > RING_TRIM_LIMIT) {
        g_rpos = g_wpos - RING_TRIM_TARGET;
        trims_added = 1;
    }

    for (uint32_t i = 0; i < count; ++i) {
        g_ring[(g_wpos + i) & RING_MASK] = samples[i];
    }
    g_wpos += count;

    uint32_t q_after = g_wpos - g_rpos;
    pthread_mutex_unlock(&g_ring_lock);

    pthread_mutex_lock(&g_stats_lock);
    g_stats.trims += trims_added;
    g_stats.ring_queued_ms = (q_after * 1000u) / OUT_RATE;
    pthread_mutex_unlock(&g_stats_lock);
}

static uint32_t ring_pop(int16_t *out, uint32_t count) {
    pthread_mutex_lock(&g_ring_lock);
    uint32_t avail = g_wpos - g_rpos;
    uint32_t take = (avail < count) ? avail : count;
    for (uint32_t i = 0; i < take; ++i) {
        out[i] = g_ring[(g_rpos + i) & RING_MASK];
    }
    g_rpos += take;
    uint32_t q_after = g_wpos - g_rpos;
    pthread_mutex_unlock(&g_ring_lock);

    if (take < count) {
        memset(out + take, 0, (count - take) * sizeof(int16_t));
    }

    pthread_mutex_lock(&g_stats_lock);
    g_stats.ring_queued_ms = (q_after * 1000u) / OUT_RATE;
    if (take < count) {
        g_stats.underruns++;
    }
    pthread_mutex_unlock(&g_stats_lock);

    return take;
}

static void add_chime_48k(int32_t *mix, uint32_t count) {
    if (g_chime_left == 0) {
        return;
    }
    const double two_pi = 6.28318530717958647692;
    const uint32_t split = 4800u; /* 100 ms 880 Hz + 140 ms 1320 Hz */
    const uint32_t fade  = 480u;  /* 10 ms fade in/out */

    for (uint32_t i = 0; i < count && g_chime_left > 0; ++i) {
        uint32_t p = g_chime_pos++;
        g_chime_left--;
        double freq = (p < split) ? 880.0 : 1320.0;
        double env = 1.0;
        if (p < fade) {
            env = (double)p / (double)fade;
        } else if (p > g_chime_total - fade) {
            env = (double)(g_chime_total - p) / (double)fade;
        }
        double s = sin(two_pi * freq * ((double)p / (double)OUT_RATE)) * 4000.0 * env;
        mix[i] += (int32_t)s;
    }
}

static void *speaker_thread_main(void *arg) {
    (void)arg;
    int16_t mono[OUT_GRAIN];
    int32_t mix[OUT_GRAIN];
    int16_t stereo[OUT_GRAIN * 2u];

    int init_rc = sceAudioOutInit();
    net_log_printf("[audio] sceAudioOutInit rc=0x%08x", (unsigned)init_rc);

    int32_t handle = -1;
    int32_t port_type = -1;
    int logged_fail = 0;

    while (g_running) {
        if (handle < 0) {
            int32_t uid = resolve_ps5_user_id();
            const int32_t uids[2] = { uid, 0xff };
            const int32_t types[3] = { 2 /* VOICE */, 1 /* BGM */, 0 /* MAIN */ };

            for (int ui = 0; ui < 2 && handle < 0; ++ui) {
                if (ui == 1 && uids[0] == 0xff) {
                    break;
                }
                for (int ti = 0; ti < 3 && handle < 0; ++ti) {
                    int h = sceAudioOutOpen(uids[ui], types[ti], 0,
                                            OUT_GRAIN, OUT_RATE, 1u /* S16_STEREO */);
                    if (h >= 0) {
                        handle = h;
                        port_type = types[ti];
                        int32_t vol[8];
                        for (int c = 0; c < 8; ++c) {
                            vol[c] = 0x8000; /* 0 dB */
                        }
                        int vrc = sceAudioOutSetVolume(handle, 0xffu, vol);
                        net_log_printf("[audio] out abierta handle=%d type=%d user=0x%08x vol_rc=0x%08x",
                                       handle, port_type, (unsigned)uids[ui], (unsigned)vrc);
                        pthread_mutex_lock(&g_stats_lock);
                        g_stats.user_id = uids[ui];
                        pthread_mutex_unlock(&g_stats_lock);
                    } else if (!logged_fail) {
                        net_log_printf("[audio] out fallo user=0x%08x type=%d rc=0x%08x",
                                       (unsigned)uids[ui], types[ti], (unsigned)h);
                    }
                }
            }

            pthread_mutex_lock(&g_stats_lock);
            g_stats.out_handle = handle;
            g_stats.out_port_type = port_type;
            pthread_mutex_unlock(&g_stats_lock);

            if (handle < 0) {
                logged_fail = 1;
                usleep(500000u);
                continue;
            }
            logged_fail = 0;
        }

        ring_pop(mono, OUT_GRAIN);

        for (uint32_t i = 0; i < OUT_GRAIN; ++i) {
            mix[i] = (int32_t)((float)mono[i] * g_gain);
        }
        add_chime_48k(mix, OUT_GRAIN);

        for (uint32_t i = 0; i < OUT_GRAIN; ++i) {
            int16_t s = soft_clip_i16(mix[i]);
            stereo[2u * i + 0u] = s;
            stereo[2u * i + 1u] = s;
        }

        int rc = sceAudioOutOutput(handle, stereo);
        if (rc < 0) {
            net_log_printf("[audio] sceAudioOutOutput error rc=0x%08x; reabriendo", (unsigned)rc);
            (void)sceAudioOutClose(handle);
            handle = -1;
            port_type = -1;
            pthread_mutex_lock(&g_stats_lock);
            g_stats.out_handle = -1;
            g_stats.out_port_type = -1;
            pthread_mutex_unlock(&g_stats_lock);
            usleep(500000u);
            continue;
        }

        pthread_mutex_lock(&g_stats_lock);
        g_stats.out_frames++;
        pthread_mutex_unlock(&g_stats_lock);
    }

    if (handle >= 0) {
        (void)sceAudioOutClose(handle);
    }
    pthread_mutex_lock(&g_stats_lock);
    g_stats.out_handle = -1;
    g_stats.out_port_type = -1;
    pthread_mutex_unlock(&g_stats_lock);
    return NULL;
}

static void *mic_thread_main(void *arg) {
    (void)arg;
    audio_in_api_t api;
    if (load_audio_in_api(&api) != 0) {
        net_log_printf("[audio] ERROR: no se pudo cargar libSceAudioIn.sprx; solo salida activa");
        return NULL;
    }

    int init_rc = api.init();
    net_log_printf("[audio] sceAudioInInit rc=0x%08x", (unsigned)init_rc);

    typedef struct {
        uint32_t rate;
        uint32_t grain;
    } in_profile_t;

    const in_profile_t profiles[3] = {
        { 48000u, 512u },
        { 48000u, 768u },
        { 16000u, 256u }
    };

    int16_t raw_buf[768];
    int16_t up_buf[768];
    int16_t prev_sample = 0;

    int32_t handle = -1;
    uint32_t in_rate = 0;
    uint32_t in_grain = 0;
    int logged_fail = 0;
    uint32_t zero_samples = 0;

    while (g_running) {
        if (handle < 0) {
            int32_t uid = resolve_ps5_user_id();
            const int32_t uids[2] = { uid, 0xff };

            for (int ui = 0; ui < 2 && handle < 0; ++ui) {
                if (ui == 1 && uids[0] == 0xff) {
                    break;
                }
                for (int pi = 0; pi < 3 && handle < 0; ++pi) {
                    int h = api.open(uids[ui], 0 /* VOICE_CHAT */, 0,
                                     profiles[pi].grain, profiles[pi].rate, 0u /* S16_MONO */);
                    if (h >= 0) {
                        handle = h;
                        in_rate = profiles[pi].rate;
                        in_grain = profiles[pi].grain;
                        zero_samples = 0;
                        prev_sample = 0;
                        net_log_printf("[audio] mic abierto handle=%d rate=%u grain=%u user=0x%08x",
                                       handle, in_rate, in_grain, (unsigned)uids[ui]);
                    } else if (!logged_fail) {
                        net_log_printf("[audio] mic fallo user=0x%08x rate=%u grain=%u rc=0x%08x",
                                       (unsigned)uids[ui], profiles[pi].rate,
                                       profiles[pi].grain, (unsigned)h);
                    }
                }
            }

            pthread_mutex_lock(&g_stats_lock);
            g_stats.in_handle = handle;
            g_stats.in_rate = in_rate;
            g_stats.in_grain = in_grain;
            pthread_mutex_unlock(&g_stats_lock);

            if (handle < 0) {
                logged_fail = 1;
                usleep(500000u);
                continue;
            }
            logged_fail = 0;
        }

        int rc = api.input(handle, raw_buf);
        if (rc < 0) {
            net_log_printf("[audio] sceAudioInInput error rc=0x%08x; reabriendo", (unsigned)rc);
            (void)api.close(handle);
            handle = -1;
            in_rate = 0;
            in_grain = 0;
            pthread_mutex_lock(&g_stats_lock);
            g_stats.in_handle = -1;
            g_stats.in_rate = 0;
            g_stats.in_grain = 0;
            pthread_mutex_unlock(&g_stats_lock);
            usleep(500000u);
            continue;
        }

        int32_t peak = 0;
        double sum_sq = 0.0;
        for (uint32_t i = 0; i < in_grain; ++i) {
            int32_t v = raw_buf[i];
            int32_t a = (v < 0) ? -v : v;
            if (a > peak) {
                peak = a;
            }
            sum_sq += (double)v * (double)v;
        }

        float rms = (float)sqrt(sum_sq / (double)in_grain);
        float rms_db = (rms > 1.0f) ? (20.0f * log10f(rms / 32768.0f)) : -96.0f;

        if (peak == 0) {
            uint32_t eq48 = (in_rate == 16000u) ? (in_grain * 3u) : in_grain;
            if (zero_samples < HW_MUTE_SAMPLES) {
                zero_samples += eq48;
            }
        } else {
            zero_samples = 0;
        }
        int hw_muted = (zero_samples >= HW_MUTE_SAMPLES) ? 1 : 0;

        pthread_mutex_lock(&g_stats_lock);
        g_stats.in_frames++;
        g_stats.mic_peak = peak;
        g_stats.mic_rms_db = rms_db;
        g_stats.hw_muted = hw_muted;
        pthread_mutex_unlock(&g_stats_lock);

        if (in_rate == 48000u) {
            ring_push(raw_buf, in_grain);
        } else {
            int32_t prev = prev_sample;
            for (uint32_t i = 0; i < in_grain; ++i) {
                int32_t cur = raw_buf[i];
                up_buf[3u * i + 0u] = (int16_t)((2 * prev + cur) / 3);
                up_buf[3u * i + 1u] = (int16_t)((prev + 2 * cur) / 3);
                up_buf[3u * i + 2u] = (int16_t)cur;
                prev = cur;
            }
            prev_sample = (int16_t)prev;
            ring_push(up_buf, in_grain * 3u);
        }
    }

    if (handle >= 0) {
        (void)api.close(handle);
    }
    if (api.dl_handle != NULL) {
        dlclose(api.dl_handle);
    }
    pthread_mutex_lock(&g_stats_lock);
    g_stats.in_handle = -1;
    g_stats.in_rate = 0;
    g_stats.in_grain = 0;
    pthread_mutex_unlock(&g_stats_lock);
    return NULL;
}

int ps5_audio_start_loopback(float gain) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 2.0f) gain = 2.0f;
    g_gain = gain;

    int us_rc = sceUserServiceInitialize(NULL);
    net_log_printf("[audio] sceUserServiceInitialize rc=0x%08x", (unsigned)us_rc);

    pthread_mutex_lock(&g_ring_lock);
    g_rpos = 0;
    g_wpos = 0;
    memset(g_ring, 0, sizeof(g_ring));
    pthread_mutex_unlock(&g_ring_lock);

    pthread_mutex_lock(&g_stats_lock);
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.out_handle = -1;
    g_stats.out_port_type = -1;
    g_stats.in_handle = -1;
    g_stats.user_id = 0xff;
    g_stats.mic_rms_db = -96.0f;
    pthread_mutex_unlock(&g_stats_lock);

    g_running = 1;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, AUDIO_THREAD_STACK);

    if (pthread_create(&g_spk_thread, &attr, speaker_thread_main, NULL) == 0) {
        g_spk_started = 1;
    } else {
        net_log_printf("[audio] ERROR creando hilo de salida");
    }

    if (pthread_create(&g_mic_thread, &attr, mic_thread_main, NULL) == 0) {
        g_mic_started = 1;
    } else {
        net_log_printf("[audio] ERROR creando hilo de microfono");
    }

    pthread_attr_destroy(&attr);
    return (g_spk_started && g_mic_started) ? 0 : -1;
}

void ps5_audio_trigger_chime(void) {
    g_chime_pos = 0;
    g_chime_left = g_chime_total;
}

void ps5_audio_trigger_sfx(int kind) {
    (void)kind;
    ps5_audio_trigger_chime();
}

void ps5_audio_set_sfx_enabled(int enabled) {
    (void)enabled;
}

void ps5_audio_get_stats(ps5_audio_stats_t *out) {
    if (!out) {
        return;
    }
    pthread_mutex_lock(&g_stats_lock);
    *out = g_stats;
    pthread_mutex_unlock(&g_stats_lock);
}

void ps5_audio_stop(void) {
    g_running = 0;
    if (g_mic_started) {
        pthread_join(g_mic_thread, NULL);
        g_mic_started = 0;
    }
    if (g_spk_started) {
        pthread_join(g_spk_thread, NULL);
        g_spk_started = 0;
    }
}
