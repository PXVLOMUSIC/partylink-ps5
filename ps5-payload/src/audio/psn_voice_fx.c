#include "psn_voice_fx.h"
#include "rnnoise.h"
#include "audio_cave_abi.h"
#include "net_log.h"
#include "ps5_audio.h"
#include "psn_config.h"
#include "psn_ota.h"

#include <ctype.h>
#ifndef PLNK_EMBEDDED
#include <dirent.h>
#endif
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FX_SR            48000.0f
#define FX_TWO_PI        6.28318530717958647692f
#define PITCH_BUF_SIZE   4096u          /* power-of-2 circular buffer (~85 ms @ 48 kHz) */
#define PITCH_BUF_MASK   (PITCH_BUF_SIZE - 1u)
#define PITCH_WIN_LEN    1920.0f        /* 40 ms dual-tap Hann grain */
#define ECHO_BUF_SIZE    32768u         /* ~682 ms @ 48 kHz */
#define ECHO_BUF_MASK    (ECHO_BUF_SIZE - 1u)
#define SB_MAX_SAMPLES   (48000u * 12u) /* up to 12 seconds @ 48 kHz mono (~1.15 MB) */

#define FX_PROFILES_PATH "/data/partylink/voice_fx.json"
#define FX_PROFILES_TMP  "/data/partylink/voice_fx.json.tmp"
#define SB_USER_DIR      "/data/partylink/sounds"

#define SB_APP_DIR_2     "/app0/assets/sounds"

typedef struct {
    char id[48];
    char label[48];
    char path[256];
    int  is_custom;
} sb_entry_t;

/* 8 factory voice presets (zero white noise; echo ONLY in Cueva; long reverb in Iglesia & Cueva) */
static const psn_voice_fx_params_t kFactoryPresets[] = {
    { "Normal",        0,     0,   0,  0,   0, 120,  0,  0,  0 },
    { "Demonio",       1,  -600,   0,  0,   0, 120,  0, 18,  0 },
    { "Ardilla",       1,  +700,   0,  0,   0, 100,  0,  0,  0 },
    { "Robot",         1,     0,  75, 78,  25, 120,  0, 12,  0 },
    { "Walkie-Talkie", 1,     0,   0,  0,  92, 120,  0, 22,  0 },
    { "Cueva",         1,  -150,   0,  0,   0, 220, 45,  0, 85 },
    { "Narrador",      1,  -350,   0,  0,   0, 120,  0, 12,  0 },
    { "Iglesia",       1,     0,   0,  0,   0, 120,  0,  0, 32 },
};
#define NUM_FACTORY_PRESETS ((int)(sizeof(kFactoryPresets) / sizeof(kFactoryPresets[0])))

typedef struct {
    const char *id;
    const char *label;
    const char *file;
} sb_builtin_def_t;

static const sb_builtin_def_t kBuiltinSounds[] = {
    { "airhorn",     "Airhorn",       "01_airhorn.wav" },
    { "quack",       "Patito",        "02_quack.wav" },
    { "fart",        "Pedo",          "03_fart.wav" },
    { "badumtss",    "Ba-Dum-Tss",    "04_badumtss.wav" },
    { "sadtrombone", "Sad Trombone",  "05_sadtrombone.wav" },
    { "beep",        "Censura",       "06_beep.wav" },
    { "crickets",    "Grillos",       "07_crickets.wav" },
    { "vineboom",    "Vine Boom",     "08_vineboom.wav" },
    { "doorbell",    "Timbre",        "09_doorbell.wav" },
    { "applause",    "Aplausos",      "10_applause.wav" },
};
#define NUM_BUILTIN_SOUNDS ((int)(sizeof(kBuiltinSounds) / sizeof(kBuiltinSounds[0])))

/* Global state (static .bss so zero heap pressure on PS5) */
static pthread_mutex_t g_fx_lock = PTHREAD_MUTEX_INITIALIZER;
static psn_voice_fx_params_t g_fx_cur;
static psn_voice_fx_params_t g_fx_custom[PSN_FX_MAX_CUSTOM_PROFILES];
static int g_fx_custom_count = 0;

/* DSP delay & filter state */
static float    g_pitch_buf[PITCH_BUF_SIZE];
static uint32_t g_pitch_wr = 0;
static float    g_pitch_phase = 0.0f;
static float    g_robot_phase = 0.0f;
static float    g_radio_hp_x1 = 0.0f, g_radio_hp_y1 = 0.0f;
static float    g_radio_lp_y1 = 0.0f;
static float    g_echo_buf[ECHO_BUF_SIZE];
static uint32_t g_echo_wr = 0;

/* Long cathedral/cave Freeverb-style reverb (4 damped combs + 2 allpass diffusers in .bss) */
#define RVB_C0 2251u
#define RVB_C1 2609u
#define RVB_C2 2971u
#define RVB_C3 3323u
#define RVB_A0  556u
#define RVB_A1  441u
static float    g_rvb_c0[RVB_C0], g_rvb_c1[RVB_C1], g_rvb_c2[RVB_C2], g_rvb_c3[RVB_C3];
static float    g_rvb_a0[RVB_A0], g_rvb_a1[RVB_A1];
static uint32_t g_rvb_ic0 = 0, g_rvb_ic1 = 0, g_rvb_ic2 = 0, g_rvb_ic3 = 0, g_rvb_ia0 = 0, g_rvb_ia1 = 0;
static float    g_rvb_lp0 = 0.0f, g_rvb_lp1 = 0.0f, g_rvb_lp2 = 0.0f, g_rvb_lp3 = 0.0f;

/* Soundboard playback buffer (.bss, 48 kHz mono int16) */
static int16_t  g_sb_pcm[SB_MAX_SAMPLES];
static size_t   g_sb_len = 0;
static size_t   g_sb_pos = 0;
static int      g_sb_playing = 0;
static char     g_sb_playing_id[48] = "";
static int      g_sb_vol_pct = 85;
static int      g_sb_monitor = 1;
static DenoiseState *g_denoiser;
static atomic_int g_rn_on, g_rn_reset;
static float g_rn_in[480], g_rn_out[480];
static size_t g_rn_fill;
int psn_voice_fx_get_rnnoise(void) { return atomic_load(&g_rn_on); }
static atomic_int g_gate_db = -42;
int psn_voice_fx_get_gate(void) { return atomic_load(&g_gate_db); }
static atomic_int g_preview_gain = 100;
static pthread_mutex_t g_route_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_voice_route, g_local_route;
static int normalize_gate(int db) {
    if (!db) return 0;
    return db < -54 ? -54 : db > -30 ? -30 : db;
}
static size_t   g_sb_duck_tail = 0; /* 350 ms anti-feedback mic ducking tail (16800 samples @ 48 kHz) */

/* Local preview thread (plays FX/soundboard to headphones even when not in a PSN call) */
static atomic_int g_preview_on = 0;
static atomic_int g_preview_stop = 0;
static pthread_t  g_preview_tid;
static int        g_preview_started = 0;

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int16_t clamp_s16(float x) {
    if (x > 32767.0f) return 32767;
    if (x < -32768.0f) return -32768;
    return (int16_t)x;
}

static float fast_tanhf(float x) {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

static float fast_exp2f(float x) {
    /* Accurate 2^x for x in [-2, 2] without libm exp2f/powf */
    if (x < -2.0f) x = -2.0f;
    if (x > 2.0f) x = 2.0f;
    int xi = (x >= 0.0f) ? (int)x : ((int)x - 1);
    float f = x - (float)xi;
    float p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * 0.0096181f)));
    if (xi > 0) p *= (float)(1 << xi);
    else if (xi < 0) p /= (float)(1 << (-xi));
    return p;
}

static void sanitize_params(psn_voice_fx_params_t *p) {
    p->enabled     = p->enabled ? 1 : 0;
    p->pitch_cents = clamp_i(p->pitch_cents, -1200, 1200);
    p->robot_hz    = clamp_i(p->robot_hz, 0, 200);
    p->robot_mix   = clamp_i(p->robot_mix, 0, 100);
    p->radio_mix   = clamp_i(p->radio_mix, 0, 100);
    p->echo_ms     = clamp_i(p->echo_ms, 20, 350);
    p->echo_mix    = clamp_i(p->echo_mix, 0, 100);
    p->drive_pct   = clamp_i(p->drive_pct, 0, 100);
    p->reverb_mix  = clamp_i(p->reverb_mix, 0, 100);
    p->name[sizeof(p->name) - 1] = '\0';
}

static void sanitize_id(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '_' || c == '-') dst[j++] = (char)tolower(c);
        else if (c == ' ') dst[j++] = '_';
    }
    dst[j] = '\0';
}

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 2 < cap; ++i) {
        char c = src[i];
        if (c == '"' || c == '\\') { dst[j++] = '\\'; dst[j++] = c; }
        else if ((unsigned char)c >= 0x20u) dst[j++] = c;
    }
    dst[j] = '\0';
}

/* ---------------------------------------------------------------------------
 * Custom profile persistence (/data/partylink/voice_fx.json)
 * --------------------------------------------------------------------------- */
static void save_profiles_locked(void) {
    (void)mkdir("/data", 0755);
    (void)mkdir("/data/partylink", 0700);
    char buf[8192];
    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
        "{\"rnnoise\":%d,\"gate_db\":%d,\"sb_vol\":%d,\"sb_monitor\":%d,\"profiles\":[", psn_voice_fx_get_rnnoise(), g_gate_db, g_sb_vol_pct, g_sb_monitor);
    for (int i = 0; i < g_fx_custom_count && pos + 256 < sizeof(buf); ++i) {
        char nm[64];
        json_escape(g_fx_custom[i].name, nm, sizeof(nm));
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
            "%s{\"name\":\"%s\",\"enabled\":%d,\"pitch\":%d,\"robot_hz\":%d,"
            "\"robot_mix\":%d,\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d,\"reverb\":%d}",
            i ? "," : "", nm, g_fx_custom[i].enabled, g_fx_custom[i].pitch_cents,
            g_fx_custom[i].robot_hz, g_fx_custom[i].robot_mix, g_fx_custom[i].radio_mix,
            g_fx_custom[i].echo_ms, g_fx_custom[i].echo_mix, g_fx_custom[i].drive_pct,
            g_fx_custom[i].reverb_mix);
    }
    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "]}");
    int fd = open(FX_PROFILES_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        size_t off = 0;
        while (off < pos) {
            ssize_t w = write(fd, buf + off, pos - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        (void)fsync(fd);
        close(fd);
        if (off == pos) (void)rename(FX_PROFILES_TMP, FX_PROFILES_PATH);
        else (void)unlink(FX_PROFILES_TMP);
    }
}

static int parse_int_field(const char *obj, const char *key, int defval) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(obj, pat);
    if (!p) return defval;
    p = strchr(p + strlen(pat), ':');
    if (!p) return defval;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    return (int)strtol(p, NULL, 10);
}

static void parse_str_field(const char *obj, const char *key, char *dst, size_t cap) {
    dst[0] = '\0';
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(obj, pat);
    if (!p) return;
    p = strchr(p + strlen(pat), ':');
    if (!p) return;
    p = strchr(p, '"');
    if (!p) return;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        dst[i++] = *p++;
    }
    dst[i] = '\0';
}

static void load_profiles_locked(void) {
    FILE *f = fopen(FX_PROFILES_PATH, "rb");
    if (!f) return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    atomic_store(&g_rn_on,g_denoiser && parse_int_field(buf,"rnnoise",0));
    g_gate_db = normalize_gate(parse_int_field(buf,"gate_db",-42));
    g_sb_vol_pct = clamp_i(parse_int_field(buf, "sb_vol", 85), 0, 200);
    g_sb_monitor = parse_int_field(buf, "sb_monitor", 1) ? 1 : 0;
    const char *arr = strstr(buf, "\"profiles\"");
    if (!arr) return;
    const char *p = strchr(arr, '[');
    if (!p) return;
    g_fx_custom_count = 0;
    while (g_fx_custom_count < PSN_FX_MAX_CUSTOM_PROFILES) {
        const char *o1 = strchr(p, '{');
        if (!o1) break;
        const char *o2 = strchr(o1, '}');
        if (!o2) break;
        char seg[512];
        size_t slen = (size_t)(o2 - o1 + 1);
        if (slen >= sizeof(seg)) slen = sizeof(seg) - 1;
        memcpy(seg, o1, slen);
        seg[slen] = '\0';
        psn_voice_fx_params_t pr;
        memset(&pr, 0, sizeof(pr));
        parse_str_field(seg, "name", pr.name, sizeof(pr.name));
        pr.enabled     = parse_int_field(seg, "enabled", 1);
        pr.pitch_cents = parse_int_field(seg, "pitch", 0);
        pr.robot_hz    = parse_int_field(seg, "robot_hz", 0);
        pr.robot_mix   = parse_int_field(seg, "robot_mix", 0);
        pr.radio_mix   = parse_int_field(seg, "radio", 0);
        pr.echo_ms     = parse_int_field(seg, "echo_ms", 120);
        pr.echo_mix    = parse_int_field(seg, "echo_mix", 0);
        pr.drive_pct   = parse_int_field(seg, "drive", 0);
        pr.reverb_mix  = parse_int_field(seg, "reverb", 0);
        sanitize_params(&pr);
        if (pr.name[0]) g_fx_custom[g_fx_custom_count++] = pr;
        p = o2 + 1;
    }
}

/* ---------------------------------------------------------------------------
 * WAV Loader (supports 8/16-bit PCM mono/stereo, auto-resamples to 48 kHz)
 * --------------------------------------------------------------------------- */
static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int load_wav_to_48k_locked(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz < 44 || fsz > 4 * 1024 * 1024) { fclose(f); return -1; }
    rewind(f);
    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
    if (!raw) { fclose(f); return -1; }
    size_t got = fread(raw, 1, (size_t)fsz, f);
    fclose(f);
    if (got < 44 || memcmp(raw, "RIFF", 4) != 0 || memcmp(raw + 8, "WAVE", 4) != 0) {
        free(raw);
        return -1;
    }

    uint16_t fmt = 0, ch = 0, bits = 0;
    uint32_t sr = 0;
    const uint8_t *data_ptr = NULL;
    uint32_t data_sz = 0;

    size_t off = 12;
    while (off + 8 <= got) {
        uint32_t csz = rd_u32(raw + off + 4);
        if (off + 8 + csz > got) csz = (uint32_t)(got - off - 8);
        if (memcmp(raw + off, "fmt ", 4) == 0 && csz >= 16) {
            fmt  = rd_u16(raw + off + 8);
            ch   = rd_u16(raw + off + 10);
            sr   = rd_u32(raw + off + 12);
            bits = rd_u16(raw + off + 22);
        } else if (memcmp(raw + off, "data", 4) == 0) {
            data_ptr = raw + off + 8;
            data_sz = csz;
        }
        off += 8 + csz + (csz & 1u);
    }

    if (fmt != 1 || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) || sr < 8000 || sr > 96000 || !data_ptr || data_sz < 4) {
        free(raw);
        return -1;
    }

    size_t bytes_per_frame = (size_t)ch * (bits / 8u);
    size_t in_frames = data_sz / bytes_per_frame;
    if (in_frames == 0) { free(raw); return -1; }

    double ratio = (double)sr / 48000.0;
    size_t out_frames = (size_t)((double)in_frames / ratio);
    if (out_frames > SB_MAX_SAMPLES) out_frames = SB_MAX_SAMPLES;
    if (out_frames == 0) { free(raw); return -1; }

    for (size_t i = 0; i < out_frames; ++i) {
        double src_pos = (double)i * ratio;
        size_t i0 = (size_t)src_pos;
        if (i0 >= in_frames) i0 = in_frames - 1;
        size_t i1 = (i0 + 1 < in_frames) ? i0 + 1 : i0;
        float frac = (float)(src_pos - (double)i0);

        float s0 = 0.0f, s1 = 0.0f;
        if (bits == 16) {
            const uint8_t *p0 = data_ptr + i0 * bytes_per_frame;
            const uint8_t *p1 = data_ptr + i1 * bytes_per_frame;
            if (ch == 1) {
                s0 = (float)(int16_t)rd_u16(p0);
                s1 = (float)(int16_t)rd_u16(p1);
            } else {
                s0 = 0.5f * ((float)(int16_t)rd_u16(p0) + (float)(int16_t)rd_u16(p0 + 2));
                s1 = 0.5f * ((float)(int16_t)rd_u16(p1) + (float)(int16_t)rd_u16(p1 + 2));
            }
        } else {
            const uint8_t *p0 = data_ptr + i0 * bytes_per_frame;
            const uint8_t *p1 = data_ptr + i1 * bytes_per_frame;
            if (ch == 1) {
                s0 = ((float)p0[0] - 128.0f) * 256.0f;
                s1 = ((float)p1[0] - 128.0f) * 256.0f;
            } else {
                s0 = (((float)p0[0] + (float)p0[1]) * 0.5f - 128.0f) * 256.0f;
                s1 = (((float)p1[0] + (float)p1[1]) * 0.5f - 128.0f) * 256.0f;
            }
        }
        g_sb_pcm[i] = clamp_s16(s0 + (s1 - s0) * frac);
    }

    free(raw);
    g_sb_len = out_frames;
    g_sb_pos = 0;
    g_sb_playing = 1;
    return 0;
}

static int build_sound_catalog_locked(sb_entry_t *entries, int max_entries) {
    int count = 0;
    const char *root = psn_ota_active_root();
    const char *candidates[5] = {
        root,
        "/data/homebrew/PPSA99501",
        "/data/PPSA99501",
        "/data/homebrew/PPSA99500",
        "/app0"
    };
    for (int i = 0; i < NUM_BUILTIN_SOUNDS && count < max_entries; ++i) {
        char pbuf[256];
        const char *chosen = NULL;
        struct stat st;
        for (int c = 0; c < 5; ++c) {
            if (!candidates[c] || !candidates[c][0]) continue;
            snprintf(pbuf, sizeof(pbuf), "%s/assets/sounds/%s", candidates[c], kBuiltinSounds[i].file);
            if (stat(pbuf, &st) == 0) { chosen = pbuf; break; }
        }
        if (chosen) {
            sb_entry_t *e = &entries[count++];
            snprintf(e->id, sizeof(e->id), "%s", kBuiltinSounds[i].id);
            snprintf(e->label, sizeof(e->label), "%s", kBuiltinSounds[i].label);
            snprintf(e->path, sizeof(e->path), "%s", chosen);
            e->is_custom = 0;
        }
    }
#ifndef PLNK_EMBEDDED
    DIR *d = opendir(SB_USER_DIR);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL && count < max_entries) {
            const char *nm = de->d_name;
            size_t len = strlen(nm);
            if (len < 5 || strcasecmp(nm + len - 4, ".wav") != 0) continue;
            sb_entry_t *e = &entries[count++];
            char base[48];
            size_t blen = len - 4;
            if (blen >= sizeof(base)) blen = sizeof(base) - 1;
            memcpy(base, nm, blen);
            base[blen] = '\0';
            snprintf(e->id, sizeof(e->id), "u_%.45s", base);
            snprintf(e->label, sizeof(e->label), "%s", base);
            snprintf(e->path, sizeof(e->path), "%s/%.232s", SB_USER_DIR, nm);
            e->is_custom = 1;
        }
        closedir(d);
    }
#endif
    return count;
}

/* ---------------------------------------------------------------------------
 * Real-time 48 kHz Voice Changer DSP
 * --------------------------------------------------------------------------- */
void psn_voice_fx_set_rnnoise(int on) {
    pthread_mutex_lock(&g_fx_lock);
    atomic_store(&g_rn_reset,1);
    atomic_store(&g_rn_on,on && g_denoiser);
    save_profiles_locked();
    pthread_mutex_unlock(&g_fx_lock);
}

// Stream arbitrary capture sizes, always returning exactly n samples.
// Buffered output is delayed by one 480-sample block plus RNNoise's overlap.
static void suppress_noise(int16_t *pcm,size_t n) {
    if (!atomic_load(&g_rn_on)) return;
    if (atomic_exchange(&g_rn_reset,0)) {
        rnnoise_reset(g_denoiser);
        memset(g_rn_out,0,sizeof(g_rn_out));
        g_rn_fill=0;
    }
    for (size_t i=0;i<n;++i) {
        g_rn_in[g_rn_fill]=pcm[i];
        float v=g_rn_out[g_rn_fill];
        pcm[i]=__builtin_isfinite(v) ? clamp_s16(v) : 0;
        if (++g_rn_fill==480) {
            rnnoise_process_frame(g_denoiser,g_rn_out,g_rn_in);
            g_rn_fill=0;
        }
    }
}

void psn_voice_fx_set_gate(int db) {
    pthread_mutex_lock(&g_fx_lock);
    g_gate_db=normalize_gate(db);
    save_profiles_locked();
    pthread_mutex_unlock(&g_fx_lock);
}

void psn_voice_fx_set_gain(int pct) { atomic_store(&g_preview_gain,pct); }

// 5 ms RMS windows at 48 kHz. A single transient cannot open a closed gate.
// Keep 10% of the signal when closed to soften the onset of quiet syllables.
typedef struct { double energy; int samples, above, hold; float gain; } gate_state_t;
static gate_state_t gate={.gain=0.1f};
static void gate_mic(int16_t *pcm,size_t n,int db) {
    if (!db) { gate=(gate_state_t){.gain=1.0f}; return; }
    // Split the exponent to stay inside the pitch helper's [-2,2] range.
    float exponent=(float)db/6.0206f;
    int octaves=(int)-exponent;
    float threshold=(32768.0f/(1u<<octaves))*fast_exp2f(exponent+octaves);
    double limit=240.0*threshold*threshold;
    for (size_t i=0;i<n;++i) {
        float v=pcm[i];
        gate.energy+=v*v;
        if (++gate.samples==240) {
            if (gate.energy >= (gate.hold ? 0.4*limit : limit)) {
                if (gate.above<2) ++gate.above;
                if (gate.above>=2) gate.hold=24;
            } else {
                gate.above=0;
                if (gate.hold) --gate.hold;
            }
            gate.samples=0; gate.energy=0;
        }
        gate.gain+=gate.hold ? (1.0f-gate.gain)*0.012f : (0.10f-gate.gain)*0.00055f;
        pcm[i]=clamp_s16(v*gate.gain);
    }
}

void psn_voice_fx_process_mic(int16_t *pcm, size_t n) {
    if (!pcm || n == 0) return;

    psn_voice_fx_params_t p;
    pthread_mutex_lock(&g_fx_lock);
    p = g_fx_cur;
    int db=g_gate_db;
    pthread_mutex_unlock(&g_fx_lock);
    suppress_noise(pcm,n);
    gate_mic(pcm,n,db);
    if (!p.enabled) return;

    const int do_pitch = (p.pitch_cents != 0);
    const float pitch_ratio = do_pitch ? fast_exp2f((float)p.pitch_cents / 1200.0f) : 1.0f;
    const float phase_step = (1.0f - pitch_ratio) / PITCH_WIN_LEN;

    const int do_robot = (p.robot_hz > 0 && p.robot_mix > 0);
    const float robot_step = FX_TWO_PI * (float)p.robot_hz / FX_SR;
    const float robot_mix = (float)p.robot_mix * 0.01f;

    const int do_radio = (p.radio_mix > 0);
    const float radio_mix = (float)p.radio_mix * 0.01f;

    const int do_echo = (p.echo_mix > 0);
    const uint32_t echo_dly = (uint32_t)((float)p.echo_ms * 48.0f);
    const float echo_mix = (float)p.echo_mix * 0.01f;
    const float echo_fb = echo_mix * 0.55f;

    const int do_drive = (p.drive_pct > 0);
    const float drive_gain = 1.0f + (float)p.drive_pct * 0.14f;

    const int do_reverb = (p.reverb_mix > 0);
    const float rvb_mix = (float)p.reverb_mix * 0.01f;
    const float rvb_fb = 0.875f;  /* long cathedral/cave decay (~3.0 s) */
    const float rvb_damp = 0.24f; /* warm high-frequency absorption */

    for (size_t i = 0; i < n; ++i) {
        float x = (float)pcm[i] * (1.0f / 32768.0f);

        /* 1. Dual-tap granular pitch shifter (Hann crossfade, zero clicks) */
        g_pitch_buf[g_pitch_wr] = x;
        if (do_pitch) {
            float ph1 = g_pitch_phase;
            float ph2 = ph1 + 0.5f;
            if (ph2 >= 1.0f) ph2 -= 1.0f;

            float d1 = ph1 * PITCH_WIN_LEN + 8.0f;
            float d2 = ph2 * PITCH_WIN_LEN + 8.0f;

            uint32_t i1a = (g_pitch_wr - (uint32_t)d1) & PITCH_BUF_MASK;
            uint32_t i1b = (i1a - 1u) & PITCH_BUF_MASK;
            float f1 = d1 - floorf(d1);
            float s1 = g_pitch_buf[i1a] + (g_pitch_buf[i1b] - g_pitch_buf[i1a]) * f1;

            uint32_t i2a = (g_pitch_wr - (uint32_t)d2) & PITCH_BUF_MASK;
            uint32_t i2b = (i2a - 1u) & PITCH_BUF_MASK;
            float f2 = d2 - floorf(d2);
            float s2 = g_pitch_buf[i2a] + (g_pitch_buf[i2b] - g_pitch_buf[i2a]) * f2;

            float w1 = 0.5f * (1.0f - cosf(FX_TWO_PI * ph1));
            float w2 = 0.5f * (1.0f - cosf(FX_TWO_PI * ph2));
            x = s1 * w1 + s2 * w2;

            g_pitch_phase += phase_step;
            while (g_pitch_phase >= 1.0f) g_pitch_phase -= 1.0f;
            while (g_pitch_phase < 0.0f)  g_pitch_phase += 1.0f;
        }
        g_pitch_wr = (g_pitch_wr + 1u) & PITCH_BUF_MASK;

        /* 2. Robot (Ring Modulator) */
        if (do_robot) {
            float car = sinf(g_robot_phase);
            g_robot_phase += robot_step;
            if (g_robot_phase >= FX_TWO_PI) g_robot_phase -= FX_TWO_PI;
            float rob = x * car * 1.45f;
            x = x * (1.0f - robot_mix) + rob * robot_mix;
        }

        /* 3. Radio / Walkie-Talkie (300 Hz HP + 3000 Hz LP, ZERO white noise) */
        if (do_radio) {
            float hp = 0.962f * (g_radio_hp_y1 + x - g_radio_hp_x1);
            g_radio_hp_x1 = x;
            g_radio_hp_y1 = hp;
            float lp = g_radio_lp_y1 + 0.30f * (hp - g_radio_lp_y1);
            g_radio_lp_y1 = lp;
            float rad = fast_tanhf(lp * 2.2f) * 0.88f;
            x = x * (1.0f - radio_mix) + rad * radio_mix;
        }

        /* 4. Drive / Overdrive (controlled soft-clip) */
        if (do_drive) {
            x = fast_tanhf(x * drive_gain) * 0.90f;
        }

        /* 5. Echo (Cueva) */
        if (do_echo) {
            uint32_t rd = (g_echo_wr - echo_dly) & ECHO_BUF_MASK;
            float delayed = g_echo_buf[rd];
            g_echo_buf[g_echo_wr] = x + delayed * echo_fb;
            g_echo_wr = (g_echo_wr + 1u) & ECHO_BUF_MASK;
            x = x + delayed * echo_mix;
        }

        /* 6. Long Cathedral / Cave Reverb (4 damped combs + 2 allpass diffusers, zero noise) */
        if (do_reverb) {
            float in_r = x * 0.25f;
            float c0 = g_rvb_c0[g_rvb_ic0]; g_rvb_lp0 = c0 * (1.0f - rvb_damp) + g_rvb_lp0 * rvb_damp;
            g_rvb_c0[g_rvb_ic0] = in_r + g_rvb_lp0 * rvb_fb; if (++g_rvb_ic0 >= RVB_C0) g_rvb_ic0 = 0;

            float c1 = g_rvb_c1[g_rvb_ic1]; g_rvb_lp1 = c1 * (1.0f - rvb_damp) + g_rvb_lp1 * rvb_damp;
            g_rvb_c1[g_rvb_ic1] = in_r + g_rvb_lp1 * rvb_fb; if (++g_rvb_ic1 >= RVB_C1) g_rvb_ic1 = 0;

            float c2 = g_rvb_c2[g_rvb_ic2]; g_rvb_lp2 = c2 * (1.0f - rvb_damp) + g_rvb_lp2 * rvb_damp;
            g_rvb_c2[g_rvb_ic2] = in_r + g_rvb_lp2 * rvb_fb; if (++g_rvb_ic2 >= RVB_C2) g_rvb_ic2 = 0;

            float c3 = g_rvb_c3[g_rvb_ic3]; g_rvb_lp3 = c3 * (1.0f - rvb_damp) + g_rvb_lp3 * rvb_damp;
            g_rvb_c3[g_rvb_ic3] = in_r + g_rvb_lp3 * rvb_fb; if (++g_rvb_ic3 >= RVB_C3) g_rvb_ic3 = 0;

            float sum = c0 + c1 + c2 + c3;

            float a0b = g_rvb_a0[g_rvb_ia0];
            float a0o = -sum + a0b;
            g_rvb_a0[g_rvb_ia0] = sum + a0b * 0.5f; if (++g_rvb_ia0 >= RVB_A0) g_rvb_ia0 = 0;

            float a1b = g_rvb_a1[g_rvb_ia1];
            float a1o = -a0o + a1b;
            g_rvb_a1[g_rvb_ia1] = a0o + a1b * 0.5f; if (++g_rvb_ia1 >= RVB_A1) g_rvb_ia1 = 0;

            x = x * (1.0f - 0.35f * rvb_mix) + a1o * (rvb_mix * 0.72f);
        }

        /* Gentle output safety limiter */
        if (x > 0.95f || x < -0.95f) x = fast_tanhf(x);
        pcm[i] = clamp_s16(x * 32767.0f);
    }
}

int psn_soundboard_mix(int16_t *tx_pcm, int16_t *mon_pcm, size_t n, int *want_monitor) {
    if (want_monitor) *want_monitor = 0;
    if (!n) return 0;

    pthread_mutex_lock(&g_fx_lock);
    if (!g_sb_playing || g_sb_pos >= g_sb_len) {
        g_sb_playing = 0;
        g_sb_playing_id[0] = '\0';
        /* Anti-feedback tail: smoothly release mic ducking over 350 ms after clip ends */
        if (g_sb_duck_tail > 0 && tx_pcm) {
            for (size_t i = 0; i < n && g_sb_duck_tail > 0; ++i) {
                float rem = (float)g_sb_duck_tail / 16800.0f; /* 1.0 -> 0.0 */
                float mic_gain = 1.0f - 0.90f * rem;          /* 0.10 -> 1.00 */
                tx_pcm[i] = clamp_s16((float)tx_pcm[i] * mic_gain);
                g_sb_duck_tail--;
            }
        }
        pthread_mutex_unlock(&g_fx_lock);
        return 0;
    }

    /* Balanced base gain (0.22x at 100%, up to 0.44x at 200%) so clips match normal voice loudness */
    float vol = (float)g_sb_vol_pct * 0.0022f;
    int mon = g_sb_monitor;
    size_t avail = g_sb_len - g_sb_pos;
    size_t take = (avail < n) ? avail : n;

    /* Hold 350 ms ducking tail while sound plays to prevent DualSense speaker->mic feedback */
    g_sb_duck_tail = 16800u;

    for (size_t i = 0; i < take; ++i) {
        float sb = (float)g_sb_pcm[g_sb_pos + i] * vol;
        if (mon_pcm) mon_pcm[i] = clamp_s16(sb);
        if (tx_pcm) {
            /* Duck DualSense mic to 10% while soundboard clip plays so speaker audio doesn't loop back */
            float ducked_mic = (float)tx_pcm[i] * 0.10f;
            float mixed = (ducked_mic + sb) * (1.0f / 32768.0f);
            if (mixed > 0.92f || mixed < -0.92f) mixed = fast_tanhf(mixed);
            tx_pcm[i] = clamp_s16(mixed * 32767.0f);
        }
    }
    if (mon_pcm && take < n) {
        memset(mon_pcm + take, 0, (n - take) * sizeof(int16_t));
    }

    g_sb_pos += take;
    if (g_sb_pos >= g_sb_len) {
        g_sb_playing = 0;
        g_sb_playing_id[0] = '\0';
    }
    pthread_mutex_unlock(&g_fx_lock);

    if (want_monitor) *want_monitor = mon;
    return 1;
}

/* ---------------------------------------------------------------------------
 * Local Preview Thread (tests Voice Changer & Soundboard outside a call)
 * --------------------------------------------------------------------------- */
// Only one consumer may read the microphone. The call owns it until teardown.
void psn_voice_fx_voice_route(int mode) {
    pthread_mutex_lock(&g_route_lock);
    atomic_store(&g_rn_reset,1);
    const int was_voice=g_voice_route;
    g_voice_route=(mode==AUDIO_MODE_BRIDGE);
    g_local_route=0;
    if (!g_voice_route || g_voice_route!=was_voice) atomic_store(&g_preview_on,0);
    ps5_audio_set_mode(mode);
    pthread_mutex_unlock(&g_route_lock);
}

static void *fx_preview_thread(void *arg) {
    (void)arg;
    int16_t buf[960];
    while (!atomic_load(&g_preview_stop)) {
        pthread_mutex_lock(&g_route_lock);
        int preview=atomic_load(&g_preview_on);
        pthread_mutex_lock(&g_fx_lock);
        int playing=g_sb_playing;
        pthread_mutex_unlock(&g_fx_lock);
        int local=!g_voice_route && (preview || playing);
        if (local!=g_local_route) {
            // Hardware loopback bypasses DSP. Use the PCM queues instead.
            ps5_audio_set_mode(local ? AUDIO_MODE_BRIDGE : AUDIO_MODE_IDLE);
            g_local_route=local;
        }
        size_t got=0;
        if (local) {
            got=ps5_audio_read_mic(buf,960);
            if (!preview) memset(buf,0,sizeof(buf));
            if (preview && got) {
                int gain=atomic_load(&g_preview_gain);
                for (size_t i=0;i<got;i++) buf[i]=clamp_s16((float)buf[i]*gain/100.0f);
                psn_voice_fx_process_mic(buf,got);
            }
            size_t count=got;
            if (playing && !got) { memset(buf,0,sizeof(buf)); count=960; }
            if (count) {
                if (playing) psn_soundboard_mix(buf,NULL,count,NULL);
                if (atomic_load(&g_preview_on) || playing) (void)ps5_audio_write_spk(buf,count);
            }
        }
        pthread_mutex_unlock(&g_route_lock);
        usleep(!local ? 30000 : got ? 5000 : playing ? 20000 : 4000);
    }
    return NULL;
}

/* ---------------------------------------------------------------------------
 * Public API
 * --------------------------------------------------------------------------- */
void psn_voice_fx_init(void) {
    pthread_mutex_lock(&g_fx_lock);
    g_fx_cur = kFactoryPresets[0];
    gate=(gate_state_t){.gain=0.1f};
    memset(g_pitch_buf, 0, sizeof(g_pitch_buf));
    memset(g_echo_buf, 0, sizeof(g_echo_buf));
    memset(g_rvb_c0, 0, sizeof(g_rvb_c0)); memset(g_rvb_c1, 0, sizeof(g_rvb_c1));
    memset(g_rvb_c2, 0, sizeof(g_rvb_c2)); memset(g_rvb_c3, 0, sizeof(g_rvb_c3));
    memset(g_rvb_a0, 0, sizeof(g_rvb_a0)); memset(g_rvb_a1, 0, sizeof(g_rvb_a1));
    g_rvb_ic0 = g_rvb_ic1 = g_rvb_ic2 = g_rvb_ic3 = g_rvb_ia0 = g_rvb_ia1 = 0;
    g_rvb_lp0 = g_rvb_lp1 = g_rvb_lp2 = g_rvb_lp3 = 0.0f;
    g_pitch_wr = 0;
    g_echo_wr = 0;
    g_pitch_phase = 0.0f;
    g_robot_phase = 0.0f;
    g_radio_hp_x1 = g_radio_hp_y1 = g_radio_lp_y1 = 0.0f;
    g_denoiser=rnnoise_get_frame_size()==480 ? rnnoise_create(NULL) : NULL;
    atomic_store(&g_rn_reset,1);
    load_profiles_locked();
    pthread_mutex_unlock(&g_fx_lock);

    (void)mkdir("/data", 0755);
    (void)mkdir("/data/partylink", 0700);
    (void)mkdir(SB_USER_DIR, 0700);

    if (!g_preview_started) {
        atomic_store(&g_preview_stop, 0);
        if (pthread_create(&g_preview_tid, NULL, fx_preview_thread, NULL) == 0) {
            g_preview_started = 1;
        }
    }
    net_log_printf("[fx] Voice Changer DSP + Soundboard inicializado (%d perfiles propios)\n", g_fx_custom_count);
}

void psn_voice_fx_shutdown(void) {
    if (g_preview_started) {
        psn_voice_fx_set_preview(0);
        atomic_store(&g_preview_stop, 1);
        pthread_join(g_preview_tid, NULL);
        g_preview_started = 0;
    }
    atomic_store(&g_rn_on,0);
    if (g_denoiser) { rnnoise_destroy(g_denoiser); g_denoiser=NULL; }
}

void psn_voice_fx_get_params(psn_voice_fx_params_t *out) {
    if (!out) return;
    pthread_mutex_lock(&g_fx_lock);
    *out = g_fx_cur;
    pthread_mutex_unlock(&g_fx_lock);
}

void psn_voice_fx_set_params(const psn_voice_fx_params_t *p) {
    if (!p) return;
    psn_voice_fx_params_t np = *p;
    sanitize_params(&np);
    pthread_mutex_lock(&g_fx_lock);
    g_fx_cur = np;
    pthread_mutex_unlock(&g_fx_lock);
}

int psn_voice_fx_apply_preset_by_name(const char *name) {
    if (!name || !name[0]) return -1;
    pthread_mutex_lock(&g_fx_lock);
    for (int i = 0; i < NUM_FACTORY_PRESETS; ++i) {
        if (strcasecmp(kFactoryPresets[i].name, name) == 0) {
            g_fx_cur = kFactoryPresets[i];
            pthread_mutex_unlock(&g_fx_lock);
            return 0;
        }
    }
    for (int i = 0; i < g_fx_custom_count; ++i) {
        if (strcasecmp(g_fx_custom[i].name, name) == 0) {
            g_fx_cur = g_fx_custom[i];
            pthread_mutex_unlock(&g_fx_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_fx_lock);
    return -1;
}

int psn_voice_fx_save_custom_profile(const char *name, const psn_voice_fx_params_t *p) {
    if (!name || !name[0] || !p) return -1;
    psn_voice_fx_params_t np = *p;
    snprintf(np.name, sizeof(np.name), "%.31s", name);
    sanitize_params(&np);

    pthread_mutex_lock(&g_fx_lock);
    int idx = -1;
    for (int i = 0; i < g_fx_custom_count; ++i) {
        if (strcasecmp(g_fx_custom[i].name, np.name) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        if (g_fx_custom_count >= PSN_FX_MAX_CUSTOM_PROFILES) {
            pthread_mutex_unlock(&g_fx_lock);
            return -2;
        }
        idx = g_fx_custom_count++;
    }
    g_fx_custom[idx] = np;
    g_fx_cur = np;
    save_profiles_locked();
    pthread_mutex_unlock(&g_fx_lock);
    return 0;
}

int psn_voice_fx_delete_custom_profile(const char *name) {
    if (!name || !name[0]) return -1;
    pthread_mutex_lock(&g_fx_lock);
    int found = -1;
    for (int i = 0; i < g_fx_custom_count; ++i) {
        if (strcasecmp(g_fx_custom[i].name, name) == 0) { found = i; break; }
    }
    if (found >= 0) {
        for (int i = found; i + 1 < g_fx_custom_count; ++i) g_fx_custom[i] = g_fx_custom[i + 1];
        g_fx_custom_count--;
        save_profiles_locked();
    }
    pthread_mutex_unlock(&g_fx_lock);
    return (found >= 0) ? 0 : -1;
}

int psn_soundboard_play(const char *sound_id) {
    if (!sound_id || !sound_id[0]) return -1;
    pthread_mutex_lock(&g_fx_lock);
    sb_entry_t list[PSN_FX_MAX_SOUNDS];
    int n = build_sound_catalog_locked(list, PSN_FX_MAX_SOUNDS);
    int rc = -1;
    for (int i = 0; i < n; ++i) {
        if (strcasecmp(list[i].id, sound_id) == 0 || strcasecmp(list[i].label, sound_id) == 0) {
            rc = load_wav_to_48k_locked(list[i].path);
            if (rc == 0) snprintf(g_sb_playing_id, sizeof(g_sb_playing_id), "%s", list[i].id);
            break;
        }
    }
    pthread_mutex_unlock(&g_fx_lock);
    return rc;
}

void psn_soundboard_stop(void) {
    pthread_mutex_lock(&g_fx_lock);
    g_sb_playing = 0;
    g_sb_pos = 0;
    g_sb_playing_id[0] = '\0';
    pthread_mutex_unlock(&g_fx_lock);
}

void psn_soundboard_set_config(int vol_pct, int monitor_local) {
    pthread_mutex_lock(&g_fx_lock);
    g_sb_vol_pct = clamp_i(vol_pct, 0, 200);
    g_sb_monitor = monitor_local ? 1 : 0;
    save_profiles_locked();
    pthread_mutex_unlock(&g_fx_lock);
}

void psn_soundboard_get_config(int *vol_pct, int *monitor_local) {
    pthread_mutex_lock(&g_fx_lock);
    if (vol_pct) *vol_pct = g_sb_vol_pct;
    if (monitor_local) *monitor_local = g_sb_monitor;
    pthread_mutex_unlock(&g_fx_lock);
}

int psn_soundboard_save_custom_wav(const char *name, const uint8_t *wav_data, size_t wav_len) {
    if (!name || !wav_data || wav_len < 44 || wav_len > 3 * 1024 * 1024) return -1;
    if (memcmp(wav_data, "RIFF", 4) != 0 || memcmp(wav_data + 8, "WAVE", 4) != 0) return -2;
    char safe[40];
    sanitize_id(name, safe, sizeof(safe));
    if (!safe[0]) snprintf(safe, sizeof(safe), "custom");
    (void)mkdir("/data", 0755);
    (void)mkdir("/data/partylink", 0700);
    (void)mkdir(SB_USER_DIR, 0700);
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.wav", SB_USER_DIR, safe);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -3;
    size_t off = 0;
    while (off < wav_len) {
        ssize_t w = write(fd, wav_data + off, wav_len - off);
        if (w <= 0) { close(fd); (void)unlink(path); return -4; }
        off += (size_t)w;
    }
    close(fd);
    return 0;
}

int psn_soundboard_delete_custom_wav(const char *sound_id) {
    if (!sound_id || strncmp(sound_id, "u_", 2) != 0) return -1;
    char safe[40];
    sanitize_id(sound_id + 2, safe, sizeof(safe));
    if (!safe[0]) return -1;
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.wav", SB_USER_DIR, safe);
    return unlink(path);
}

void psn_voice_fx_set_preview(int on) {
    pthread_mutex_lock(&g_route_lock);
    if (!g_voice_route) atomic_store(&g_rn_reset,1);
    atomic_store(&g_preview_on,on && (g_preview_started || g_voice_route));
    if (!on && g_local_route) {
        ps5_audio_set_mode(AUDIO_MODE_IDLE);
        g_local_route=0;
    }
    pthread_mutex_unlock(&g_route_lock);
}

int psn_voice_fx_get_preview(void) {
    return atomic_load(&g_preview_on);
}

int psn_voice_fx_state_json(char *out, size_t cap) {
    if (!out || cap < 256) return -1;
    pthread_mutex_lock(&g_fx_lock);
    char cur_nm[64];
    json_escape(g_fx_cur.name, cur_nm, sizeof(cur_nm));
    size_t pos = 0;
    pos += (size_t)snprintf(out + pos, cap - pos,
        "{\"current\":{\"name\":\"%s\",\"enabled\":%d,\"pitch\":%d,\"robot_hz\":%d,"
        "\"robot_mix\":%d,\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d,\"reverb\":%d},"
        "\"preview\":%d,\"rnnoise\":%d,\"gate_db\":%d,\"sb_vol\":%d,\"sb_monitor\":%d,\"sb_playing\":\"%s\",\"presets\":[",
        cur_nm, g_fx_cur.enabled, g_fx_cur.pitch_cents, g_fx_cur.robot_hz,
        g_fx_cur.robot_mix, g_fx_cur.radio_mix, g_fx_cur.echo_ms, g_fx_cur.echo_mix,
        g_fx_cur.drive_pct, g_fx_cur.reverb_mix, atomic_load(&g_preview_on), psn_voice_fx_get_rnnoise(), g_gate_db, g_sb_vol_pct, g_sb_monitor,
        g_sb_playing ? g_sb_playing_id : "");

    for (int i = 0; i < NUM_FACTORY_PRESETS && pos + 200 < cap; ++i) {
        char nm[64];
        json_escape(kFactoryPresets[i].name, nm, sizeof(nm));
        pos += (size_t)snprintf(out + pos, cap - pos,
            "%s{\"name\":\"%s\",\"custom\":0,\"enabled\":%d,\"pitch\":%d,\"robot_hz\":%d,"
            "\"robot_mix\":%d,\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d,\"reverb\":%d}",
            i ? "," : "", nm, kFactoryPresets[i].enabled, kFactoryPresets[i].pitch_cents,
            kFactoryPresets[i].robot_hz, kFactoryPresets[i].robot_mix, kFactoryPresets[i].radio_mix,
            kFactoryPresets[i].echo_ms, kFactoryPresets[i].echo_mix, kFactoryPresets[i].drive_pct,
            kFactoryPresets[i].reverb_mix);
    }
    for (int i = 0; i < g_fx_custom_count && pos + 200 < cap; ++i) {
        char nm[64];
        json_escape(g_fx_custom[i].name, nm, sizeof(nm));
        pos += (size_t)snprintf(out + pos, cap - pos,
            ",{\"name\":\"%s\",\"custom\":1,\"enabled\":%d,\"pitch\":%d,\"robot_hz\":%d,"
            "\"robot_mix\":%d,\"radio\":%d,\"echo_ms\":%d,\"echo_mix\":%d,\"drive\":%d,\"reverb\":%d}",
            nm, g_fx_custom[i].enabled, g_fx_custom[i].pitch_cents, g_fx_custom[i].robot_hz,
            g_fx_custom[i].robot_mix, g_fx_custom[i].radio_mix, g_fx_custom[i].echo_ms,
            g_fx_custom[i].echo_mix, g_fx_custom[i].drive_pct, g_fx_custom[i].reverb_mix);
    }
    pos += (size_t)snprintf(out + pos, cap - pos, "],\"sounds\":[");

    sb_entry_t list[PSN_FX_MAX_SOUNDS];
    int ns = build_sound_catalog_locked(list, PSN_FX_MAX_SOUNDS);
    for (int i = 0; i < ns && pos + 140 < cap; ++i) {
        char id_e[96], lb_e[96];
        json_escape(list[i].id, id_e, sizeof(id_e));
        json_escape(list[i].label, lb_e, sizeof(lb_e));
        pos += (size_t)snprintf(out + pos, cap - pos,
            "%s{\"id\":\"%s\",\"label\":\"%s\",\"custom\":%d}",
            i ? "," : "", id_e, lb_e, list[i].is_custom);
    }
    pos += (size_t)snprintf(out + pos, cap - pos, "]}");
    pthread_mutex_unlock(&g_fx_lock);
    return (int)pos;
}
