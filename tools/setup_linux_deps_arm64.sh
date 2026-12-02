#!/bin/bash
# ARM64 (aarch64) Linux dependencies for the Android investigation (docs/ANDROID_PORT.md), cross-built
# on x86-64 into build/deps-linux-arm64 with the same pinned sources as tools/setup_linux_deps.sh:
# vkd3d 1.19 (+ clip distance patch), SDL3 3.4.18 (no X11/Wayland: the qemu tests run headless),
# DXVK 3.1.1 native and FFmpeg (tools/build_xma_codec.py with TENCHU_FFMPEG_CROSS).
# Needs Ubuntu's crossbuild-essential-arm64, meson, ninja, cmake, glslang, pkg-config, nasm.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CROSS=aarch64-linux-gnu
DEPS="${TENCHU_DEPS_DIR:-$ROOT/build/deps-linux-arm64}"
WORK="${TENCHU_DEPS_WORK:-$HOME/tenchu-deps}"
SRC="$WORK/src"          # downloads, shared with the x86-64 dependencies
BUILD="$WORK/arm64"      # build trees
JOBS="$(nproc)"
command -v $CROSS-g++ >/dev/null || { echo "Install crossbuild-essential-arm64 first" >&2; exit 1; }
mkdir -p "$DEPS" "$SRC" "$BUILD"

fetch() {  # url file sha256
  local file="$SRC/$2"
  [ -f "$file" ] || curl -fsSL "$1" -o "$file.part" && { [ -f "$file" ] || mv "$file.part" "$file"; }
  echo "$3  $file" | sha256sum -c --quiet - || { echo "checksum mismatch: $file" >&2; exit 1; }
}

# ---- SDL3 (first: DXVK's window integration builds against it) ----------------------------
if [ "$(cat "$DEPS/SDL3/VERSION" 2>/dev/null)" != 3.4.18 ]; then
  fetch https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz SDL3-3.4.18.tar.gz \
    9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
  rm -rf "$BUILD/SDL3-3.4.18" "$BUILD/SDL3-build" "$DEPS/SDL3" && tar xf "$SRC/SDL3-3.4.18.tar.gz" -C "$BUILD"
  cmake -S "$BUILD/SDL3-3.4.18" -B "$BUILD/SDL3-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
    -DCMAKE_C_COMPILER=$CROSS-gcc -DCMAKE_CXX_COMPILER=$CROSS-g++ \
    -DCMAKE_INSTALL_PREFIX="$DEPS/SDL3" -DCMAKE_INSTALL_LIBDIR=lib -DSDL_TESTS=OFF -DSDL_STATIC=OFF \
    -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF -DSDL_OPENGL=OFF \
    -DSDL_OPENGLES=OFF -DSDL_PIPEWIRE=OFF -DSDL_PULSEAUDIO=OFF -DSDL_ALSA=OFF -DSDL_JACK=OFF \
    -DSDL_SNDIO=OFF -DSDL_IBUS=OFF -DSDL_HIDAPI_LIBUSB=OFF >/dev/null
  cmake --build "$BUILD/SDL3-build" >/dev/null && cmake --install "$BUILD/SDL3-build" >/dev/null
  cp "$BUILD/SDL3-3.4.18/LICENSE.txt" "$DEPS/SDL3/LICENSE.txt"
  echo 3.4.18 > "$DEPS/SDL3/VERSION"
fi

# ---- vkd3d -------------------------------------------------------------------------------
if [ ! -f "$DEPS/vkd3d/lib/libvkd3d-shader.so.1" ]; then
  fetch https://dl.winehq.org/vkd3d/source/vkd3d-1.19.tar.xz vkd3d-1.19.tar.xz \
    034613605baab8ba84674f8d272cf22b5e86bc6bc03fc5728ef9bce07308baa6
  fetch https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.3.290.tar.gz \
    Vulkan-Headers-1.3.290.tar.gz f38a653bf93cab7a2a229a53d2d53b1cba9a2819e4c0a7de13c54085bde9bcf5
  fetch https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.3.290.0.tar.gz \
    SPIRV-Headers-1.3.290.0.tar.gz 1b9ff8a33e07814671dee61fe246c67ccbcfc9be6581f229e251784499700e24
  rm -rf "$BUILD/Vulkan-Headers-1.3.290" "$BUILD/SPIRV-Headers-vulkan-sdk-1.3.290.0" "$BUILD/vkd3d-1.19"
  tar xf "$SRC/Vulkan-Headers-1.3.290.tar.gz" -C "$BUILD"
  tar xf "$SRC/SPIRV-Headers-1.3.290.0.tar.gz" -C "$BUILD"
  tar xf "$SRC/vkd3d-1.19.tar.xz" -C "$BUILD"
  (cd "$BUILD/vkd3d-1.19" && patch -p1 < "$ROOT/tools/patches/vkd3d-clipdistance.patch" >/dev/null &&
   # vkd3d loads Vulkan at runtime by this name: no ARM64 libvulkan is needed to build it.
   ./configure --host=$CROSS --prefix="$DEPS/vkd3d" --libdir="$DEPS/vkd3d/lib" --disable-tests --disable-demos \
     ac_cv_lib_soname_vulkan=libvulkan.so.1 \
     CPPFLAGS="-I$BUILD/Vulkan-Headers-1.3.290/include -I$BUILD/SPIRV-Headers-vulkan-sdk-1.3.290.0/include" >/dev/null &&
   make -j"$JOBS" >/dev/null && make install >/dev/null)
  cp "$BUILD/vkd3d-1.19/COPYING" "$DEPS/vkd3d/COPYING"
fi

# ---- DXVK native -------------------------------------------------------------------------
if [ ! -f "$DEPS/dxvk/lib/libdxvk_d3d11.so.0" ]; then
  if [ ! -d "$WORK/dxvk-src" ]; then
    git clone -q --depth 1 --branch v3.1.1 --recurse-submodules --shallow-submodules \
      https://github.com/doitsujin/dxvk.git "$WORK/dxvk-src"
  fi
  [ "$(git -C "$WORK/dxvk-src" rev-parse HEAD)" = b1a1c99ab52b687cf950d62c88bc2fa316b41663 ] ||
    { echo "unexpected DXVK commit" >&2; exit 1; }
  cat > "$BUILD/aarch64.meson" <<EOF
[binaries]
c = '$CROSS-gcc'
cpp = '$CROSS-g++'
ar = '$CROSS-ar'
strip = '$CROSS-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$DEPS/SDL3/lib/pkgconfig'
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF
  (cd "$WORK/dxvk-src" && rm -rf build-arm64 &&
   meson setup build-arm64 --cross-file "$BUILD/aarch64.meson" --buildtype=release --prefix="$DEPS/dxvk" \
     --libdir=lib -Dnative_sdl3=enabled -Dnative_sdl2=disabled -Dnative_glfw=disabled >/dev/null &&
   ninja -C build-arm64 >/dev/null && ninja -C build-arm64 install >/dev/null)
  cp "$WORK/dxvk-src/LICENSE" "$DEPS/dxvk/LICENSE"
fi

# ---- FFmpeg ------------------------------------------------------------------------------
[ -f "$DEPS/ffmpeg/include/libavcodec/avcodec.h" ] ||
  TENCHU_DEPS_DIR="$DEPS" TENCHU_DEPS_WORK="$WORK" TENCHU_FFMPEG_CROSS=$CROSS python3 "$ROOT/tools/build_xma_codec.py"
echo "ARM64 Linux dependencies ready in $DEPS"
