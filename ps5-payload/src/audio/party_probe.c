#include "net_log.h"
#include "ps5_pt.h"

#include <errno.h>
#include <ps5/kernel.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int sceUserServiceInitialize(void *settings);
int sceUserServiceGetLoginUserIdList(int32_t ids[4]);
int sceUserServiceGetInitialUser(int32_t *user_id);
int sceUserServiceGetForegroundUser(int32_t *user_id);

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

int main(void) {
    (void)net_log_init(NULL, 9099);

    const char *target_name = getenv("PSN_TARGET_PROC");
    if (!target_name || !target_name[0]) {
        target_name = "ScePartyDaemon";
    }

    (void)sceUserServiceInitialize(NULL);
    int32_t login_uid = resolve_user_id();

    pid_t tpid = ps5_pt_find_pid(target_name);
    net_log_printf("[party_probe] target='%s' pid=%d login_uid=0x%08x",
                   target_name, (int)tpid, (unsigned)login_uid);
    if (tpid <= 0) {
        net_log_printf("[party_probe] ERROR: proceso objetivo no encontrado");
        net_log_close();
        return 1;
    }

    uint32_t h_out = 0, h_in = 0;
    if (kernel_dynlib_handle(tpid, "libSceAudioOut.sprx", &h_out) != 0 ||
        kernel_dynlib_handle(tpid, "libSceAudioIn.sprx", &h_in) != 0) {
        net_log_printf("[party_probe] ERROR: libSceAudioOut/In no cargadas en pid=%d", (int)tpid);
        net_log_close();
        return 1;
    }

    intptr_t fn_out_open  = kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutOpen");
    intptr_t fn_out_close = kernel_dynlib_dlsym(tpid, h_out, "sceAudioOutClose");
    intptr_t fn_in_init   = kernel_dynlib_dlsym(tpid, h_in,  "sceAudioInInit");
    intptr_t fn_in_open   = kernel_dynlib_dlsym(tpid, h_in,  "sceAudioInOpen");
    intptr_t fn_in_silent = kernel_dynlib_dlsym(tpid, h_in,  "sceAudioInGetSilentState");
    intptr_t fn_in_close  = kernel_dynlib_dlsym(tpid, h_in,  "sceAudioInClose");

    net_log_printf("[party_probe] syms outOpen=0x%lx inInit=0x%lx inOpen=0x%lx inSilent=0x%lx",
                   (unsigned long)fn_out_open, (unsigned long)fn_in_init,
                   (unsigned long)fn_in_open, (unsigned long)fn_in_silent);

    if (!fn_out_open || !fn_out_close || !fn_in_init || !fn_in_open || !fn_in_close) {
        net_log_printf("[party_probe] ERROR: faltan simbolos en target_pid");
        net_log_close();
        return 1;
    }

    if (ps5_pt_attach(tpid) != 0) {
        net_log_printf("[party_probe] ERROR ps5_pt_attach: %s (errno=%d)",
                       strerror(errno), errno);
        net_log_close();
        return 1;
    }

    uint8_t trap_byte = 0xCC;
    size_t trap_map_len = 0;
    intptr_t trap_addr = ps5_pt_alloc_code(tpid, &trap_byte, 1u, &trap_map_len);
    if (!trap_addr) {
        net_log_printf("[party_probe] ERROR ps5_pt_alloc_code(trap)");
        (void)ps5_pt_detach(tpid, 0);
        net_log_close();
        return 1;
    }

    int64_t rax = -1;

    /* 1. sceAudioOutOpen(login_uid, VOICE=2, 0, 256, 48000, S16_STEREO=1) */
    if (ps5_pt_call_trap(tpid, trap_addr, fn_out_open,
                         (uint64_t)(uint32_t)login_uid, 2ULL, 0ULL,
                         256ULL, 48000ULL, 1ULL, &rax) == 0) {
        int32_t oh = (int32_t)rax;
        net_log_printf("[party_probe] OUT(VOICE, 48k/256) -> %d (0x%08x)", oh, (unsigned)oh);
        if (oh >= 0) {
            int64_t crc = 0;
            (void)ps5_pt_call_trap(tpid, trap_addr, fn_out_close,
                                   (uint64_t)(uint32_t)oh, 0, 0, 0, 0, 0, &crc);
        }
    } else {
        net_log_printf("[party_probe] OUT(VOICE) call_trap FAIL");
    }

    /* 2. sceAudioInInit() */
    if (ps5_pt_call_trap(tpid, trap_addr, fn_in_init, 0, 0, 0, 0, 0, 0, &rax) == 0) {
        net_log_printf("[party_probe] IN_INIT -> 0x%08x", (unsigned)(int32_t)rax);
    } else {
        net_log_printf("[party_probe] IN_INIT call_trap FAIL");
    }

    /* 3. sceAudioInOpen(login_uid, VOICE_CHAT=0, 0, 256, 48000, MONO=0) */
    if (ps5_pt_call_trap(tpid, trap_addr, fn_in_open,
                         (uint64_t)(uint32_t)login_uid, 0ULL, 0ULL,
                         256ULL, 48000ULL, 0ULL, &rax) == 0) {
        int32_t ih = (int32_t)rax;
        int32_t silent = -999;
        if (ih >= 0 && fn_in_silent) {
            int64_t srax = 0;
            if (ps5_pt_call_trap(tpid, trap_addr, fn_in_silent,
                                 (uint64_t)(uint32_t)ih, 0, 0, 0, 0, 0, &srax) == 0) {
                silent = (int32_t)srax;
            }
        }
        net_log_printf("[party_probe] IN(VOICE_CHAT, 48k/256) -> %d (0x%08x) silent=0x%x",
                       ih, (unsigned)ih, (unsigned)silent);
        if (ih >= 0) {
            int64_t crc = 0;
            (void)ps5_pt_call_trap(tpid, trap_addr, fn_in_close,
                                   (uint64_t)(uint32_t)ih, 0, 0, 0, 0, 0, &crc);
        }
    } else {
        net_log_printf("[party_probe] IN(48k/256) call_trap FAIL");
    }

    /* 4. sceAudioInOpen(login_uid, VOICE_CHAT=0, 0, 256, 16000, MONO=0) */
    if (ps5_pt_call_trap(tpid, trap_addr, fn_in_open,
                         (uint64_t)(uint32_t)login_uid, 0ULL, 0ULL,
                         256ULL, 16000ULL, 0ULL, &rax) == 0) {
        int32_t ih = (int32_t)rax;
        int32_t silent = -999;
        if (ih >= 0 && fn_in_silent) {
            int64_t srax = 0;
            if (ps5_pt_call_trap(tpid, trap_addr, fn_in_silent,
                                 (uint64_t)(uint32_t)ih, 0, 0, 0, 0, 0, &srax) == 0) {
                silent = (int32_t)srax;
            }
        }
        net_log_printf("[party_probe] IN(VOICE_CHAT, 16k/256) -> %d (0x%08x) silent=0x%x",
                       ih, (unsigned)ih, (unsigned)silent);
        if (ih >= 0) {
            int64_t crc = 0;
            (void)ps5_pt_call_trap(tpid, trap_addr, fn_in_close,
                                   (uint64_t)(uint32_t)ih, 0, 0, 0, 0, 0, &crc);
        }
    } else {
        net_log_printf("[party_probe] IN(16k/256) call_trap FAIL");
    }

    (void)ps5_pt_munmap(tpid, trap_addr, trap_map_len);
    (void)ps5_pt_detach(tpid, 0);
    net_log_printf("[party_probe] done");
    net_log_close();
    return 0;
}
