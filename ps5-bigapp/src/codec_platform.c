#include <time.h>
#include <langinfo.h>
#include <stdlib.h>
#include <assert.h>
// Single-threaded FFmpeg build, UTF-8 locale.
struct tm *gmtime_r(const time_t *clock,struct tm *dst) {
    struct tm *value=gmtime(clock); if(!value) return NULL;
    *dst=*value; return dst;
}
struct tm *localtime_r(const time_t *clock,struct tm *dst) {
    struct tm *value=localtime(clock); if(!value) return NULL;
    *dst=*value; return dst;
}
int ___mb_cur_max(void) { return 4; }
char *nl_langinfo(nl_item code) { static char utf[]="UTF-8",empty[]=""; return code==CODESET?utf:empty; }
void __assert(const char *func,const char *file,int line,const char *expr) {
    (void)func; (void)file; (void)line; (void)expr;
    abort();
}
