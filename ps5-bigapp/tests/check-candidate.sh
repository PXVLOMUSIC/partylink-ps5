#!/usr/bin/env bash
# Local preflight only. No deployment commands.
set -eu
cd "$(dirname "$0")/.."
sha256sum -c build/party-build.sha256
surface=tooling/native/runtime/api-surface.txt
runtime=build/v70-libc.prx
for f in "$runtime" build/v70.elf build/eboot.elf build/test.mp4 build/test.h264 build/avatars.dat; do
    test -s "$f" || { echo "Missing local reference $f" >&2; exit 1; }
done
python3 tests/check_startup.py build/v70.elf build/eboot.elf --social --mobile-net --audio-out --audio-in
python3 tests/check_runtime_exports.py build/v70.elf "$surface" "$runtime"
python3 tests/check_runtime_exports.py build/eboot.elf "$surface" "$runtime"
for old in build/rc1/eboot.elf build/rc2-validated.elf; do
    if [ -f "$old" ]; then
        if note=$(python3 tests/check_runtime_exports.py "$old" "$surface" "$runtime" 2>&1); then
            echo "Unexpected acceptance of $old" >&2
            exit 1
        fi
        echo "$note" | grep -q as8Od-tH1BI
        echo "$note" | grep -q smbQukfxYJM
        echo "$old rejected for the two known imports"
    fi
done
for item in assets/fonts/font_reg.ttf assets/fonts/font_bold.ttf assets/images/banner.jpg sce_sys/icon0.png; do
    cmp "$item" "dist/PPSA99500/$item"
done
test -s dist/PPSA99500/eboot.bin
test -s dist/PPSA99500/sce_module/libc.prx
python3 tests/check_package.py dist/PPSA99500
llvm-nm-18 build/llvm-pie.elf | awk '$3 == "ff_aac_decoder" { found=1 } END { if (!found) print "Missing AAC decoder" > "/dev/stderr"; exit !found }'
bash tests/check-entry.sh
bash tests/build-mobile-host.sh
timeout 15 python3 tests/check-mobile.py
timeout 20 python3 tests/check-pair-https.py
timeout 20 python3 tests/check-pair-autogen.py
service_root=${PARTYLINK_SERVICE_ROOT:-../ps5-payload}
gcc -std=gnu11 -O1 -g -no-pie -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -I"$service_root/include" -I"$service_root/third_party/opus/include" \
    -I"$service_root/third_party/mbedtls/include" -Wl,--gc-sections \
    "$service_root/tests/test_voice_negotiation.c" -pthread -o build/voice-negotiation-test
build/voice-negotiation-test
gcc -std=gnu11 -O1 -g -no-pie -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-format-truncation -I"$service_root/include" -Wl,--gc-sections \
    "$service_root/tests/test_voice_session.c" "$service_root/src/sys/psn_config.c" -pthread -o build/voice-session-test
build/voice-session-test
gcc -std=gnu11 -O1 -g -no-pie -ffunction-sections -fdata-sections -fsanitize=address,undefined \
    -Wno-format-truncation -I"$service_root/include" -Wl,--gc-sections \
    "$service_root/tests/test_party_discovery.c" "$service_root/src/sys/psn_config.c" -pthread -o build/party-discovery-test
build/party-discovery-test
bash tests/check-local-audio.sh
gcc -Wall -Wextra -Werror -fsanitize=address,undefined -no-pie tests/ambient_mix.c -o build/test-ambient-mix -lm
build/test-ambient-mix
bash tests/check-recovery.sh
bash tests/check-target.sh
bash tests/check-minimal.sh
sha256sum build/eboot.elf dist/PPSA99500/eboot.bin
