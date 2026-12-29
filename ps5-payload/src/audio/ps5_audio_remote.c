#include "ps5_audio.h"
#include "audio_cave_abi.h"
#include "audio_cave_bin.h"
#include "net_log.h"
#include "ps5_pt.h"

#include <math.h>
#include <pthread.h>
#include <ps5/kernel.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096u
#endif

int sceUserServiceInitialize(void *settings);
int sceUserServiceGetLoginUserIdList(int32_t ids[4]);
int sceUserServiceGetInitialUser(int32_t *user_id);
int sceUserServiceGetForegroundUser(int32_t *user_id);

static pthread_mutex_t g_ctx_lock = PTHREAD_MUTEX_INITIALIZER;
static audio_cave_ctx_t g_cached_ctx;
static uint64_t g_cached_ms = 0;

static uint64_t mono_ms_now(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static pid_t g_tpid = -1;
static intptr_t g_remote_code = 0;
static size_t g_remote_code_len = 0;
static intptr_t g_remote_ctx = 0;
static size_t g_remote_ctx_len = 0;
static intptr_t g_remote_trap = 0;
static size_t g_remote_trap_len = 0;
static int32_t g_user_id = 0xff;
static int g_active = 0;
static int g_mode = 0;
static int g_volume_pct = 85;
static int g_muted = 0;
static int g_deafened = 0;

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void write_ctx_i32(size_t offset, int32_t val) {
    if (!g_active || g_tpid <= 0 || !g_remote_ctx) {
        return;
    }
    (void)kernel_proc_copyin(g_tpid, &val, g_remote_ctx + (intptr_t)offset, sizeof(val));
}

static int32_t resolve_user_id(void) {
    int32_t ids[4] = { -1, -1, -1, -1 };
    if (sceUserServiceGetLoginUserIdList(ids) == 0) {
        for (int i = 0; i < 4; ++i) {
            if (ids[i] != -1 && ids[i] != 0) {
                return ids[i];
            }
        }
    }
    int32_t uid = 0xff;
    if (sceUserServiceGetInitialUser(&uid) == 0 && uid != -1) return uid;
    if (sceUserServiceGetForegroundUser(&uid) == 0 && uid != -1) return uid;
    return 0xff;
}

static void fill_sine_lut(int16_t lut[64]) {
    const double two_pi = 6.28318530717958647692;
    for (int i = 0; i < 64; ++i) {
        double v = sin(two_pi * (double)i / 64.0) * 32767.0;
        if (v > 32767.0) v = 32767.0;
        if (v < -32768.0) v = -32768.0;
        lut[i] = (int16_t)v;
    }
}

int ps5_audio_start(int mode, int volume_pct, int muted, int deafened) {
    if (g_active) {
        return 0;
    }
    g_mode = clamp_int(mode, AUDIO_MODE_IDLE, AUDIO_MODE_BRIDGE);
    g_volume_pct = clamp_int(volume_pct, 0, 200);
    g_muted = muted ? 1 : 0;
    g_deafened = deafened ? 1 : 0;

    const char *target_name = getenv("PSN_TARGET_PROC");
    if (!target_name || !target_name[0]) {
        target_name = "ScePartyDaemon";
    }

    int us_rc = sceUserServiceInitialize(NULL);
    g_user_id = resolve_user_id();
    net_log_printf("[audio_remote] target='%s' user_svc=0x%x uid=0x%08x",
                   target_name, (unsigned)us_rc, (unsigned)g_user_id);

    pid_t tpid = ps5_pt_find_pid(target_name);
    if (tpid <= 0) {
        net_log_printf("[audio_remote] ERROR: proceso '%s' no encontrado", target_name);
        return -1;
    }

    uint32_t h_kern = 0x2001u;
    uint32_t h_out = 0, h_in = 0;
    if (kernel_dynlib_handle(tpid, "libkernel_sys.sprx", &h_kern) != 0 ||
        kernel_dynlib_handle(tpid, "libSceAudioOut.sprx", &h_out) != 0 ||
        kernel_dynlib_handle(tpid, "libSceAudioIn.sprx", &h_in) != 0) {
        net_log_printf("[audio_remote] ERROR: faltan modulos en pid=%d", (int)tpid);
        return -1;
    }

    intptr_t fn_pthread_create = kernel_dynlib_dlsym(tpid, h_kern, "pthread_create");
    intptr_t fn_usleep         = kernel_dynlib_dlsym(tpid, h_kern, "usleep");

    audio_cave_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.fn_out_init   = (uint64_t)kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutInit");
    ctx.fn_out_open   = (uint64_t)kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutOpen");
    ctx.fn_out_output = (uint64_t)kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutOutput");
    ctx.fn_out_setvol = (uint64_t)kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutSetVolume");
    ctx.fn_out_close  = (uint64_t)kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutClose");

    ctx.fn_in_init   = (uint64_t)kernel_dynlib_dlsym(tpid, h_in, "sceAudioInInit");
    ctx.fn_in_open   = (uint64_t)kernel_dynlib_dlsym(tpid, h_in, "sceAudioInOpen");
    ctx.fn_in_input  = (uint64_t)kernel_dynlib_dlsym(tpid, h_in, "sceAudioInInput");
    ctx.fn_in_silent = (uint64_t)kernel_dynlib_dlsym(tpid, h_in, "sceAudioInGetSilentState");
    ctx.fn_in_close  = (uint64_t)kernel_dynlib_dlsym(tpid, h_in, "sceAudioInClose");
    ctx.fn_usleep    = (uint64_t)fn_usleep;

    if (!fn_pthread_create || !ctx.fn_out_open || !ctx.fn_out_output ||
        !ctx.fn_out_close || !ctx.fn_in_open || !ctx.fn_in_input || !ctx.fn_in_close) {
        net_log_printf("[audio_remote] ERROR: simbolos incompletos en pid=%d", (int)tpid);
        return -1;
    }

    ctx.user_id = g_user_id;
    ctx.mode = g_mode;
    ctx.gain_q8 = (int32_t)((g_volume_pct * 256 + 50) / 100);
    ctx.muted = g_muted;
    ctx.deafened = g_deafened;
    ctx.chime_enabled = 1;
    ctx.out_port_req = -1;
    ctx.out_handle = -1;
    ctx.out_port_type = -1;
    ctx.in_handle = -1;
    fill_sine_lut(ctx.sine_lut);

    if (ps5_pt_attach(tpid) != 0) {
        net_log_printf("[audio_remote] ERROR ps5_pt_attach pid=%d", (int)tpid);
        return -1;
    }

    uint8_t trap_byte = 0xCC;
    size_t trap_len = 0, code_len = 0;
    intptr_t trap_addr = ps5_pt_alloc_code(tpid, &trap_byte, 1u, &trap_len);
    intptr_t code_addr = ps5_pt_alloc_code(tpid, g_audio_cave_bin,
                                           sizeof(g_audio_cave_bin), &code_len);

    size_t ctx_map_len = ((sizeof(ctx) + 64u) + PAGE_SIZE - 1u) & ~(size_t)(PAGE_SIZE - 1u);
    intptr_t ctx_addr = ps5_pt_mmap(tpid, 0, ctx_map_len, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANON, -1, 0);

    if (!trap_addr || !code_addr || ctx_addr == -1 || ctx_addr == 0) {
        net_log_printf("[audio_remote] ERROR mapeando memoria en pid=%d", (int)tpid);
        if (ctx_addr > 0) (void)ps5_pt_munmap(tpid, ctx_addr, ctx_map_len);
        if (code_addr) (void)ps5_pt_munmap(tpid, code_addr, code_len);
        if (trap_addr) (void)ps5_pt_munmap(tpid, trap_addr, trap_len);
        (void)ps5_pt_detach(tpid, 0);
        return -1;
    }

    if (ps5_pt_copyin(tpid, &ctx, ctx_addr, sizeof(ctx)) != 0) {
        net_log_printf("[audio_remote] ERROR copyin(ctx)");
        (void)ps5_pt_munmap(tpid, ctx_addr, ctx_map_len);
        (void)ps5_pt_munmap(tpid, code_addr, code_len);
        (void)ps5_pt_munmap(tpid, trap_addr, trap_len);
        (void)ps5_pt_detach(tpid, 0);
        return -1;
    }

    /* pthread_t slot justo después de ctx en la misma página RW */
    intptr_t tid_addr = ctx_addr + (intptr_t)sizeof(ctx);
    int64_t rax = -1;
    int call_rc = ps5_pt_call_trap(tpid, trap_addr, fn_pthread_create,
                                   (uint64_t)tid_addr, 0ULL,
                                   (uint64_t)code_addr, (uint64_t)ctx_addr,
                                   0ULL, 0ULL, &rax);

    (void)ps5_pt_detach(tpid, 0);

    if (call_rc != 0 || rax != 0) {
        net_log_printf("[audio_remote] ERROR pthread_create remoto call=%d rax=%lld",
                       call_rc, (long long)rax);
        if (ps5_pt_attach(tpid) == 0) {
            (void)ps5_pt_munmap(tpid, ctx_addr, ctx_map_len);
            (void)ps5_pt_munmap(tpid, code_addr, code_len);
            (void)ps5_pt_munmap(tpid, trap_addr, trap_len);
            (void)ps5_pt_detach(tpid, 0);
        }
        return -1;
    }

    g_tpid = tpid;
    g_remote_code = code_addr;
    g_remote_code_len = code_len;
    g_remote_ctx = ctx_addr;
    g_remote_ctx_len = ctx_map_len;
    g_remote_trap = trap_addr;
    g_remote_trap_len = trap_len;
    g_active = 1;

    /* Esperar hasta 2 s a que la cave abra ambos puertos */
    for (int w = 0; w < 40; ++w) {
        audio_cave_ctx_t cur;
        if (kernel_proc_copyout(g_tpid, g_remote_ctx, &cur, sizeof(cur)) == 0 && cur.ready) {
            net_log_printf("[audio_remote] cave lista: out(h=%d type=%d err=0x%x) in(h=%d rate=%u err=0x%x silent=0x%x)",
                           cur.out_handle, cur.out_port_type, (unsigned)cur.out_err,
                           cur.in_handle, cur.in_rate, (unsigned)cur.in_err,
                           (unsigned)cur.silent_state);
            if (cur.out_handle < 0 || cur.in_handle < 0) {
                ps5_audio_stop();
                return -1;
            }
            return 0;
        }
        usleep(50000u);
    }

    net_log_printf("[audio_remote] AVISO: timeout esperando ready de la cave");
    return 0;
}

int ps5_audio_start_loopback(float gain) {
    int pct = (int)(gain * 100.0f + 0.5f);
    return ps5_audio_start(AUDIO_MODE_LOOPBACK, pct, 0, 0);
}

void ps5_audio_set_mode(int mode) {
    pthread_mutex_lock(&g_ctx_lock);
    g_mode = clamp_int(mode, AUDIO_MODE_IDLE, AUDIO_MODE_BRIDGE);
    write_ctx_i32(offsetof(audio_cave_ctx_t, mode), (int32_t)g_mode);
    g_cached_ms = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_set_volume(int volume_pct) {
    pthread_mutex_lock(&g_ctx_lock);
    g_volume_pct = clamp_int(volume_pct, 0, 200);
    int32_t q8 = (int32_t)((g_volume_pct * 256 + 50) / 100);
    write_ctx_i32(offsetof(audio_cave_ctx_t, gain_q8), q8);
    g_cached_ms = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_set_muted(int muted) {
    pthread_mutex_lock(&g_ctx_lock);
    g_muted = muted ? 1 : 0;
    write_ctx_i32(offsetof(audio_cave_ctx_t, muted), (int32_t)g_muted);
    g_cached_ms = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_set_deafened(int deafened) {
    pthread_mutex_lock(&g_ctx_lock);
    g_deafened = deafened ? 1 : 0;
    write_ctx_i32(offsetof(audio_cave_ctx_t, deafened), (int32_t)g_deafened);
    g_cached_ms = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_set_out_port(int port_type) {
    if (port_type != 0 && port_type != 1 && port_type != 2) return;
    pthread_mutex_lock(&g_ctx_lock);
    write_ctx_i32(offsetof(audio_cave_ctx_t, out_port_req), (int32_t)port_type);
    g_cached_ms = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

static int g_sfx_enabled = 1;

void ps5_audio_set_sfx_enabled(int enabled) {
    pthread_mutex_lock(&g_ctx_lock);
    g_sfx_enabled = enabled ? 1 : 0;
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_trigger_sfx(int kind) {
    pthread_mutex_lock(&g_ctx_lock);
    /* During active voice bridge, skip cave chime so microphone & incoming speech never drop a frame */
    if (g_sfx_enabled && g_mode != AUDIO_MODE_BRIDGE) {
        write_ctx_i32(offsetof(audio_cave_ctx_t, chime_req), (kind >= 1 && kind <= 4) ? kind : 1);
    }
    pthread_mutex_unlock(&g_ctx_lock);
}

void ps5_audio_trigger_chime(void) {
    ps5_audio_trigger_sfx(1);
}

static void compute_bands_from_pcm(const int16_t buf[256], uint8_t out_bands[16]) {
    static const float freqs[16] = {
        150.f, 220.f, 320.f, 450.f, 630.f, 880.f, 1200.f, 1650.f,
        2200.f, 2900.f, 3800.f, 4800.f, 6000.f, 7400.f, 9000.f, 11000.f
    };
    static float coeff[16];
    static float hann[256];
    static int inited = 0;
    if (!inited) {
        for (int b = 0; b < 16; ++b) {
            float k = (256.f * freqs[b]) / 48000.f;
            coeff[b] = 2.0f * cosf((2.0f * 3.14159265f * k) / 256.f);
        }
        for (int i = 0; i < 256; ++i) {
            hann[i] = 0.5f * (1.0f - cosf((2.0f * 3.14159265f * (float)i) / 255.0f));
        }
        inited = 1;
    }

    for (int b = 0; b < 16; ++b) {
        float q1 = 0.f, q2 = 0.f, c = coeff[b];
        for (int i = 0; i < 256; ++i) {
            float x = ((float)buf[i] * (1.0f / 32768.0f)) * hann[i];
            float q0 = c * q1 - q2 + x;
            q2 = q1;
            q1 = q0;
        }
        float pwr = q1 * q1 + q2 * q2 - q1 * q2 * c;
        if (pwr < 0.f) pwr = 0.f;
        float mag = sqrtf(pwr) * (1.0f / 14.0f);
        float db = 20.0f * log10f(mag + 1e-5f);
        int pct = (int)((db + 60.0f) * (100.0f / 50.0f));
        if (pct < 4) pct = 4;
        if (pct > 100) pct = 100;
        out_bands[b] = (uint8_t)pct;
    }
}

void ps5_audio_get_stats_and_bands(ps5_audio_stats_t *out, uint8_t out_bands[16], int want_bands) {
    if (out_bands) memset(out_bands, 4, 16);
    if (!out) return;

    memset(out, 0, sizeof(*out));
    out->out_handle = -1;
    out->out_port_type = -1;
    out->in_handle = -1;
    out->user_id = g_user_id;
    out->mode = g_mode;
    out->volume_pct = g_volume_pct;
    out->muted = g_muted;
    out->deafened = g_deafened;
    out->mic_rms_db = -96.0f;

    if (!g_active || g_tpid <= 0 || !g_remote_ctx) {
        return;
    }

    pthread_mutex_lock(&g_ctx_lock);
    uint64_t now_ms = mono_ms_now();
    if (g_cached_ms == 0 || (now_ms - g_cached_ms) >= 60u) {
        if (kernel_proc_copyout(g_tpid, g_remote_ctx, &g_cached_ctx, sizeof(g_cached_ctx)) != 0) {
            pthread_mutex_unlock(&g_ctx_lock);
            return;
        }
        g_cached_ms = now_ms;
    }
    const audio_cave_ctx_t *cur = &g_cached_ctx;

    out->out_handle = cur->out_handle;
    out->out_port_type = cur->out_port_type;
    out->in_handle = cur->in_handle;
    out->in_rate = cur->in_rate;
    out->in_grain = cur->in_grain;
    out->mode = cur->mode;
    out->volume_pct = (cur->gain_q8 * 100 + 128) / 256;
    out->muted = cur->muted;
    out->deafened = cur->deafened;
    out->in_frames = cur->frames_ok;
    out->out_frames = cur->frames_ok;
    out->underruns = cur->in_errors + cur->underruns;
    out->trims = cur->out_errors + cur->trims;
    out->mic_peak = cur->mic_peak;
    out->hw_muted = (cur->silent_state != 0) ? 1 : 0;
    uint32_t queued = cur->spk_wpos - cur->spk_rpos;
    if (queued > CAVE_RING_CAP) queued = CAVE_RING_CAP;
    out->ring_queued_ms = (queued * 1000u) / 48000u;

    if (cur->mic_sum_n > 0 && cur->mic_sum_sq > 0) {
        double rms = sqrt((double)cur->mic_sum_sq / (double)cur->mic_sum_n);
        out->mic_rms_db = (rms > 1.0) ? (float)(20.0 * log10(rms / 32768.0)) : -96.0f;
    }

    int16_t vis_local[256];
    int do_bands = (out_bands && want_bands && !out->muted && !out->hw_muted);
    if (do_bands) {
        memcpy(vis_local, cur->vis_buf, sizeof(vis_local));
    }
    pthread_mutex_unlock(&g_ctx_lock);

    if (do_bands) {
        compute_bands_from_pcm(vis_local, out_bands);
    }
}

void ps5_audio_get_stats(ps5_audio_stats_t *out) {
    ps5_audio_get_stats_and_bands(out, NULL, 0);
}

size_t ps5_audio_read_mic(int16_t *out, size_t max_samples) {
    if (!out || max_samples == 0 || !g_active || g_tpid <= 0 || !g_remote_ctx) {
        return 0;
    }
    pthread_mutex_lock(&g_ctx_lock);
    uint32_t w = 0, r = 0;
    if (kernel_proc_copyout(g_tpid, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, mic_wpos), &w, sizeof(w)) != 0 ||
        kernel_proc_copyout(g_tpid, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, mic_rpos), &r, sizeof(r)) != 0) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    uint32_t avail = w - r;
    if (avail == 0) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    if (avail > CAVE_RING_CAP) {
        /* Resync corrupted/overflowed ring pointers so microphone never stalls permanently */
        uint32_t nr = w;
        (void)kernel_proc_copyin(g_tpid, &nr, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, mic_rpos), sizeof(nr));
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    if (avail > 9600u) {
        /* Trim excess mic latency (>200ms) so transmitted voice stays crisp and in-sync */
        r = w - 3840u;
        avail = 3840u;
    }
    size_t n = (avail < max_samples) ? (size_t)avail : max_samples;
    uint32_t idx = r & CAVE_RING_MASK;
    size_t first = CAVE_RING_CAP - idx;
    if (first > n) first = n;

    intptr_t ring_base = g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, mic_ring);
    if (kernel_proc_copyout(g_tpid, ring_base + (intptr_t)(idx * sizeof(int16_t)), out, first * sizeof(int16_t)) != 0) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    if (n > first) {
        if (kernel_proc_copyout(g_tpid, ring_base, out + first, (n - first) * sizeof(int16_t)) != 0) {
            pthread_mutex_unlock(&g_ctx_lock);
            return 0;
        }
    }
    uint32_t nr = r + (uint32_t)n;
    (void)kernel_proc_copyin(g_tpid, &nr, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, mic_rpos), sizeof(nr));
    pthread_mutex_unlock(&g_ctx_lock);
    return n;
}

size_t ps5_audio_write_spk(const int16_t *in, size_t count) {
    if (!in || count == 0 || !g_active || g_tpid <= 0 || !g_remote_ctx) {
        return 0;
    }
    pthread_mutex_lock(&g_ctx_lock);
    uint32_t w = 0, r = 0;
    if (kernel_proc_copyout(g_tpid, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, spk_wpos), &w, sizeof(w)) != 0 ||
        kernel_proc_copyout(g_tpid, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, spk_rpos), &r, sizeof(r)) != 0) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    uint32_t used = w - r;
    if (used > CAVE_RING_CAP) {
        uint32_t nw = r;
        (void)kernel_proc_copyin(g_tpid, &nw, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, spk_wpos), sizeof(nw));
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    if (used >= CAVE_RING_CAP) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    size_t free_sp = CAVE_RING_CAP - used;
    size_t n = (count < free_sp) ? count : free_sp;
    uint32_t idx = w & CAVE_RING_MASK;
    size_t first = CAVE_RING_CAP - idx;
    if (first > n) first = n;

    intptr_t ring_base = g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, spk_ring);
    if (kernel_proc_copyin(g_tpid, in, ring_base + (intptr_t)(idx * sizeof(int16_t)), first * sizeof(int16_t)) != 0) {
        pthread_mutex_unlock(&g_ctx_lock);
        return 0;
    }
    if (n > first) {
        if (kernel_proc_copyin(g_tpid, in + first, ring_base, (n - first) * sizeof(int16_t)) != 0) {
            pthread_mutex_unlock(&g_ctx_lock);
            return 0;
        }
    }
    uint32_t nw = w + (uint32_t)n;
    (void)kernel_proc_copyin(g_tpid, &nw, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, spk_wpos), sizeof(nw));
    pthread_mutex_unlock(&g_ctx_lock);
    return n;
}

void ps5_audio_get_mic_bands(uint8_t out_bands[16]) {
    if (!out_bands) return;
    memset(out_bands, 4, 16);
    if (!g_active || g_tpid <= 0 || !g_remote_ctx) return;

    int16_t buf[256];
    pthread_mutex_lock(&g_ctx_lock);
    int rc = kernel_proc_copyout(g_tpid, g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, vis_buf), buf, sizeof(buf));
    pthread_mutex_unlock(&g_ctx_lock);
    if (rc != 0) return;
    compute_bands_from_pcm(buf, out_bands);
}

void ps5_audio_request_stop(void) {
    pid_t tpid = g_tpid;
    intptr_t rctx = g_remote_ctx;
    if (!g_active || tpid <= 0 || !rctx) {
        return;
    }
    int32_t stop_val = 1;
    int locked = (pthread_mutex_trylock(&g_ctx_lock) == 0);
    (void)kernel_proc_copyin(tpid, &stop_val,
                             rctx + (intptr_t)offsetof(audio_cave_ctx_t, stop_req),
                             sizeof(stop_val));
    if (locked) {
        pthread_mutex_unlock(&g_ctx_lock);
    }
}

void ps5_audio_stop(void) {
    if (!g_active || g_tpid <= 0 || !g_remote_ctx) {
        return;
    }

    pthread_mutex_lock(&g_ctx_lock);
    int32_t stop_val = 1;
    (void)kernel_proc_copyin(g_tpid, &stop_val,
                             g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, stop_req),
                             sizeof(stop_val));
    pthread_mutex_unlock(&g_ctx_lock);

    int finished = 0;
    for (int w = 0; w < 40; ++w) {
        int32_t done_val = 0;
        pthread_mutex_lock(&g_ctx_lock);
        int crc = kernel_proc_copyout(g_tpid,
                                      g_remote_ctx + (intptr_t)offsetof(audio_cave_ctx_t, done),
                                      &done_val, sizeof(done_val));
        pthread_mutex_unlock(&g_ctx_lock);
        if (crc == 0 && done_val == 1) {
            finished = 1;
            break;
        }
        usleep(50000u);
    }

    net_log_printf("[audio_remote] cave detenida (done=%d); liberando memoria remota", finished);

    if (finished) {
        usleep(100000u);
    }
    if (finished && ps5_pt_attach(g_tpid) == 0) {
        (void)ps5_pt_munmap(g_tpid, g_remote_ctx, g_remote_ctx_len);
        (void)ps5_pt_munmap(g_tpid, g_remote_code, g_remote_code_len);
        (void)ps5_pt_munmap(g_tpid, g_remote_trap, g_remote_trap_len);
        (void)ps5_pt_detach(g_tpid, 0);
    }

    pthread_mutex_lock(&g_ctx_lock);
    g_tpid = -1;
    g_remote_code = 0;
    g_remote_ctx = 0;
    g_remote_trap = 0;
    g_active = 0;
    pthread_mutex_unlock(&g_ctx_lock);
}
