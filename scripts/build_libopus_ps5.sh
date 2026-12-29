#!/usr/bin/env bash
set -euo pipefail

export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-/opt/ps5-payload-sdk}"
export PATH="$PS5_PAYLOAD_SDK/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
DEST_DIR="$REPO_ROOT/ps5-payload/third_party/opus"

WORK_DIR="/tmp/build-opus-ps5"
INSTALL_DIR="/tmp/opus-ps5-install"

rm -rf "$WORK_DIR" "$INSTALL_DIR"
mkdir -p "$WORK_DIR" "$INSTALL_DIR"

TAR_URL="https://github.com/xiph/opus/archive/refs/tags/v1.5.2.tar.gz"
echo "[build_libopus] Descargando Opus v1.5.2..."
wget -q -O "$WORK_DIR/opus-1.5.2.tar.gz" "$TAR_URL"
tar -xzf "$WORK_DIR/opus-1.5.2.tar.gz" -C "$WORK_DIR"
SRC_DIR="$WORK_DIR/opus-1.5.2"

echo "[build_libopus] Configurando con prospero-cmake..."
prospero-cmake -S "$SRC_DIR" -B "$WORK_DIR/build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=OFF \
  -DOPUS_BUILD_TESTING=OFF \
  -DOPUS_BUILD_PROGRAMS=OFF \
  -DOPUS_INSTALL_PKG_CONFIG_MODULE=OFF \
  -DOPUS_INSTALL_CMAKE_CONFIG_MODULE=OFF \
  -DOPUS_X86_MAY_HAVE_SSE=OFF \
  -DOPUS_X86_MAY_HAVE_SSE2=OFF \
  -DOPUS_X86_MAY_HAVE_SSE4_1=OFF \
  -DOPUS_X86_MAY_HAVE_AVX=OFF \
  -DOPUS_X86_MAY_HAVE_AVX2=OFF \
  -DOPUS_X86_PRESUME_SSE=OFF \
  -DOPUS_X86_PRESUME_SSE2=OFF \
  -DOPUS_X86_PRESUME_SSE4_1=OFF \
  -DOPUS_X86_PRESUME_AVX=OFF \
  -DOPUS_X86_PRESUME_AVX2=OFF \
  -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR"

echo "[build_libopus] Compilando..."
cmake --build "$WORK_DIR/build" -j"$(nproc)"
cmake --install "$WORK_DIR/build"

rm -rf "$DEST_DIR/include" "$DEST_DIR/lib"
mkdir -p "$DEST_DIR/include" "$DEST_DIR/lib"
cp -r "$INSTALL_DIR/include/"* "$DEST_DIR/include/"
cp "$INSTALL_DIR/lib/libopus.a" "$DEST_DIR/lib/libopus.a"

echo "[build_libopus] Verificando libopus.a..."
ls -lh "$DEST_DIR/lib/libopus.a"
FIRST_OBJ="$(ar t "$DEST_DIR/lib/libopus.a" | head -n 1)"
(cd "$WORK_DIR" && ar x "$DEST_DIR/lib/libopus.a" "$FIRST_OBJ" && file "$FIRST_OBJ")

rm -rf "$WORK_DIR" "$INSTALL_DIR"
echo "[build_libopus] OK -> $DEST_DIR"
