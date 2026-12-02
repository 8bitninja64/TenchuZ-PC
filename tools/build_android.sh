#!/bin/bash
# Android build (docs/ANDROID_PORT.md): libmain.so (the runtime) and, when build/generated has
# sources, the game module tenchu_game.so for one ABI, then the APK (android/, Gradle).
#   tools/build_android.sh [x86_64|arm64-v8a] [--no-apk]
# Needs ANDROID_HOME (SDK with platforms/android-35 and build-tools) and ANDROID_NDK_HOME,
# dependencies from tools/setup_android_deps.sh, Java 17. Output: build/android-<abi>/.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ABI="${1:-arm64-v8a}"
NDK="${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to the NDK}"
OUT="$ROOT/build/android-$ABI"
cmake -S "$ROOT" -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI="$ABI" \
  -DANDROID_PLATFORM=30 -DANDROID_STL=c++_static >/dev/null
cmake --build "$OUT" --target TenchuZ $( [ -f "$ROOT/build/generated/sources.cmake" ] && echo tenchu_game )

# The libraries the APK carries (jniLibs/<abi>): ours and the dependencies, all plain lib*.so.
DEPS="$ROOT/build/deps-android-$ABI"
LIBS="$OUT/jniLibs/$ABI"
rm -rf "$OUT/jniLibs" && mkdir -p "$LIBS"
cp "$OUT/libmain.so" "$DEPS/SDL3/lib/libSDL3.so" "$DEPS/dxvk/lib/libdxvk_d3d11.so" "$DEPS/dxvk/lib/libdxvk_dxgi.so" \
   "$DEPS/vkd3d/lib/libvkd3d-shader.so" "$DEPS"/ffmpeg/lib/lib*-tenchu.so "$LIBS/"
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-debug "$LIBS"/*.so
[ "${2:-}" = --no-apk ] && exit 0

# The APK: SDL's Java glue + android/ (Gradle wrapper-less: the pinned Gradle in ~/.gradle-dist).
GRADLE_VERSION=8.12
GRADLE="${TENCHU_GRADLE:-$HOME/.gradle-dist/gradle-$GRADLE_VERSION/bin/gradle}"
if [ ! -x "$GRADLE" ]; then
  mkdir -p "$HOME/.gradle-dist"
  curl -fsSL "https://services.gradle.org/distributions/gradle-$GRADLE_VERSION-bin.zip" -o "$HOME/.gradle-dist/g.zip"
  (cd "$HOME/.gradle-dist" && unzip -q g.zip && rm g.zip)
fi
"$GRADLE" -q -p "$ROOT/android" assembleDebug -PtenchuAbi="$ABI" -PtenchuOut="$OUT" \
  -PsdlJava="$DEPS/SDL3/java" --project-cache-dir "$OUT/gradle-cache"
cp "$ROOT/android/app/build/outputs/apk/debug/app-debug.apk" "$OUT/TenchuZ-$ABI.apk"
echo "APK: $OUT/TenchuZ-$ABI.apk"
