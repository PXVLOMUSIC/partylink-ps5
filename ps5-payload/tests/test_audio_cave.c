#include "audio_cave_abi.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void *audio_cave_entry(void *arg);

static audio_cave_ctx_t *g_ctx = NULL;
static uint32_t g_mock_in_rate = 48000u;
static int g_in_calls = 0;
static int g_out_calls = 0;
static int g_in_closed = 0;
static int g_out_closed = 0;
static int16_t g_last_out_sample = 0;
static int16_t g_max_out_sample = 0;

static int mock_out_init(void) { return 0; }
static int mock_out_open(int32_t uid, int32_t type, int32_t idx, uint32_t len, uint32_t freq, uint32_t param) {
    (void)uid; (void)idx; (void)len; (void)freq; (void)param;
    if (type == 2) return 512; /* VOICE */
    return -1;
}
static int mock_out_setvol(int32_t h, uint32_t flag, int32_t *vol) {
    (void)h; (void)flag; (void)vol;
    return 0;
}
static int mock_out_output(int32_t h, const void *ptr) {
    assert(h == 512);
    const int16_t *st = (const int16_t *)ptr;
    for (int i = 0; i < 256; ++i) {
        assert(st[2 * i] == st[2 * i + 1]);
        int16_t a = st[2 * i] < 0 ? (int16_t)-st[2 * i] : st[2 * i];
        if (a > g_max_out_sample) g_max_out_sample = a;
    }
    g_last_out_sample = st[0];
    g_out_calls++;
    return 0;
}
static int mock_out_close(int32_t h) {
    assert(h == 512);
    g_out_closed = 1;
    return 0;
}

static int mock_in_init(void) { return 0; }
static int mock_in_open(int32_t uid, int32_t type, int32_t idx, uint32_t len, uint32_t freq, uint32_t param) {
    (void)uid; (void)type; (void)idx; (void)param;
    assert(len == 256u);
    if (freq == g_mock_in_rate) return 0x30000007;
    return (int)0x80260103u;
}
static int g_idle_loops = 0;

static int mock_in_input(int32_t h, void *ptr) {
    assert(h == 0x30000007);
    int16_t *buf = (int16_t *)ptr;
    for (int i = 0; i < 256; ++i) {
        buf[i] = (g_in_calls == 0) ? 10000 : 32000;
    }
    g_in_calls++;
    if (g_ctx->mode == AUDIO_MODE_IDLE && g_in_calls >= 3) g_ctx->stop_req = 1;
    if (g_ctx->mode == AUDIO_MODE_LOOPBACK || g_ctx->mode == AUDIO_MODE_BRIDGE) {
        if (g_ctx->chime_enabled && g_mock_in_rate == 48000u) {
            if (g_in_calls >= 45 + 3) {
                g_ctx->stop_req = 1;
            }
        } else if (g_in_calls >= 3) {
            g_ctx->stop_req = 1;
        }
    }
    return 256;
}
static int mock_in_silent(int32_t h) {
    (void)h;
    return 0;
}
static int mock_in_close(int32_t h) {
    assert(h == 0x30000007);
    g_in_closed = 1;
    return 0;
}
static int mock_usleep(uint32_t u) {
    (void)u;
    if (g_ctx && g_ctx->mode == AUDIO_MODE_IDLE) {
        g_idle_loops++;
        if (g_idle_loops >= 3) {
            g_ctx->stop_req = 1;
        }
    }
    return 0;
}

static void init_ctx(audio_cave_ctx_t *ctx, int chime) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->fn_out_init = (uint64_t)(uintptr_t)mock_out_init;
    ctx->fn_out_open = (uint64_t)(uintptr_t)mock_out_open;
    ctx->fn_out_output = (uint64_t)(uintptr_t)mock_out_output;
    ctx->fn_out_setvol = (uint64_t)(uintptr_t)mock_out_setvol;
    ctx->fn_out_close = (uint64_t)(uintptr_t)mock_out_close;
    ctx->fn_in_init = (uint64_t)(uintptr_t)mock_in_init;
    ctx->fn_in_open = (uint64_t)(uintptr_t)mock_in_open;
    ctx->fn_in_input = (uint64_t)(uintptr_t)mock_in_input;
    ctx->fn_in_silent = (uint64_t)(uintptr_t)mock_in_silent;
    ctx->fn_in_close = (uint64_t)(uintptr_t)mock_in_close;
    ctx->fn_usleep = (uint64_t)(uintptr_t)mock_usleep;
    ctx->user_id = 0x14dae077;
    ctx->mode = AUDIO_MODE_LOOPBACK;
    ctx->gain_q8 = 218; /* ~0.85 */
    ctx->chime_enabled = chime;
    for (int i = 0; i < 64; ++i) {
        ctx->sine_lut[i] = (int16_t)(sin(6.283185307179586 * i / 64.0) * 32767.0);
    }
    g_ctx = ctx;
    g_in_calls = 0;
    g_out_calls = 0;
    g_idle_loops = 0;
    g_in_closed = 0;
    g_out_closed = 0;
    g_last_out_sample = 0;
    g_max_out_sample = 0;
}

int main(void) {
    audio_cave_ctx_t ctx;

    /* Test 1: 48 kHz mono/256 + chime (drena mic) + soft-clip */
    g_mock_in_rate = 48000u;
    init_ctx(&ctx, 1);
    audio_cave_entry(&ctx);
    assert(ctx.ready == 1);
    assert(ctx.done == 1);
    assert(ctx.in_rate == 48000u);
    assert(ctx.out_port_type == 2);
    assert(ctx.mic_peak == 32000);
    assert(ctx.frames_ok == 3u);
    assert(g_in_calls == 45 + 3);
    assert(g_out_calls == 45 + 3); /* 45 chime + 3 audio */
    assert(g_max_out_sample > 8000 && g_max_out_sample < 32767);
    assert(g_in_closed == 1 && g_out_closed == 1);

    /* Test 2: fallback 16 kHz mono/256 -> upsampling x3 */
    g_mock_in_rate = 16000u;
    init_ctx(&ctx, 0);
    audio_cave_entry(&ctx);
    assert(ctx.ready == 1);
    assert(ctx.done == 1);
    assert(ctx.in_rate == 16000u);
    assert(ctx.frames_ok == 9u); /* 3 * 3 bloques */
    assert(g_out_calls == 9);
    assert(g_in_closed == 1 && g_out_closed == 1);

    /* En espera se mide el nivel del micro, sin reproducir ni transmitir. */
    g_mock_in_rate = 48000u;
    init_ctx(&ctx, 0);
    ctx.mode = AUDIO_MODE_IDLE;
    audio_cave_entry(&ctx);
    assert(ctx.ready == 1 && ctx.done == 1);
    assert(g_in_calls == 3 && g_out_calls == 0);
    assert(ctx.mic_peak == 32000 && ctx.mic_wpos == 0);

    /* Test 4: AUDIO_MODE_BRIDGE anillos SPSC mic_ring / spk_ring + underrun */
    g_mock_in_rate = 48000u;
    init_ctx(&ctx, 0);
    ctx.mode = AUDIO_MODE_BRIDGE;
    ctx.gain_q8 = 256;
    for (uint32_t i = 0; i < 512u; ++i) {
        ctx.spk_ring[i] = 12000;
    }
    ctx.spk_wpos = 512u;
    audio_cave_entry(&ctx);
    assert(ctx.ready == 1 && ctx.done == 1);
    assert(ctx.mic_wpos == 3u * 256u);
    assert(ctx.spk_rpos == 512u);
    assert(ctx.underruns == 1u);
    assert(ctx.frames_ok == 3u);
    assert(g_last_out_sample == 0);

    printf("ALL_TESTS_PASSED\n");
    return 0;
}
