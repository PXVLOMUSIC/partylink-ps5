// Adapt only external calls. Run our own final application offline.
#include "boot_sim.c"
#include <errno.h>
#include <sys/socket.h>
void host_env(void *args) { assert(*(int *)args==1); }
int host_atexit(void (*fn)(void)) { assert(fn); return 0; }
int host_socket(int domain,int type,int proto) {
    assert(frames && domain==2);
    if(getenv("MOBILE_LAN")) return socket(domain,type,proto);
    if(type==2){errno=ENETUNREACH;return -1;} // Simulate the missing LAN route.
    ++requested; return -1;
}

#include <unistd.h>
ssize_t host_read(int fd, void *data, size_t count) {
    if(fd==short_fd) {
        if(lseek(fd,0,SEEK_CUR)>0) return 0;
        return read(fd,data,1);
    }
    return read(fd,data,count);
}
