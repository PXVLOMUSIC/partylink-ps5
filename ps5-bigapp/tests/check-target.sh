set -eu
flags="-no-pie -Wl,--gc-sections -O2"
decoder="build/obj/src_video.c.o build/ff/mov-ps5/libavformat/libavformat.a build/ff/mov-ps5/libavcodec/libavcodec.a build/ff/mov-ps5/libavutil/libavutil.a"
gcc $flags tests/video_sleep.c tests/video_sim.c tests/target_stdio.c $decoder -lm -o build/target-decoder
timeout 15 build/target-decoder
gcc $flags -Wl,--wrap=open,--wrap=gettimeofday tests/boot_sim.c tests/target_stdio.c build/obj/src_main.cpp.o build/obj/src_third_party_qrcodegen.c.o build/obj/src_chat_image.c.o $decoder build/webp/ps5/libwebpdecoder.a -lm -o build/target-boot
timeout 10 build/target-boot
NO_SERVICE=1 timeout 10 build/target-boot
EXPIRED=1 timeout 10 build/target-boot
EXPIRED=1 DENIED=1 timeout 10 build/target-boot

NO_CACHE=1 timeout 10 build/target-boot
SWITCH_USER=1 timeout 10 build/target-boot
NO_ART=1 NO_CACHE=1 timeout 10 build/target-boot

# Exercise the packaged assets, independently of the source tree fixtures.
if [ -d dist/PPSA99501 ]; then
    (
        cd dist/PPSA99501
        if [ -f assets/images/avatars.dat ]; then
            STAGED_APP=1 timeout 10 ../../build/target-boot
        else
            STAGED_APP=1 NO_CACHE=1 timeout 10 ../../build/target-boot
        fi
        echo 'Staged asset check OK'
    )
fi
