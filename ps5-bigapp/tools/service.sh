# Included in tools/build.sh. Only the application's own social/API sources.
service_root="${PARTYLINK_SERVICE_ROOT:-$root/../ps5-payload}"
local_service="$build/standalone"
mkdir -p "$local_service"
if [[ "$service_root" != "$local_service" ]]; then cp -r "$service_root/include" "$local_service/"; fi
cp -r "$service_root/third_party/mbedtls/include/"{mbedtls,psa} "$local_service/include/"
RN_DIR="$service_root/third_party/rnnoise"
for rn in denoise rnn rnn_data pitch celt_lpc kiss_fft; do
    src="$RN_DIR/$rn.c"
    obj="$local_service/rnnoise_$rn.o"
    PS5_PAYLOAD_SDK="$sdk_root" sh "$root/tooling/prospero-clang18" -std=gnu11 -O3 -fno-math-errno -fno-builtin-sin -fno-builtin-cos -ffunction-sections -fdata-sections -I"$RN_DIR" -c "$src" -o "$obj"
    objects+=("$obj")
done
for part in sys/psn_config audio/psn_voice_fx web/psn_ota web/psn_web psn/psn_api net/psn_http net/psn_share net/psn_ws net/psn_webrtc net/psn_srtp; do
    src="$service_root/src/$part.c"
    obj="$local_service/${part##*/}.o"
    PS5_PAYLOAD_SDK="$sdk_root" sh "$root/tooling/prospero-clang18" -std=gnu11 -O2 -ffunction-sections -fdata-sections -DPLNK_EMBEDDED -I"$service_root/include" -I"$service_root/third_party/mbedtls/include" -I"$service_root/third_party/opus/include" -I"$RN_DIR" -c "$src" -o "$obj"
    objects+=("$obj")
done
for lib in opus/lib/libopus.a mbedtls/lib/libmbedtls.a mbedtls/lib/libmbedx509.a mbedtls/lib/libmbedcrypto.a; do
    cp "$service_root/third_party/$lib" "$local_service/"
    archives+=("build/standalone/${lib##*/}")
done
# The target has no stderr object. Only redirect Opus diagnostic output,
# leaving application file I/O and the original archive intact.
llvm-objcopy-18 --redefine-sym __stderrp=plnk_opus_stderr --redefine-sym fprintf=plnk_opus_log "$local_service/libopus.a"
# Keep mbedTLS's memset function pointer local to the PIE. The implementation
# delegates to the original C library routine, avoiding an absolute import.
llvm-objcopy-18 --redefine-sym memset=plnk_lib_memset "$local_service/libmbedcrypto.a"
