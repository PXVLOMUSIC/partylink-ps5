#!/usr/bin/env bash
set -eu
deps=build/pair-host-mbedtls
if [[ ! -s "$deps/library/libmbedtls.a" ]]; then
    echo "Missing host mbed TLS 3.6.2 archives in $deps" >&2
    exit 1
fi
gcc -O1 -g -DPLNK_EMBEDDED -DPLNK_PAIR_DIR='"."' -fsanitize=address,undefined -no-pie -pthread \
    -Ibuild/standalone/include -I"$deps/include" tests/mobile.c src/mobile.c src/mobile_pair.c src/mobile_cert.c \
    "$deps/library/"{libmbedtls.a,libmbedx509.a,libmbedcrypto.a} -o build/test-mobile
