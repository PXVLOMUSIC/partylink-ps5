#!/usr/bin/env bash
set -euo pipefail

export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
export PATH="$PS5_PAYLOAD_SDK/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
DEST_DIR="$REPO_ROOT/ps5-payload/third_party/mbedtls"

WORK_DIR="/tmp/build-mbedtls-ps5"
INSTALL_DIR="/tmp/mbedtls-ps5-install"

rm -rf "$WORK_DIR" "$INSTALL_DIR"
mkdir -p "$WORK_DIR" "$INSTALL_DIR"

TAR_URL="https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2"
echo "[build_mbedtls] Descargando mbedTLS v3.6.2..."
wget -q -O "$WORK_DIR/mbedtls-3.6.2.tar.bz2" "$TAR_URL"
tar -xjf "$WORK_DIR/mbedtls-3.6.2.tar.bz2" -C "$WORK_DIR"
SRC_DIR="$WORK_DIR/mbedtls-3.6.2"

# Habilitar DTLS-SRTP para WebRTC (Paso 4)
sed -i 's|^//#define MBEDTLS_SSL_DTLS_SRTP|#define MBEDTLS_SSL_DTLS_SRTP|' \
  "$SRC_DIR/include/mbedtls/mbedtls_config.h"

echo "[build_mbedtls] Configurando con prospero-cmake..."
prospero-cmake -S "$SRC_DIR" -B "$WORK_DIR/build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DENABLE_TESTING=OFF \
  -DENABLE_PROGRAMS=OFF \
  -DUSE_SHARED_MBEDTLS_LIBRARY=OFF \
  -DUSE_STATIC_MBEDTLS_LIBRARY=ON \
  -DMBEDTLS_FATAL_WARNINGS=OFF \
  -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR"

echo "[build_mbedtls] Compilando..."
cmake --build "$WORK_DIR/build" -j"$(nproc)"
cmake --install "$WORK_DIR/build"

rm -rf "$DEST_DIR/include" "$DEST_DIR/lib"
mkdir -p "$DEST_DIR/include" "$DEST_DIR/lib"
cp -r "$INSTALL_DIR/include/"* "$DEST_DIR/include/"
cp "$INSTALL_DIR/lib/libmbedtls.a" "$DEST_DIR/lib/libmbedtls.a"
cp "$INSTALL_DIR/lib/libmbedx509.a" "$DEST_DIR/lib/libmbedx509.a"
cp "$INSTALL_DIR/lib/libmbedcrypto.a" "$DEST_DIR/lib/libmbedcrypto.a"

echo "[build_mbedtls] Verificando librerías..."
ls -lh "$DEST_DIR/lib/"
FIRST_OBJ="$(ar t "$DEST_DIR/lib/libmbedtls.a" | head -n 1)"
(cd "$WORK_DIR" && ar x "$DEST_DIR/lib/libmbedtls.a" "$FIRST_OBJ" && file "$FIRST_OBJ")

rm -rf "$WORK_DIR" "$INSTALL_DIR"
echo "[build_mbedtls] OK -> $DEST_DIR"
