#!/bin/bash
# Android build (docs/ANDROID_PORT.md): libmain.so (the runtime) and, when build/generated has
# sources, the game module tenchu_game.so for one ABI, then the APK (android/, Gradle).
#   tools/build_android.sh [x86_64|arm64-v8a] [--no-apk]
# Needs ANDROID_HOME (SDK with platforms/android-35 and build-tools) and ANDROID_NDK_HOME,
# dependencies from tools/setup_android_deps.sh, Java 17. Output: build/android-<abi>/, the APK as
# TenchuZ-android-arm64.apk (or -x86_64). Optional: TENCHU_SIMDE_DIR (simde headers),
# TENCHU_VERSION (release tag: the APK's version), TENCHU_RUNTIME_ONLY=1 (no game module), and a release key: TENCHU_KEYSTORE (file),
# TENCHU_KEYSTORE_PASSWORD, TENCHU_KEY_ALIAS, TENCHU_KEY_PASSWORD. Without a key the APK is signed
# with this machine's debug key (installs, but an update signed differently will not install over it).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ABI="${1:-arm64-v8a}"
case "$ABI" in arm64-v8a) NAME=arm64 ;; x86_64) NAME=x86_64 ;; *) echo "ABI must be arm64-v8a or x86_64" >&2; exit 1 ;; esac
NDK="${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to the NDK}"
OUT="$ROOT/build/android-$ABI"
# Version: the release tag (v1.2.3 -> name 1.2.3, code 10203; anything else: code 1). The runtime
# embeds the same value (CMake's TENCHU_VERSION), also when an old build folder cached another.
VERSION="${TENCHU_VERSION:-dev}"
VERSION_NAME="${VERSION#v}"
VERSION_CODE=1
if [[ "$VERSION_NAME" =~ ^([0-9]+)\.([0-9]+)\.([0-9]+) ]]; then
  VERSION_CODE=$(( BASH_REMATCH[1] * 10000 + BASH_REMATCH[2] * 100 + BASH_REMATCH[3] ))
fi
export TENCHU_VERSION="$VERSION"
SIMDE=()
[ -z "${TENCHU_SIMDE_DIR:-}" ] || SIMDE=(-DTENCHU_SIMDE_DIR="$(cd "$TENCHU_SIMDE_DIR" && pwd)")
cmake -S "$ROOT" -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI="$ABI" \
  -DANDROID_PLATFORM=30 -DANDROID_STL=c++_static "${SIMDE[@]}" >/dev/null
# TENCHU_RUNTIME_ONLY=1 skips the game module even when build/generated has sources.
cmake --build "$OUT" --target TenchuZ $( [ -z "${TENCHU_RUNTIME_ONLY:-}" ] && [ -f "$ROOT/build/generated/sources.cmake" ] && echo tenchu_game )

# The libraries the APK carries (jniLibs/<abi>): ours and the dependencies, all plain lib*.so.
DEPS="$ROOT/build/deps-android-$ABI"
LIBS="$OUT/jniLibs/$ABI"
rm -rf "$OUT/jniLibs" && mkdir -p "$LIBS"
cp "$OUT/libmain.so" "$DEPS/SDL3/lib/libSDL3.so" "$DEPS/dxvk/lib/libdxvk_d3d11.so" "$DEPS/dxvk/lib/libdxvk_dxgi.so" \
   "$DEPS/vkd3d/lib/libvkd3d-shader.so" "$DEPS"/ffmpeg/lib/lib*-tenchu.so "$LIBS/"
# arm64: Turnip and libadrenotools' hook libraries (loaded from the app's native library folder).
if [ "$ABI" = arm64-v8a ]; then
  cp "$DEPS/turnip/lib/libvulkan_freedreno.so" "$DEPS"/adrenotools/lib/*.so "$LIBS/"
fi
# x86_64 (the emulator): Mesa lavapipe, a CPU Vulkan driver (app/android_soft_present.cpp).
if [ "$ABI" = x86_64 ] && [ -f "$DEPS/lavapipe/lib/libvulkan_lvp.so" ]; then
  cp "$DEPS/lavapipe/lib/libvulkan_lvp.so" "$LIBS/"
fi
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-debug "$LIBS"/*.so
# Licenses of everything in the APK (assets/licenses/<component>/, readable inside the APK).
NOTICES="$OUT/assets/licenses"
rm -rf "$OUT/assets" && mkdir -p "$NOTICES/tenchuz-recomp"
cp "$ROOT/COPYING" "$NOTICES/tenchuz-recomp/"
for component in SDL3 dxvk vkd3d ffmpeg turnip adrenotools lavapipe; do
  [ -d "$DEPS/$component" ] || continue
  mkdir -p "$NOTICES/$component"
  find "$DEPS/$component" -maxdepth 1 -type f \( -iname 'LICENSE*' -o -iname 'COPYING*' -o -iname 'PROVENANCE*' \) \
    -exec cp {} "$NOTICES/$component/" \;
done
mkdir -p "$NOTICES/imgui" "$NOTICES/monocypher"
cp "$ROOT/build/deps/imgui/LICENSE.txt" "$NOTICES/imgui/"
cp "$ROOT/runtime/third_party/monocypher/LICENCE.md" "$NOTICES/monocypher/"
[ "${2:-}" = --no-apk ] && exit 0

# The APK: SDL's Java glue + android/ (Gradle wrapper-less: the pinned Gradle in ~/.gradle-dist).
GRADLE_VERSION=8.12
GRADLE_SHA256=7a00d51fb93147819aab76024feece20b6b84e420694101f276be952e08bef03
GRADLE="${TENCHU_GRADLE:-$HOME/.gradle-dist/gradle-$GRADLE_VERSION/bin/gradle}"
if [ ! -x "$GRADLE" ]; then
  mkdir -p "$HOME/.gradle-dist"
  curl -fsSL "https://services.gradle.org/distributions/gradle-$GRADLE_VERSION-bin.zip" -o "$HOME/.gradle-dist/g.zip"
  echo "$GRADLE_SHA256  $HOME/.gradle-dist/g.zip" | sha256sum -c --quiet - || { echo "Gradle checksum mismatch" >&2; exit 1; }
  (cd "$HOME/.gradle-dist" && unzip -q g.zip && rm g.zip)
fi
TASK=assembleDebug KIND=debug
if [ -n "${TENCHU_KEYSTORE:-}" ]; then
  # Gradle resolves relative paths against android/app: make it absolute here.
  TENCHU_KEYSTORE="$(cd "$(dirname "$TENCHU_KEYSTORE")" && pwd)/$(basename "$TENCHU_KEYSTORE")"
  [ -f "$TENCHU_KEYSTORE" ] || { echo "TENCHU_KEYSTORE is not a file: $TENCHU_KEYSTORE" >&2; exit 1; }
  export TENCHU_KEYSTORE
  TASK=assembleRelease KIND=release
fi
rm -rf "$ROOT/android/app/build/outputs/apk"
# Gradle's intermediates are shared by both ABIs' builds: start clean (the Java part is small).
rm -rf "$ROOT/android/app/build"
"$GRADLE" -q -p "$ROOT/android" "$TASK" -PtenchuAbi="$ABI" -PtenchuOut="$OUT" -PsdlJava="$DEPS/SDL3/java" \
  -PtenchuVersionName="$VERSION_NAME" -PtenchuVersionCode="$VERSION_CODE" --project-cache-dir "$OUT/gradle-cache"
APK="$OUT/TenchuZ-android-$NAME.apk"
cp "$ROOT/android/app/build/outputs/apk/$KIND/app-$KIND.apk" "$APK"
echo "APK ($KIND, $VERSION_NAME): $APK"
