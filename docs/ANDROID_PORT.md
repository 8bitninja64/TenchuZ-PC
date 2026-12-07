# Android port: investigation (2026-12-02)

Requested in issue #13. Status: step 2 skeleton done: an APK runs the game on Android (x86_64
emulator, headless) into the hideout; rendering on Android is untested (no device, see below).
Decision: the game module for Android is built on the player's PC (option A below).

## Launcher screen (2026-12-07, issue #13)

The app opens on LauncherActivity (android/app/src/main/java/io/github/tenchuzpc/), modeled on Zandatsu's
setup screen: a bottom bar with Home, Graphics, Controls, Drivers and More. TenchuActivity (SDL) is no
longer exported; Play starts it and the launcher's choices reach the game as environment variables set in
its onCreate before SDL starts (Launch.applyEnvironment).

- Home: Ready/Setup state, Play, tiles for disc, game module, resolution, FPS, anti-aliasing and driver.
  Disc: an .iso picked with the system file picker (read through /proc/self/fd/N of a kept-open
  ParcelFileDescriptor, so no storage permission) or an extracted folder (needs All files access,
  MANAGE_EXTERNAL_STORAGE, asked only for that). TENCHU_DISC carries it; app/main.cpp prefers it over
  the files-folder search. Game module: picked .so copied (ELF check) to internal storage
  files/module/tenchu_game.so (TENCHU_MODULE).
- Graphics: presets Minimum/Low/Medium/High and resolution, FPS, MSAA, anisotropy, character shadows,
  FPS counter. They edit TenchuZ.ini in place (IniFile.java), the same file the in-game menu writes.
- Controls: connected controllers and vibration. Drivers: device, the last start's [vulkan] lines from
  TenchuZ.log, Automatic / Phone's driver / Turnip (bundled) / imported drivers. Import takes an
  AdrenoTools .zip (meta.json libraryName) or a .so into files/drivers/<name>/; the game loads it with
  libadrenotools in place of the bundled Turnip (TENCHU_TURNIP_LIBRARY, app/android_vulkan.cpp).
- More: game language, share TenchuZ.log, project page, file locations, about/licenses.
- env.txt keeps working and still wins for anything it sets (advanced/test options).

Verified on the x86_64 emulator (Android 15): every page renders; Play started the game with the
launcher's game folder and imported module (it ran 750 frames headless). Pickers and imported drivers
are not tested on a phone yet; an imported driver needs an Adreno GPU.

## Emulator rendering: lavapipe (2026-12-07)

The Android emulator's Vulkan (gfxstream) cannot run DXVK 3.1, in either GPU mode. With `-gpu host` on
an RTX 3070 it offers Vulkan 1.3 but not VK_KHR_load_store_op_none, VK_KHR_maintenance5/6 or robustness2;
SwiftShader is Vulkan 1.2. The x86_64 APK therefore also carries Mesa's CPU driver lavapipe
(libvulkan_lvp.so, Mesa 26.3.1 + static LLVM 21.1.8, 59 MB). app/android_soft_present.cpp sits between DXVK
and lavapipe:
- It passes everything through except presentation. It hides lavapipe's own surface/swapchain extensions,
  offers VK_KHR_surface + VK_KHR_android_surface + VK_KHR_swapchain itself and strips them at creation.
- Swapchain images are linear, host-visible VkImages. A present waits for its semaphores (an empty submit
  plus a fence) and copies the image into the ANativeWindow (ANativeWindow_lock, BGRA swizzled when needed).
- Acquire signals its semaphore/fence with an empty submit. All queue submits go through one mutex, since
  the wrapper submits too.
- Functions below instance level are looked up through the newest live instance: Mesa returns nullptr for
  them without one.

Driver choice: TENCHU_VULKAN_DRIVER=lavapipe, or auto when neither the system driver nor Turnip can run the
game. The launcher's Drivers page offers "Software (lavapipe)" only in an APK that carries it.

Build: `TENCHU_ANDROID_LAVAPIPE=1 tools/setup_android_deps.sh x86_64` (opt-in; about 30 minutes for LLVM).
- LLVM: cross-built (X86 target only, static, tablegen from the host's apt llvm-21 of the same version).
- Mesa finds LLVM only through llvm-config. The host's llvm-config is copied into the Android LLVM's bin/,
  so it reports that tree's paths. A wrapper answers --shared-mode, keeps only -l flags whose library
  exists, and drops Polly and host libraries.
- Mesa needs libdrm on Android: it is built from Mesa's subproject, static.
- The headers come from include/android_stub; no platforms are enabled.
- Bionic lacks pthread_cancel, used only by the display WSI: macros turn it into no-ops.
- The NDK's libsync has no sync_wait: a poll() version is linked in.

Verified on the emulator (Android 15, -gpu host):
- Launcher > Play.
- The title screen animates, menus respond (control file), and the hideout renders with shadows, water and
  HUD.
- The first load took about 3 minutes (software shader compiles); the process used about 3 CPU cores.

It is slow and only meant for testing the Android build without a phone.

## Vulkan drivers: Turnip on Adreno (2026-12-06, issues #13, #17)

First tester logs (three phones, all Qualcomm's own drivers): DXVK 3.1.1 rejected every GPU, then
`D3D11CreateDevice` crashed inside DXVK's dxgi (null access at +0x10):

| GPU | Driver | DXVK said |
|---|---|---|
| Adreno 650 | 0.502.0 | "Device does not support Vulkan 1.3" |
| Adreno 725 | 0.615.95 | "Device does not support Vulkan 1.3" |
| Adreno 740 | 0.676.0 | "Device does not support required feature 'shaderInt64'" |

Prior art: Zandatsu (Metal Gear Rising on ReXGlue) hit the same wall (its notes: the Adreno 650 system
driver has no shaderInt64) and loads Turnip, Mesa's open Adreno driver, with libadrenotools
(github.com/bylaws/libadrenotools, BSD-2-Clause; its patch 0009 hands the driver handle to the Vulkan
loader). Mesa 26.3.1's Turnip lists all three GPUs (FD650, FD725, FD740).

- tools/setup_android_deps.sh (arm64) builds Turnip from Mesa 26.3.1 (MIT; `-Dvulkan-drivers=freedreno
  -Dfreedreno-kmds=kgsl -Dplatforms=android -Dandroid-stub=true`) and libadrenotools (pinned commit, the
  one Zandatsu pins). tools/build_android.sh puts libvulkan_freedreno.so and the adrenotools hook
  libraries in the APK's lib folder (useLegacyPackaging is already on, which adrenotools requires).
- app/android_vulkan.cpp runs before the renderer: it checks the system driver's first GPU for what DXVK
  needs (Vulkan 1.3, shaderInt64, geometry shaders, robustness2 robustBufferAccess2 + nullDescriptor). If
  it falls short on an Adreno, it opens Turnip with adrenotools_open_libvulkan (hooks and driver from
  the native library folder), checks Turnip the same way and hands its vkGetInstanceProcAddr to DXVK.
  env.txt `TENCHU_VULKAN_DRIVER=auto|system|turnip` overrides the choice. The log says which driver won
  ("[vulkan] system driver: ...", "[vulkan] Turnip: ...").
- tools/patches/dxvk-android.patch: DXVK takes vkGetInstanceProcAddr from
  DXVK_ANDROID_VK_GET_INSTANCE_PROC_ADDR (hex), and on Android creates the window surface with
  vkCreateAndroidSurfaceKHR through the instance's own driver (SDL_Vulkan_CreateSurface would go through
  the system loader SDL opened, which cannot take a Turnip instance). setup_android_deps.sh rebuilds DXVK
  when the patch changes (stamp in deps/dxvk/PATCH).
- No usable GPU at all: the renderer asks DXGI for an adapter before D3D11CreateDevice and stops; the app
  (rendererFailed in app/main.cpp) shows why and quits, on every platform, instead of crashing.
- v0.4.4 tester log (Adreno 725, 2026-12-07): Turnip loaded (Vulkan 1.4.363) and passed the probe, but DXVK
  skipped it: "Device does not support required feature 'khrLoadStoreOpNone'". Mesa's `android-strict`
  option (default on) filters device extensions through ALLOWED_ANDROID_VERSION
  (src/vulkan/util/vk_extensions.py) by -Dplatform-sdk-version: KHR extensions newer than API 30 are
  hidden even though Turnip implements them. DXVK 3.1.1 requires six device extensions
  (dxvk_device_info.cpp, ENABLE_EXT(..., true)): VK_KHR_load_store_op_none, VK_KHR_maintenance5 and
  VK_KHR_maintenance6 are allowed only from API 35; EXT extensions are never filtered. Turnip is now
  built with `-Dandroid-strict=false` (as emulator Turnip builds are), and the probe also checks those
  six extensions by name, so a driver DXVK would reject is reported as such in TenchuZ.log.

## Step 2 result: APK skeleton (2026-12-02)

- tools/setup_android_deps.sh <abi> (x86_64 or arm64-v8a) builds SDL3, vkd3d-shader, DXVK 3.1.1
  native and FFmpeg with NDK 29 (API 30) into build/deps-android-<abi>; every library has a plain
  lib*.so name and soname (APKs package nothing else). tools/patches/dxvk-android.patch: DXVK loads
  SDL as libSDL3.so on Android.
- tools/build_android.sh <abi> builds libmain.so (the runtime; CMake with the NDK toolchain, TenchuZ
  is a shared library there) and tenchu_game.so, then the APK from android/ (Gradle 8.12, AGP 8.7.3,
  SDL's Java glue, package io.github.tenchuzpc, minSdk 30). Needs ANDROID_HOME, ANDROID_NDK_HOME
  and Java 17 (WSL here: ~/android-sdk).
- app/main.cpp on Android: SDL's activity calls main from libmain.so. Everything lives in the app's
  external files folder (Android/data/io.github.tenchuzpc/files): game/ or an .iso, tenchu_game.so
  (copied to internal storage before loading: external storage cannot hold code), env.txt (KEY=VALUE
  environment, e.g. TENCHU_TRACE, TENCHU_CONTROL, TENCHU_HEADLESS), TenchuZ.ini, user/ (saves, log).
  SDL's thread runs the window; the game runs on its own thread. The updater is off. Crash stacks use
  the unwinder (bionic's backtrace() needs API 33).
- Verified in the Android 15 x86_64 emulator (WHPX): the APK installs, finds the disc and module,
  loads the module (15871 functions), opens audio (AAudio), and headless (env.txt TENCHU_HEADLESS=1)
  plays through the title, load and Continue into the hideout at ~30 fps with no errors; the player
  spawns at (-50.0, -14.1, -390.0), exactly as on PC and under qemu. Files pushed with adb get shell
  ownership and mode 770: chmod -R a+rwX them (USB/MTP copies are fine).
- Not verified: rendering. The emulator's Vulkan (gfxstream on the host GPU: Vulkan 1.3, geometry
  shaders and clip distances present) lacks VK_EXT_robustness2, which DXVK 2.0+ requires ("Skipping:
  Device does not support required feature 'robustBufferAccess2'"); its SwiftShader mode is Vulkan
  1.2 without it or geometry shaders. Adreno drivers (Qualcomm's on recent Snapdragons, Turnip)
  expose robustness2, so the first frame needs an Adreno device (a tester, issue #13).
- When DXVK finds no adapter, D3D11CreateDevice crashes inside DXVK's dxgi (null access) instead of
  failing. Fixed 2026-12-06: see "Vulkan drivers" above.

## Step 1 result: ARM64 Linux under qemu

- tools/setup_linux_deps_arm64.sh cross-builds SDL3 (headless: no X11/Wayland), vkd3d, DXVK native and
  FFmpeg into build/deps-linux-arm64 (Ubuntu crossbuild-essential-arm64; vkd3d is told the Vulkan soname
  instead of needing an ARM64 libvulkan; FFmpeg via TENCHU_FFMPEG_CROSS=aarch64-linux-gnu).
- CMake with clang `--target=aarch64-linux-gnu` (CMAKE_SYSTEM_PROCESSOR=aarch64) builds TenchuZ and
  tenchu_game.so for ARM64; SSE flags are only passed on x86-64.
- ARM64 fault handling (kernel/arm64_access.h, fault.cpp, mmio_fault.cpp): tools/test_arm64_access.cpp
  passes under qemu-aarch64 (every load/store form, writeback, write flag).
- Headless run under `qemu-aarch64 -L /usr/aarch64-linux-gnu` (TENCHU_HEADLESS=1, no audio device):
  boots, ~30 fps of game frames, no MMIO or other errors. Driven into the hideout (load save, Continue,
  Solo Mission), the player spawns at exactly the x86-64 build's position: (-50.0, -14.1, -390.0) read
  from player +0x70 on both. Rendering (DXVK) is not exercised headless.

## Game module on the player's PC (2026-12-02)

How a player gets the APK's game code (option A), with nothing but a release package:

1. Windows: double-click "Android module.cmd" in the game folder (Linux: `./TenchuZ --android-module`).
   It is `TenchuZ --android-module [arm64-v8a|x86_64] [disc]`: the usual disc choice, then the
   first-start build (tools/make_module.ps1 -AndroidAbi / make_module.sh with TENCHU_ANDROID_ABI) with
   the bundled Zig and tools/android_kit.tar.xz. About 3 minutes here.
2. The result is <user dir>/android/arm64-v8a/tenchu_game.so (Explorer opens on it). Copy it and the disc
   (an .iso, or the extracted game folder) anywhere on the phone (Download is fine) and pick both on the
   app's Home page. Android/data/io.github.tenchuzpc/files still works as before (no picking needed).
3. Use the APK of the same release: the module loader rejects game code of another ABI version.

The kit (tools/make_android_kit.py, 12 MB for arm64-v8a + x86_64; CI job android-kit makes it from NDK
29.0.14206865): bionic and libc++ headers, libc++_static/libc++abi/libunwind, compiler-rt builtins, API 30
crtbegin_so/crtend_so and libc/libm/libdl link stubs, the NDK NOTICE files. compile_module.py --android
compiles with `zig c++ -target <triple> -nostdinc++ -nostdlibinc -I<kit>/include/c++/v1 -isystem ...` (the
libc++ headers must precede Zig's own lib/include, hence -I) and links with `zig ld.lld` directly (zig c++
refuses to link Android: it cannot provide its libc). No NDK, Android Studio or Java on the player's PC.

Verified: the module built this way (x86_64) runs the emulator's headless hideout test like the NDK-built
one (same spawn position, 2900 frames). The arm64-v8a module built by the packaged Windows release
(Zig 0.17.1) is byte-identical to the one built in WSL (Zig 0.17.0); make_module.sh builds it too. The
arm64 module has not run anywhere yet (no ARM64 Android device).

## APK in CI (2026-12-02)

The build workflow's android-apk job builds TenchuZ-android-arm64.apk on every push (runtime only:
no game module, no game data) and a v* tag publishes it with the PC packages. Steps: NDK
29.0.14206865 + platform 35 + build-tools 35.0.1 (sdkmanager), tools/setup_android_deps.sh arm64-v8a
(cached as build/deps-android-arm64-v8a), generator sources for simde (setup_generator.py
--destination build/xenonrecomp-src) and Dear ImGui, tools/build_android.sh with TENCHU_SIMDE_DIR,
then tools/check_android_apk.py (one ABI, the eight libraries, ELF machine and NEEDED entries limited
to the APK and Android's NDK system libraries, the embedded version, nothing game-derived).

- Version: the tag v1.2.3 is versionName 1.2.3 and versionCode 10203 (dev builds: code 1).
- Signing: with the repository secrets ANDROID_KEYSTORE_BASE64, ANDROID_KEYSTORE_PASSWORD,
  ANDROID_KEY_ALIAS and ANDROID_KEY_PASSWORD the APK is a release build signed with that key,
  uploaded as TenchuZ-android-arm64 and published by tags. Without them it is a debug build signed
  with the runner's throwaway key, uploaded as android-apk-debug and never published: each such APK
  has a different signature, so it cannot update the one before it, and uninstalling deletes the
  app's files folder (saves too). A tag without the key, or whose APK build fails, still publishes
  the PC packages (with a warning): the APK never holds back a PC release.
- Verified locally: the job's steps as written ran in a fresh ubuntu:24.04 container (podman, runner
  tools installed by hand): dependencies 3 min, a release APK signed with a test key, versionCode 500 /
  0.5.0 for v0.5.0, check_android_apk.py passed. That run found the missing host packages (patch,
  libjson-perl) and the `yes | sdkmanager` SIGPIPE under pipefail. Not yet run on GitHub itself. Pull requests from forks never see the secrets. The key must never change once players
  have installed a release.
- tools/build_android.sh pins Gradle 8.12 by SHA-256.

## What was measured

| Check | Result | How |
|---|---|---|
| Generated game code for ARM64 | **Compiles, no errors.** The largest unit (ppc_recomp.29.cpp): 68 s for aarch64, 46 s for x86-64 on this PC; object about 20% larger | `zig c++ -target aarch64-linux-gnu` with tools/compile_module.py's Linux flags (no SSE flags); build/linux/arm64_module_probe.sh (local) |
| Vector code on ARM64 | Covered: the generated code uses SIMDe, which maps the x86 SSE/AVX calls to NEON | same |
| PPC floating-point modes | Covered: runtime/guest/ppc_context.template.h already has an aarch64 FPSCR path (`fpcr`) from XenonRecomp | source |
| Runtime sources for ARM64 | 48 files syntax-checked: all pass except the three below. `_mm_pause` (x86 only) was replaced by `yield` on ARM64 | build/linux/arm64_probe.sh (local) |

Runtime work for ARM64 (all small, well bounded):

1. **runtime/kernel/mmio_fault.cpp**: the game's GPU and audio register accesses fault on purpose and the
   handler decodes the x86 `mov` that faulted. ARM64 needs a decoder for the load/store forms clang emits
   (LDR/STR, LDRB/LDRH/LDRSB/LDRSH/LDRSW, LDUR/STUR, register-offset forms) and the byte swap after them.
2. **runtime/kernel/fault.cpp**: reads the registers from the signal context as x86 (`gregs`, `REG_ERR` for
   "was it a write"). ARM64: `uc_mcontext.regs[]`, `pc`, and the ESR record (WnR bit) in `__reserved`.
3. **app/main.cpp** crash handler: prints RIP; ARM64 prints `pc`.

## Dependencies for Android arm64

| Piece | Today | Android |
|---|---|---|
| Window, input, audio | SDL3 | SDL3 supports Android (Java glue + NDK); touch controls are new work |
| Direct3D 11 -> Vulkan | DXVK-native 3.1.1 | Not an upstream DXVK target, but DXVK runs on Android phones inside Winlator (Wine), best on Adreno with the Turnip driver |
| HLSL -> SPIR-V | vkd3d-shader 1.19 | Portable C; cross-compiles with the NDK |
| XMA audio, movies | FFmpeg (own build) | FFmpeg builds for Android with the NDK |
| Menu | Dear ImGui (SDL3 backend) | Works; needs touch-friendly sizing |
| Guest memory | 4 GiB reservation, memfd views | Android 11+ has memfd_create; signal handlers go through ART's sigchain, which forwards SIGSEGV to ours |

**GPUs.** The renderer needs geometry shaders (rectangle lists) and clip distances (water reflection).
Adreno with Turnip or recent system drivers has both. ARM Mali system drivers lack the ClipDistance
capability (Winlator patches SPIR-V around it) and geometry-shader support is doubtful: Mali needs renderer
work (rectangle lists without a geometry shader, a clip-distance fallback). Plan for Adreno first.

## The real decision: how the game code reaches the phone

Releases never contain game code: the player's own disc is turned into the game module on the first start
(`recomp-release-model`). A phone has no compiler. The options:

| Option | Player experience | Release rule | Work |
|---|---|---|---|
| **A. Build on the player's PC** (the PC first start already bundles Zig; add an `aarch64-linux-android` module build) and copy it to the phone | Clunky: needs a PC once | Kept | Small |
| **B. Build on the phone**: ship XenonRecomp, an ARM64 Zig/clang and the Android sysroot in the APK | One long first start (estimated 30-60 min on a phone, about 1.5 GB RAM per compile job); the Python steps (recompile.py) must become C++ or ship Python | Kept | Large |
| **C. Ship the compiled game code encrypted** with a key from the player's default.xex (what Zandatsu, the Metal Gear Rising Android port, does) | Best: install and play | **Broken**: game-derived code is distributed, encrypted or not | Medium |

Recommendation: A for development and early testers, B as the player-facing goal. C is the owner's call.

## Prior work (checked 2026-12-02)

- [dfdx047/Zandatsu](https://github.com/dfdx047/Zandatsu) (GPL-3.0): Metal Gear Rising, ReXGlue SDK on ARM64,
  Android 11+, Vulkan 1.3; native renderer from mgr-nx-deko plus an emulated Xenia path; ships encrypted game
  code (option C); 60 fps on Adreno 650 (Turnip) and newer, ~40 fps on Mali-G57.
- [deivid22srk/redahm-android](https://github.com/deivid22srk/redahm-android) (no license): ReXGlue, NDK +
  Gradle CI; generates code from a default.xex in CI (not compatible with this project's rules).
- [masterspike52/reNut](https://github.com/masterspike52/reNut) (no license): Banjo-Kazooie N&B, Windows/Linux;
  an Android fork exists (etonedemid/reNut-android).
- Their renderers are ReXGlue/Xenia based; this port's D3D11 renderer is its own, so their code is reference only.

## Plan

1. **ARM64 Linux runtime** (no phone needed): done, see above.
2. **Android skeleton**: NDK + Gradle APK with SDL3, game module from option A, storage access to the
   player's ISO, logging to a file: done, see above. Still open: first frame on an Adreno device.
3. **Playable on Adreno**: performance at 1x scale, audio, controller input, saves, touch controls.
4. **Player-facing build path** (option B), then Mali renderer work.

Testing needs an ARM64 Android device with an Adreno GPU (Snapdragon 8xx/Adreno 650 or newer) from step 2.
