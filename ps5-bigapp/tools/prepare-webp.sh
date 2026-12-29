#!/usr/bin/env bash
# Build the maintained upstream WebP decoder for PS5 and the Linux tests.
set -eu
cd "$(dirname "$0")/.."
root=$PWD
platform=${1:-ps5}
case "$platform" in ps5|host) ;; *) exit 2;; esac
deps=build/webp
mkdir -p "$deps"
archive="$deps/libwebp-1.6.0.tar.gz"
if [[ ! -s "$archive" ]]; then
    curl -fsSL --retry 2 -o "$archive.tmp" https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz
    mv -- "$archive.tmp" "$archive"
fi
printf '%s  %s\n' e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564 "$archive" | sha256sum --check
if [[ ! -d "$deps/libwebp-1.6.0" ]]; then tar -xf "$archive" -C "$deps"; fi
flags=()
if [[ $platform == ps5 ]]; then
    export PS5_PAYLOAD_SDK="$root/.deps/native/ps5-payload-sdk"
    flags=(-DCMAKE_SYSTEM_NAME=FreeBSD -DCMAKE_SYSTEM_PROCESSOR=x86_64
           -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY
           "-DCMAKE_C_COMPILER=$root/tooling/prospero-clang18"
           "-DCMAKE_C_FLAGS=-ffunction-sections -fdata-sections"
           -DCMAKE_AR="$(command -v llvm-ar-18)" -DCMAKE_RANLIB="$(command -v llvm-ranlib-18)")
fi
cmake -S "$deps/libwebp-1.6.0" -B "$deps/$platform" "${flags[@]}" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DWEBP_ENABLE_SIMD=OFF -DWEBP_USE_THREAD=OFF \
    -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
    -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF \
    -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_LIBWEBPMUX=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF
cmake --build "$deps/$platform" --target webpdecoder -j 4
