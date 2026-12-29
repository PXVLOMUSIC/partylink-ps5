#!/usr/bin/env bash
# Build the H.264 and AAC decoders, parsers and in-memory MOV demuxer. Use "host" for the Linux test runner.
set -eu
cd "$(dirname "$0")/.."
set -- "${1:-ps5}"
case "$1" in ps5|host) ;; *) exit 2;; esac
mkdir -p build/ff
(
cd build/ff
if [ ! -f ffmpeg.tar.xz ]; then
  curl -fLsS --retry 2 -o ffmpeg.tar.xz.tmp https://ffmpeg.org/releases/ffmpeg-7.1.6.tar.xz
  mv ffmpeg.tar.xz.tmp ffmpeg.tar.xz
fi
echo 'd1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f  ffmpeg.tar.xz' | sha256sum -c -
if [ ! -d ffmpeg-7.1.6 ]; then tar -xf ffmpeg.tar.xz; fi
)
set -eu
root=$PWD
export PATH="$root/build/ff/tools/usr/bin:$PATH"
mkdir -p build/ff/mov-$1
cd build/ff/mov-$1
opts=()
if [ "$1" = ps5 ]; then
opts=(--enable-small --enable-cross-compile --target-os=freebsd --arch=x86_64 --cc="$root/.deps/native/ps5-payload-sdk/bin/prospero-clang" --ar=llvm-ar-18 --ranlib=llvm-ranlib-18 --nm=llvm-nm-18 --strip=llvm-strip-18 --extra-cflags="-ffunction-sections -fdata-sections -fno-plt -fno-stack-protector -DPS5_HEADLESS_LOG -Dusleep=sceKernelUsleep")
fi
../ffmpeg-7.1.6/configure "${opts[@]}" --disable-everything --disable-autodetect --enable-decoder=h264,aac --enable-parser=h264,aac --disable-programs --disable-doc --disable-debug --enable-avformat --enable-demuxer=mov --disable-protocols --disable-avdevice --disable-avfilter --disable-swresample --disable-swscale --disable-postproc --disable-network --disable-pthreads --disable-w32threads --disable-os2threads --enable-pic --disable-shared --enable-static --disable-avx512 --disable-avx512icl >configure.log 2>&1 || { tail -14 configure.log; tail -12 ffbuild/config.log; exit 1; }
if [ "$1" = ps5 ]; then
  # Use FFmpeg's gettimeofday fallback and the same sleep call as the UI.
  sed -i -E 's/^(#define HAVE_(CLOCK_GETTIME|NANOSLEEP)) 1$/\1 0/' config.h
  grep -qx '#define HAVE_USLEEP 1' config.h
  grep -qx '#define HAVE_GETTIMEOFDAY 1' config.h
  # The native application has no terminal. Avoid linking terminal detection.
  sed -i 's/^#define HAVE_ISATTY 1$/#define HAVE_ISATTY 0/' config.h
  sed -i "s/^#define HAVE_ARC4RANDOM_BUF 1$/#define HAVE_ARC4RANDOM_BUF 0/" config.h
  # The console libc compatibility surface does not export getenv or __stderrp.
  # Silence FFmpeg's default log sink in the headless PS5 build so log.o keeps
  # no references to them.
  log_c=../ffmpeg-7.1.6/libavutil/log.c
  if ! grep -q 'PS5_HEADLESS_LOG' "$log_c"; then
    python3 - "$log_c" <<'PY'
import sys
path = sys.argv[1]
source = open(path, encoding="utf-8").read()
marker = '#include "thread.h"\n'
block = marker + """#ifdef PS5_HEADLESS_LOG
#define getenv(name) ((char *)0)
#define fprintf(...) 0
#define fputs(str, stream) 0
#undef stderr
#define stderr ((FILE *)0)
#endif
"""
if marker not in source:
    raise SystemExit("log.c include marker not found")
open(path, "w", encoding="utf-8").write(source.replace(marker, block, 1))
PY
  fi
fi
make -j5 libavformat/libavformat.a libavcodec/libavcodec.a libavutil/libavutil.a >compile.log 2>&1 || { tail -25 compile.log; exit 1; }
tail -5 compile.log
