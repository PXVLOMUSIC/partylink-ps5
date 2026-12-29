// The Linux runner supplies errno only. No fallback for unavailable console stdio.
#include <errno.h>
int *__error(void) { return &errno; }
