set -eu
inc="-Ibuild/ff/mov-host -Ibuild/ff/ffmpeg-7.1.6"
libs="build/ff/mov-host/libavformat/libavformat.a build/ff/mov-host/libavcodec/libavcodec.a build/ff/mov-host/libavutil/libavutil.a -lm"
flags="-no-pie -fsanitize=address,undefined -O1 -g -ffunction-sections -fdata-sections"
export ASAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1
gcc $flags $inc -c src/video.c -o build/video-min.o
if [ "${1:-all}" != ui ]; then
gcc $flags tests/video_sim.c build/video-min.o $libs -o build/min-video
build/min-video
fi
[ "${1:-all}" != video ] || exit 0
# 13x11 synthetic WebP with no user media.
base64 -d >build/test.webp <<'FIXTURE'
UklGRtQAAABXRUJQVlA4IMgAAABQAwCdASoNAAsAAgA0JbACdH8EBVewySkvxQJgBa/Ue2o0AADOLR8QO2kN1heCvWsrWhDOHEeq3NvvG4AfY0n+3/ak9T/H+xuy/rWEnwjmQr/5sDl2DGf1hRe1B6Ot8yRXF+na+jwuo/419lxdaY5ITeT/Ud2Se9/ZvEInXhVpL9/zEvsB39+TYNB45iRBJwHDj90942k2bp7/4t5aH/MXqP3+nB0iKBq1Pi2w9Bv+IpKzvCv6p25+K4qsP2/cTbjg3PHmRAAAAA==
FIXTURE
gcc $flags -Ibuild/webp/libwebp-1.6.0/src -c src/chat_image.c -o build/chat-image-min.o
g++ -std=c++20 $flags -Wl,--gc-sections tests/party_ui.cpp build/video-min.o build/chat-image-min.o $libs build/webp/host/libwebpdecoder.a -o build/min-ui
build/min-ui
python3 tests/http_sim.py
