// The stand-alone decoder test has no display simulator.
#include <unistd.h>
int sceKernelUsleep(unsigned usec) { return usleep(usec); }

#include <stdint.h>
void plnk_audio_write_media(const int16_t *samples, size_t count) {
    (void)samples;
    (void)count;
}
