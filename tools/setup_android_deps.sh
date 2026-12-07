#!/bin/bash
# Android dependencies (docs/ANDROID_PORT.md, step 2), cross-built with the NDK into
# build/deps-android-<abi>, from the same pinned sources as tools/setup_linux_deps_arm64.sh:
# SDL3 3.4.18 (its Java glue is used by android/), vkd3d 1.19 (+ clip distance patch), DXVK 3.1.1
# native and FFmpeg. Android packages only plain lib*.so files, so every library gets an
# unversioned name and soname (patchelf).
#   tools/setup_android_deps.sh [x86_64|arm64-v8a]     (ANDROID_NDK_HOME: the NDK)
# Needs meson, ninja, cmake, glslang, pkg-config, nasm, patchelf.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ABI="${1:-arm64-v8a}"
API=30  # Android 11: memfd_create, and ART's sigchain forwards SIGSEGV to our handlers
case "$ABI" in
  x86_64) ARCH=x86_64 ;;
  arm64-v8a) ARCH=aarch64 ;;
  *) echo "ABI must be x86_64 or arm64-v8a" >&2; exit 1 ;;
esac
TRIPLE=$ARCH-linux-android
NDK="${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to the NDK}"
TOOLS="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
export PATH="$TOOLS:$PATH"
CC="$TRIPLE$API-clang" CXX="$TRIPLE$API-clang++"
DEPS="${TENCHU_DEPS_DIR:-$ROOT/build/deps-android-$ABI}"
WORK="${TENCHU_DEPS_WORK:-$HOME/tenchu-deps}"
SRC="$WORK/src"
BUILD="$WORK/android-$ABI"
JOBS="$(nproc)"
mkdir -p "$DEPS" "$SRC" "$BUILD"

fetch() {  # url file sha256
  local file="$SRC/$2"
  [ -f "$file" ] || curl -fsSL "$1" -o "$file.part" && { [ -f "$file" ] || mv "$file.part" "$file"; }
  echo "$3  $file" | sha256sum -c --quiet - || { echo "checksum mismatch: $file" >&2; exit 1; }
}

# Renames lib/libX.so.N[.M] to lib/libX.so with that soname, and fixes every NEEDED entry.
unversion() {
  local lib
  for lib in "$@"; do
    local real plain
    real="$(readlink -f "$lib")"
    plain="${lib%%.so*}.so"
    [ "$real" = "$(readlink -f "$plain" 2>/dev/null)" ] && [ ! -L "$plain" ] && continue
    rm -f "$plain.tmp" && cp "$real" "$plain.tmp" && rm -f "${lib%%.so*}".so* && mv "$plain.tmp" "$plain"
    patchelf --set-soname "$(basename "$plain")" "$plain"
  done
}
fixneeded() {  # every lib in $DEPS: NEEDED libX.so.N -> libX.so
  local lib dep
  for lib in $(find "$DEPS" -name 'lib*.so' -type f); do
    for dep in $(patchelf --print-needed "$lib" | grep -E '\.so\.[0-9]' || true); do
      patchelf --replace-needed "$dep" "${dep%%.so*}.so" "$lib"
    done
  done
}

# ---- SDL3 --------------------------------------------------------------------------------
if [ "$(cat "$DEPS/SDL3/VERSION" 2>/dev/null)" != 3.4.18 ]; then
  fetch https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz SDL3-3.4.18.tar.gz \
    9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3
  rm -rf "$BUILD/SDL3-3.4.18" "$BUILD/SDL3-build" "$DEPS/SDL3" && tar xf "$SRC/SDL3-3.4.18.tar.gz" -C "$BUILD"
  cmake -S "$BUILD/SDL3-3.4.18" -B "$BUILD/SDL3-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=$ABI \
    -DANDROID_PLATFORM=$API -DCMAKE_INSTALL_PREFIX="$DEPS/SDL3" -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_TESTS=OFF -DSDL_STATIC=OFF >/dev/null
  cmake --build "$BUILD/SDL3-build" >/dev/null && cmake --install "$BUILD/SDL3-build" >/dev/null
  # The Java half of SDL's Android backend, compiled into the APK (android/).
  mkdir -p "$DEPS/SDL3/java" && cp -R "$BUILD/SDL3-3.4.18/android-project/app/src/main/java/org" "$DEPS/SDL3/java/"
  cp "$BUILD/SDL3-3.4.18/LICENSE.txt" "$DEPS/SDL3/LICENSE.txt"
  echo 3.4.18 > "$DEPS/SDL3/VERSION"
fi

# ---- vkd3d-shader ------------------------------------------------------------------------
if [ ! -f "$DEPS/vkd3d/lib/libvkd3d-shader.so" ]; then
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
   # Nothing from the build machine: its optional libraries (ncurses, XCB, OpenGL; GitHub's runner
   # has their headers) are host builds, so they are off and pkg-config sees no host packages.
   # (Metal is macOS-only and off anyway; --without-metal breaks 1.19's configure: am__fastdepOBJC.)
   PKG_CONFIG_LIBDIR="$BUILD/no-host-pkgconfig" PKG_CONFIG_PATH= \
   ./configure --host=$TRIPLE --prefix="$DEPS/vkd3d" --libdir="$DEPS/vkd3d/lib" --disable-tests --disable-demos \
     --without-ncurses --without-xcb --without-opengl --without-spirv-tools \
     CC=$CC CXX=$CXX AR=llvm-ar RANLIB=llvm-ranlib STRIP=llvm-strip ac_cv_lib_soname_vulkan=libvulkan.so \
     CPPFLAGS="-I$BUILD/Vulkan-Headers-1.3.290/include -I$BUILD/SPIRV-Headers-vulkan-sdk-1.3.290.0/include" >/dev/null &&
   make -j"$JOBS" >/dev/null && make install >/dev/null)
  rm -f "$DEPS"/vkd3d/lib/*.la "$DEPS"/vkd3d/lib/*.a  # libtool names Android libraries without versions
  cp "$BUILD/vkd3d-1.19/COPYING" "$DEPS/vkd3d/COPYING"
fi

# ---- DXVK native -------------------------------------------------------------------------
# Rebuilt when the Android patch changes (CI caches $DEPS).
DXVK_PATCH_SUM="$(sha256sum "$ROOT/tools/patches/dxvk-android.patch" | cut -c1-16)"
if [ ! -f "$DEPS/dxvk/lib/libdxvk_d3d11.so" ] || [ "$(cat "$DEPS/dxvk/PATCH" 2>/dev/null)" != "$DXVK_PATCH_SUM" ]; then
  [ -d "$WORK/dxvk-src" ] || git clone -q --depth 1 --branch v3.1.1 --recurse-submodules --shallow-submodules \
      https://github.com/doitsujin/dxvk.git "$WORK/dxvk-src"
  [ "$(git -C "$WORK/dxvk-src" rev-parse HEAD)" = b1a1c99ab52b687cf950d62c88bc2fa316b41663 ] ||
    { echo "unexpected DXVK commit" >&2; exit 1; }
  # Android patch (guarded by __ANDROID__, so the shared tree still builds for Linux unchanged).
  git -C "$WORK/dxvk-src" checkout -q -- . && git -C "$WORK/dxvk-src" apply "$ROOT/tools/patches/dxvk-android.patch"
  cat > "$BUILD/android.meson" <<EOF
[binaries]
c = '$TOOLS/$CC'
cpp = '$TOOLS/$CXX'
ar = '$TOOLS/llvm-ar'
strip = '$TOOLS/llvm-strip'
pkg-config = 'pkg-config'
[properties]
pkg_config_libdir = '$DEPS/SDL3/lib/pkgconfig'
[host_machine]
system = 'android'
cpu_family = '$ARCH'
cpu = '$ARCH'
endian = 'little'
EOF
  (cd "$WORK/dxvk-src" && rm -rf "build-android-$ABI" &&
   meson setup "build-android-$ABI" --cross-file "$BUILD/android.meson" --buildtype=release --prefix="$DEPS/dxvk" \
     --libdir=lib -Dnative_sdl3=enabled -Dnative_sdl2=disabled -Dnative_glfw=disabled >/dev/null &&
   ninja -C "build-android-$ABI" >/dev/null && ninja -C "build-android-$ABI" install >/dev/null)
  for lib in "$DEPS"/dxvk/lib/libdxvk_*.so.0; do [ -e "$lib" ] && unversion "$lib"; done
  cp "$WORK/dxvk-src/LICENSE" "$DEPS/dxvk/LICENSE"
  echo "$DXVK_PATCH_SUM" > "$DEPS/dxvk/PATCH"
fi

# ---- Turnip (Mesa's Vulkan driver for Adreno) and libadrenotools (arm64 only) -------------
# Qualcomm's own drivers on many phones fail DXVK (Vulkan 1.3, shaderInt64: issues #13, #17).
# The runtime loads Turnip with libadrenotools instead (runtime/platform/android_vulkan.cpp).
# android-strict=false: strict mode hides KHR extensions newer than API 30, among them three that
# DXVK requires (load_store_op_none, maintenance5/6; issue #17). Emulator Turnip builds do the same.
# Mesa is MIT, libadrenotools BSD-2-Clause.
MESA_TAG=mesa-26.3.1 MESA_COMMIT=fec8830e9c94b1d67f3d8469467d5529fb2978cd
TURNIP_BUILD="$MESA_TAG static-libc++ no-android-strict"  # bump when the build options change (CI caches $DEPS)
ADRENOTOOLS_COMMIT=8fae8ce254dfc1344527e05301e43f37dea2df80
ADRENOTOOLS_BUILD="$ADRENOTOOLS_COMMIT linkernsbypass"  # bump when what is installed changes
if [ "$ABI" = arm64-v8a ] && [ "$(cat "$DEPS/turnip/VERSION" 2>/dev/null)" != "$TURNIP_BUILD" ]; then
  [ -d "$WORK/mesa-src" ] || git clone -q --depth 1 --branch $MESA_TAG https://gitlab.freedesktop.org/mesa/mesa.git \
      "$WORK/mesa-src"
  [ "$(git -C "$WORK/mesa-src" rev-parse HEAD)" = $MESA_COMMIT ] || { echo "unexpected Mesa commit" >&2; exit 1; }
  cat > "$BUILD/mesa.meson" <<EOF
[binaries]
c = '$TOOLS/$CC'
cpp = '$TOOLS/$CXX'
ar = '$TOOLS/llvm-ar'
strip = '$TOOLS/llvm-strip'
[host_machine]
system = 'android'
cpu_family = '$ARCH'
cpu = '$ARCH'
endian = 'little'
[built-in options]
cpp_link_args = ['-static-libstdc++']
EOF
  (cd "$WORK/mesa-src" && rm -rf "build-android-$ABI" &&
   PKG_CONFIG_LIBDIR="$BUILD/no-host-pkgconfig" PKG_CONFIG_PATH= \
   meson setup "build-android-$ABI" --cross-file "$BUILD/mesa.meson" --buildtype=release --prefix="$DEPS/turnip" \
     --libdir=lib -Dplatforms=android -Dplatform-sdk-version=$API -Dandroid-strict=false -Dandroid-stub=true -Dandroid-libbacktrace=disabled \
     -Dgallium-drivers= -Dvulkan-drivers=freedreno -Dfreedreno-kmds=kgsl -Dvulkan-beta=true \
     -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dglx=disabled -Dgbm=disabled \
     -Dllvm=disabled -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
     -Dbuild-tests=false -Dstrip=true >/dev/null &&
   ninja -C "build-android-$ABI" src/freedreno/vulkan/libvulkan_freedreno.so >/dev/null)
  mkdir -p "$DEPS/turnip/lib"
  cp "$WORK/mesa-src/build-android-$ABI/src/freedreno/vulkan/libvulkan_freedreno.so" "$DEPS/turnip/lib/"
  cp "$WORK/mesa-src/docs/license.rst" "$DEPS/turnip/LICENSE.rst"
  # The APK carries no libc++_shared.so: libc++ is linked in.
  if patchelf --print-needed "$DEPS/turnip/lib/libvulkan_freedreno.so" | grep -q libc++_shared; then
    echo "Turnip still needs libc++_shared.so" >&2; exit 1
  fi
  echo "$TURNIP_BUILD" > "$DEPS/turnip/VERSION"
fi
if [ "$ABI" = arm64-v8a ] && [ "$(cat "$DEPS/adrenotools/VERSION" 2>/dev/null)" != "$ADRENOTOOLS_BUILD" ]; then
  [ -d "$WORK/adrenotools-src" ] || { git clone -q https://github.com/bylaws/libadrenotools.git "$WORK/adrenotools-src" &&
    git -C "$WORK/adrenotools-src" checkout -q $ADRENOTOOLS_COMMIT &&
    git -C "$WORK/adrenotools-src" submodule update -q --init --recursive; }
  [ "$(git -C "$WORK/adrenotools-src" rev-parse HEAD)" = $ADRENOTOOLS_COMMIT ] ||
    { echo "unexpected libadrenotools commit" >&2; exit 1; }
  rm -rf "$BUILD/adrenotools-build" "$DEPS/adrenotools"
  cmake -S "$WORK/adrenotools-src" -B "$BUILD/adrenotools-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=$ABI \
    -DANDROID_PLATFORM=$API >/dev/null
  cmake --build "$BUILD/adrenotools-build" >/dev/null
  mkdir -p "$DEPS/adrenotools/lib" "$DEPS/adrenotools/include"
  cp -R "$WORK/adrenotools-src/include/adrenotools" "$DEPS/adrenotools/include/"
  cp "$BUILD/adrenotools-build/libadrenotools.a" "$BUILD/adrenotools-build/lib/linkernsbypass/liblinkernsbypass.a" \
    "$DEPS/adrenotools/lib/"
  # The hook libraries adrenotools loads from the app's native library folder.
  find "$BUILD/adrenotools-build" -name 'lib*_hook.so' -o -name 'libhook_impl.so' | xargs -I{} cp {} "$DEPS/adrenotools/lib/"
  cp "$WORK/adrenotools-src/LICENSE" "$DEPS/adrenotools/LICENSE"
  echo "$ADRENOTOOLS_BUILD" > "$DEPS/adrenotools/VERSION"
fi

# ---- lavapipe (x86_64 only, opt-in: TENCHU_ANDROID_LAVAPIPE=1) ------------------------------
# The emulator's Vulkan (gfxstream) lacks robustness2, maintenance5/6 and load_store_op_none, so DXVK finds
# no GPU there. Mesa's CPU driver lavapipe has them all; app/android_soft_present.cpp presents its images
# into the window. It needs LLVM built for Android: static, X86 target only, tablegen from the host's
# LLVM of the same version (apt llvm-21-dev, 21.1.8). Mesa finds LLVM only through llvm-config, so a
# wrapper runs the host's and moves its paths to the Android build. About 30 minutes on 12 threads.
LLVM_TAG=llvmorg-21.1.8
LAVAPIPE_BUILD="$MESA_TAG $LLVM_TAG"  # bump when the build options change
if [ "$ABI" = x86_64 ] && [ -n "${TENCHU_ANDROID_LAVAPIPE:-}" ] &&
   [ "$(cat "$DEPS/lavapipe/VERSION" 2>/dev/null)" != "$LAVAPIPE_BUILD" ]; then
  HOST_LLVM=/usr/lib/llvm-21
  [ "$("$HOST_LLVM/bin/llvm-config" --version)" = "${LLVM_TAG#llvmorg-}" ] ||
    { echo "lavapipe needs the host's LLVM ${LLVM_TAG#llvmorg-} in $HOST_LLVM (tablegen, llvm-config)" >&2; exit 1; }
  LLVM_ANDROID="$WORK/llvm-android-$ABI"
  if [ "$(cat "$LLVM_ANDROID/VERSION" 2>/dev/null)" != "$LLVM_TAG" ]; then
    [ -d "$WORK/llvm-src" ] || git clone -q --depth 1 --branch $LLVM_TAG https://github.com/llvm/llvm-project.git \
        "$WORK/llvm-src"
    rm -rf "$BUILD/llvm-build"
    cmake -S "$WORK/llvm-src/llvm" -B "$BUILD/llvm-build" -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-$API \
      -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$LLVM_ANDROID" \
      -DLLVM_TARGETS_TO_BUILD=X86 -DLLVM_HOST_TRIPLE=$TRIPLE$API -DLLVM_DEFAULT_TARGET_TRIPLE=$TRIPLE$API \
      -DLLVM_TABLEGEN="$HOST_LLVM/bin/llvm-tblgen" -DLLVM_NATIVE_TOOL_DIR="$HOST_LLVM/bin" \
      -DLLVM_BUILD_TOOLS=OFF -DLLVM_BUILD_UTILS=OFF -DLLVM_INCLUDE_UTILS=OFF -DLLVM_INCLUDE_TESTS=OFF \
      -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF \
      -DLLVM_ENABLE_TERMINFO=OFF -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
      -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_RTTI=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
      >/dev/null
    ninja -C "$BUILD/llvm-build" install-llvm-libraries install-llvm-headers install-cmake-exports >/dev/null
    echo "$LLVM_TAG" > "$LLVM_ANDROID/VERSION"
  fi
  [ -d "$WORK/mesa-src" ] || git clone -q --depth 1 --branch $MESA_TAG https://gitlab.freedesktop.org/mesa/mesa.git \
      "$WORK/mesa-src"
  [ "$(git -C "$WORK/mesa-src" rev-parse HEAD)" = $MESA_COMMIT ] || { echo "unexpected Mesa commit" >&2; exit 1; }
  mkdir -p "$BUILD/no-host-pkgconfig"
  # The host's llvm-config copied into the Android LLVM's bin/ reports that tree's paths. It still lists
  # every target the host has and checks for files: answer --shared-mode itself, keep only -l flags whose
  # library exists, drop host-only system libraries, ignore its "missing" errors.
  mkdir -p "$LLVM_ANDROID/bin" && cp "$HOST_LLVM/bin/llvm-config" "$LLVM_ANDROID/bin/llvm-config"
  cat > "$BUILD/llvm-config" <<EOF
#!/bin/bash
case "\$*" in *--shared-mode*) echo static; exit 0;; esac
out=\$("$LLVM_ANDROID/bin/llvm-config" "\$@" 2>/dev/null)
status=\$?
[ -z "\$out" ] && { case "\$*" in *--system-libs*) exit 0;; esac; exit \$status; }
case "\$*" in *--libs*|*--system-libs*) ;; *) printf '%s\n' "\$out"; exit 0;; esac
words=()
for w in \$out; do
  case "\$w" in
    -lLLVM*) [ -f "$LLVM_ANDROID/lib/lib\${w#-l}.a" ] && words+=("\$w") ;;
    -lz|-lzstd|-lxml2|-ledit|-ltinfo|-lffi|-lrt|-lpthread|-lPolly*) ;;
    $LLVM_ANDROID/lib/libLLVM*.a) [ -f "\$w" ] && words+=("\$w") ;;
    *) words+=("\$w") ;;
  esac
done
printf '%s\n' "\${words[*]}"
EOF
  chmod +x "$BUILD/llvm-config"
  # Bionic has no pthread_cancel; only Mesa's KMS display WSI uses it, which the emulator never reaches
  # (app/android_soft_present.cpp presents): macros make those calls no-ops.
  # The NDK's libsync has sync_merge but not sync_wait (llvmpipe fences): poll the fence fd.
  cat > "$BUILD/sync_wait.c" <<'EOF'
#include <errno.h>
#include <poll.h>
int sync_wait(int fd, int timeout);
int sync_wait(int fd, int timeout) {
    struct pollfd p = {fd, POLLIN, 0};
    int r;
    do r = poll(&p, 1, timeout); while (r == -1 && (errno == EINTR || errno == EAGAIN));
    if (r == 0) { errno = ETIME; return -1; }
    if (r > 0 && (p.revents & (POLLERR | POLLNVAL))) { errno = EINVAL; return -1; }
    return r > 0 ? 0 : -1;
}
EOF
  "$TOOLS/$CC" -O2 -fPIC -c "$BUILD/sync_wait.c" -o "$BUILD/sync_wait.o" &&
    "$TOOLS/llvm-ar" rcs "$BUILD/libsync_wait.a" "$BUILD/sync_wait.o"
  cat > "$BUILD/lavapipe.meson" <<EOF
[binaries]
c = '$TOOLS/$CC'
cpp = '$TOOLS/$CXX'
ar = '$TOOLS/llvm-ar'
strip = '$TOOLS/llvm-strip'
pkg-config = 'pkg-config'
llvm-config = '$BUILD/llvm-config'
[host_machine]
system = 'android'
cpu_family = '$ARCH'
cpu = '$ARCH'
endian = 'little'
[built-in options]
c_args = ['-I$WORK/mesa-src/include/android_stub', '-DPTHREAD_CANCEL_ASYNCHRONOUS=1',
          '-Dpthread_setcanceltype(type,old)=0', '-Dpthread_cancel(thread)=0']
cpp_args = ['-I$WORK/mesa-src/include/android_stub']
cpp_link_args = ['-static-libstdc++', '-lsync', '-llog', '$BUILD/libsync_wait.a']
c_link_args = ['-static-libstdc++', '-lsync', '-llog', '$BUILD/libsync_wait.a']
EOF
  (cd "$WORK/mesa-src" && rm -rf "build-android-lvp-$ABI" &&
   PKG_CONFIG_LIBDIR="$BUILD/no-host-pkgconfig" PKG_CONFIG_PATH= \
   meson setup "build-android-lvp-$ABI" --cross-file "$BUILD/lavapipe.meson" --buildtype=release \
     -Dallow-fallback-for=libdrm -Dlibdrm:default_library=static -Dplatforms= -Dandroid-libbacktrace=disabled \
     -Dgallium-drivers= -Dvulkan-drivers=swrast -Dllvm=enabled -Dshared-llvm=disabled -Ddraw-use-llvm=true \
     -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dglx=disabled -Dgbm=disabled \
     -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dexpat=disabled \
     -Dbuild-tests=false -Dstrip=true >/dev/null &&
   ninja -C "build-android-lvp-$ABI" src/gallium/targets/lavapipe/libvulkan_lvp.so >/dev/null)
  mkdir -p "$DEPS/lavapipe/lib"
  cp "$WORK/mesa-src/build-android-lvp-$ABI/src/gallium/targets/lavapipe/libvulkan_lvp.so" "$DEPS/lavapipe/lib/"
  "$TOOLS/llvm-strip" --strip-unneeded "$DEPS/lavapipe/lib/libvulkan_lvp.so"
  if patchelf --print-needed "$DEPS/lavapipe/lib/libvulkan_lvp.so" | grep -q 'libdrm\|libc++_shared'; then
    echo "lavapipe needs a library the APK does not carry" >&2; exit 1
  fi
  cp "$WORK/mesa-src/docs/license.rst" "$DEPS/lavapipe/LICENSE.rst"
  cp "$WORK/llvm-src/llvm/LICENSE.TXT" "$DEPS/lavapipe/LICENSE-LLVM.txt"
  echo "$LAVAPIPE_BUILD" > "$DEPS/lavapipe/VERSION"
fi

# ---- FFmpeg ------------------------------------------------------------------------------
[ -f "$DEPS/ffmpeg/include/libavcodec/avcodec.h" ] ||
  TENCHU_DEPS_DIR="$DEPS" TENCHU_DEPS_WORK="$WORK" TENCHU_FFMPEG_CROSS=$TRIPLE$API python3 "$ROOT/tools/build_xma_codec.py"

fixneeded
echo "Android $ABI dependencies ready in $DEPS"
