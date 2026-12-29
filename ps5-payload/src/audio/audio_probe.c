#include "net_log.h"

#include <ps5/kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

static int is_target_proc(const char *comm) {
    return strcmp(comm, "ScePartyDaemon") == 0 ||
           strcmp(comm, "webrtc_daemon.self") == 0 ||
           strcmp(comm, "SceDiscordDaemon") == 0 ||
           strcmp(comm, "SceVoiceAndAgent") == 0 ||
           strcmp(comm, "SceShellUI") == 0;
}

static void check_proc_mods(pid_t pid, const char *comm) {
    const char *mods[] = {
        "libkernel.sprx",
        "libkernel_sys.sprx",
        "libSceLibcInternal.sprx",
        "libSceNet.sprx",
        "libSceUserService.sprx",
        "libSceAudioOut.sprx",
        "libSceAudioIn.sprx"
    };

    net_log_printf("=== %s (pid=%d) ===", comm, (int)pid);
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); ++i) {
        uint32_t h = 0;
        int rc = kernel_dynlib_handle(pid, mods[i], &h);
        if (rc == 0 && h != 0) {
            if (strcmp(mods[i], "libSceAudioIn.sprx") == 0) {
                intptr_t p = kernel_dynlib_dlsym(pid, h, "sceAudioInOpen");
                net_log_printf("  %s: h=0x%x sceAudioInOpen=0x%lx",
                               mods[i], h, (unsigned long)p);
            } else if (strcmp(mods[i], "libSceAudioOut.sprx") == 0) {
                intptr_t p = kernel_dynlib_dlsym(pid, h, "sceAudioOutOpen");
                net_log_printf("  %s: h=0x%x sceAudioOutOpen=0x%lx",
                               mods[i], h, (unsigned long)p);
            } else if (strcmp(mods[i], "libkernel.sprx") == 0 ||
                       strcmp(mods[i], "libkernel_sys.sprx") == 0) {
                intptr_t p_thr = kernel_dynlib_dlsym(pid, h, "scePthreadCreate");
                intptr_t p_pt  = kernel_dynlib_dlsym(pid, h, "pthread_create");
                intptr_t p_ls  = kernel_dynlib_dlsym(pid, h, "sceKernelLoadStartModule");
                net_log_printf("  %s: h=0x%x scePthreadCreate=0x%lx pthread_create=0x%lx LoadStart=0x%lx",
                               mods[i], h, (unsigned long)p_thr,
                               (unsigned long)p_pt, (unsigned long)p_ls);
            } else {
                net_log_printf("  %s: h=0x%x", mods[i], h);
            }
        } else {
            net_log_printf("  %s: NO (rc=%d)", mods[i], rc);
        }
    }
}

int main(void) {
    (void)net_log_init(NULL, 9099);
    net_log_printf("[probe4] start pid=%d", (int)getpid());

    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t buf_size = 0;
    if (sysctl(mib, 4, NULL, &buf_size, NULL, 0) == 0 && buf_size > 0) {
        void *buf = malloc(buf_size);
        if (buf && sysctl(mib, 4, buf, &buf_size, NULL, 0) == 0) {
            for (void *ptr = buf; ptr < (void *)((uint8_t *)buf + buf_size);) {
                struct kinfo_proc *ki = (struct kinfo_proc *)ptr;
                ptr = (uint8_t *)ptr + ki->ki_structsize;
                if (is_target_proc(ki->ki_comm)) {
                    check_proc_mods(ki->ki_pid, ki->ki_comm);
                }
            }
        }
        free(buf);
    }

    net_log_printf("[probe4] done");
    net_log_close();
    return 0;
}
