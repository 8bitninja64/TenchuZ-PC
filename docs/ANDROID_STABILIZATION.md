# Android stabilization (started 2026-12-09)

The Android build is **experimental**. This file is the working plan: how the three platforms share
one codebase, what the bug reports show, the three blockers worked on first, and how Android changes
are made, tested and released. Phone results go in [ANDROID_COMPATIBILITY.md](ANDROID_COMPATIBILITY.md);
the port's history and measurements are in [ANDROID_PORT.md](ANDROID_PORT.md).

Nothing on this page counts as "works on a phone" unless a tester's log or picture shows it. The
project has no Android phone; the x86_64 emulator (lavapipe, software rendering) is the only device
runs we make ourselves.

## 1. One codebase, three platforms (audit of the source, 2026-12-09)

| Part | Shared | Windows only | Linux only | Android only |
| --- | --- | --- | --- | --- |
| Game code | `tenchu_game` module: XenonRecomp's C++ from the player's own `default.xex`, the same sources on every platform | `.dll` (Zig/clang, x86_64-windows-gnu) | `.so` | `.so` for aarch64-linux-android (x86_64 for the emulator), built on the player's PC |
| Runtime | `runtime/kernel` (Xbox kernel, XAM, files, mods), `runtime/guest`, `runtime/gpu` (Xenos to D3D11), `runtime/audio`, `runtime/movie`, `runtime/net`, `runtime/host` (settings, menus, updater) | Win32 APIs, D3D11 itself | DXVK 3.1 (D3D11 on Vulkan), SDL3 | DXVK 3.1 + `tools/patches/dxvk-android.patch`, SDL3; a few `#ifdef __ANDROID__` in `host/settings.cpp`, `host/overlay.cpp`, `host/update_check.cpp` |
| Memory | 4 GiB guest space reserved up front (`kernel/memory.cpp`) | `VirtualAlloc2` placeholders | `mmap` | `mmap` (same as Linux); `kernel/arm64_access.h` for ARM64 access faults |
| Entry | `app/main.cpp`, `app/boot.cpp` | `TenchuZ.exe` | `TenchuZ` | `libmain.so` started by SDL's Java side; `app/android_vulkan.cpp` (driver choice), `app/android_soft_present.cpp` (copy presentation) |
| Launcher / UI | the F1 menu and Options > Recomp Settings | | | `android/` (Java): `LauncherActivity` (Home, Graphics, Controls, Drivers, More), `Launch` (env vars), `Drivers` (imported drivers), `IniFile` |
| GPU driver | | system D3D11 | system Vulkan | the phone's Vulkan, or Turnip (Mesa 26.3.1) through libadrenotools on Adreno, or lavapipe in the x86_64 APK |
| Build | CMake; `tools/compile_module.py` builds the game module everywhere | `tools/build.ps1` | `tools/build_linux.sh`, AppImage | `tools/setup_android_deps.sh`, `tools/build_android.sh`, Gradle in `android/`; the module through `TenchuZ --android-module` on Windows/Linux with `android_kit.tar.xz` |
| CI (`.github/workflows/build.yml`) | regression checks | `windows` job | `linux` job (+ AppImage check) | `android-kit` and `android-apk` jobs; `tools/check_android_apk.py` checks the APK's contents |

Android-specific code already sits in its own files (`app/android_*`, `android/`, `tools/*android*`);
shared code has only small guarded blocks. Keep it that way: new Android work goes into those files or
behind a small interface, never into the game code or the Xenos translation.

### How the game code reaches an ARM64 phone

1. The player runs `Android module.cmd` (or `TenchuZ --android-module`) on their Windows or Linux PC.
   `app/boot.cpp buildAndroidModule` runs XenonRecomp on their disc's `default.xex` (PowerPC to C++, the
   same output as for the desktop builds), then `tools/compile_module.py --android arm64-v8a` compiles it
   with the bundled Zig (`zig c++ -target aarch64-linux-android`) against the NDK pieces in
   `android_kit.tar.xz`, and links `tenchu_game.so`. No game code is in the APK or on GitHub.
2. The launcher imports that file into the app's private storage (code cannot run from shared storage).
3. `runtime/kernel/module_loader.cpp` `dlopen`s it and refuses it on any mismatch: ABI version, guest
   context size, image layout, or a different `default.xex` (SHA-256). It then binds every host function
   the module calls by name.

Evidence that this works on phones: every Adreno tester log since v0.4.4 shows
`[module] .../tenchu_game.so: 15871 functions, 258 host functions` and the game running hundreds of
frames with sound. **Module generation and loading are not among the current blockers.** A module from
v0.4.2 or later loads; older modules miss newer hooks (logged as "registered but the module does not
call it": the feature is off, nothing breaks).

## 2. Bug reports (classified 2026-12-09)

| Issue | Phone / GPU | Version | Category | What the evidence shows | Status |
| --- | --- | --- | --- | --- | --- |
| #13 (rdblac) | Adreno 740 | v0.4.7, Actions build 231b18f | graphics/vulkan | Turnip 26.3.1 and imported v30 both load; 1,200+ frames presented, no Vulkan error; sound plays; **screen black** | open, blocker 1 |
| #20 | Poco F5, Adreno 725, Android 15 | v0.4.8 | graphics/vulkan, audio | Turnip loaded; `the system turns the pictures (transform 2), 2400x1080`; 600+ frames; 4 to 22 audio underruns per 10 s; **black screen** (title) | open, same as blocker 1 |
| #17 | Adreno 650 / 725 / 740 | v0.4.3 to v0.4.6 | startup, graphics/vulkan, device-specific | stock Qualcomm drivers fail DXVK (Vulkan 1.1, no shaderInt64); fixed by bundled Turnip (v0.4.4), Turnip build fixed in v0.4.7; Adreno 6xx still refused (no 8-bit storage) | superseded by #20 / blocker 3 |
| #21 | (no gamepad) | v0.4.8 | input | no on-screen controls | open, blocker 2 |
| #13 (ShinyKick11) | Adreno, model not given | v0.4.6 to v0.4.7 | graphics/vulkan | error screen with bundled Turnip | needs a v0.5.0 retest |
| #13 (folder) | Adreno 740 | v0.4.7 | storage | game folder outside Android/data refused | fixed in v0.4.8 (confirmed by rdblac on 231b18f) |

Duplicates: #20 is the same black-screen failure as rdblac's Adreno 740 reports in #13; #17's reports
are covered by the Turnip work and by blocker 3. Nothing is closed without the reporter's confirmation.

## 3. The three highest-impact blockers

1. **Solved in v0.5.3 (2026-12-14): black screen on Adreno 7xx with Turnip (#13, #20, #23).** It was the first
   hypothesis: one 512 MB buffer over the driver's 128 MB limit, read as zeros. History: every phone that gets past the driver check
   plays with sound but shows nothing, so no Android player can play. The earliest failing operation is
   not yet known: the logs show no error at all. Two hypotheses, each with a test:
   - *DXVK draws black on Turnip.* Test: "Save test pictures" (v0.5.0) reads back the back buffer DXVK
     drew; "Share TenchuZ.log" reports `N% black`.
   - *Good frames never reach the display* (Android's WSI over Turnip via adrenotools, gralloc buffers,
     the compositor, the turned surface). Test and possible fix: **copy presentation** (below), which
     takes all of that out.
   Which of the two it is decides the next step: a DXVK/Turnip rendering investigation, or keeping copy
   presentation (and making it faster).
2. **No touch controls (#21, #13).** Most phone players have no controller, so even a working picture
   would leave them unable to play. **Done on android-dev (2026-12-09, emulator-verified):** an on-screen
   Xbox-style pad (TouchControls.java over SDL's surface) whose state joins controller 1 through
   app/android_touch.cpp and host/touch_pad.cpp. Launcher Controls > Touch controls: Auto (hidden once a
   controller is used, back on the next touch), On, Off; Visibility Faint/Normal/Strong. In the emulator a
   tap on Start passed the title, B and a held left-stick push worked in the main menu and Menu (Back +
   Start) opened the recomp settings. Needs a phone for feel, layout on real screen sizes and multi-touch.
3. **Adreno 6xx cannot run the game (#17).** Turnip sets `storageBuffer8BitAccess` only on Adreno 7xx,
   and DXVK 3.1 requires it. **Patched on android-dev (2026-12-09, emulator-verified):** only D3D9 software
   vertex processing reads 8/16-bit storage (doitsujin/dxvk#6102), so `tools/patches/dxvk-android.patch`
   makes 8- and 16-bit storage optional and the app's probe no longer asks for them. In the emulator, with
   those features hidden as on Adreno 6xx (`TENCHU_TEST_ADRENO6XX=1`), the game reached the hideout with an
   unchanged picture, and all 76 SPIR-V shaders DXVK generated validate for Vulkan 1.3 without 8/16-bit storage
   capabilities. Needs an Adreno 6xx phone (618-690) to confirm; those phones then share the Adreno 7xx
   black-screen question (blocker 1).

Next after these: audio underruns on phones (#20: up to 22 per 10 s, CPU-bound), performance hints
(APerformanceHint, as in ngbrecomp), and app lifecycle (the logs' `SURFACE_LOST` / "Failed to create
Vulkan surface" lines are the app going to the background; resume has not been tested on a phone).

## 4. Copy presentation (blocker 1, 2026-12-09)

`TENCHU_PRESENT=copy` (launcher: Drivers > Presentation > "Copy frames to the screen") puts
`app/android_soft_present.cpp`'s own swapchain between DXVK and whichever driver was chosen (phone's
driver, bundled Turnip or an imported one). Swapchain images are ordinary optimal-tiled GPU images; at
present a command buffer copies the image into a host-cached buffer, the CPU waits for it and copies
the rows into the `ANativeWindow` (`ANativeWindow_lock`, RGBX so alpha can never hide the picture). The
window is never connected to Android's Vulkan WSI, so `VK_ANDROID_native_buffer`, gralloc, pre-rotation
and the compositor's alpha handling are all out of the path. The x86_64 emulator's lavapipe path uses
the same code, so every emulator run tests it.

Cost: one GPU-to-CPU copy and one CPU copy per frame (about 10 MB at 2400x1080), and the CPU waits for
the GPU each frame. It is off by default and labelled as a fix to try for a black screen.

Verified: emulator (lavapipe), see section 8. **Not verified on any phone.**

## 5. Branches and pull requests

- `main`: stable shared development. Windows and Linux releases are tagged from it.
- `android-dev`: Android integration and stabilization. Short-lived topic branches (`android/<topic>`)
  start from it and come back through pull requests. CI builds every push to `android-dev`.
- Merge `main` into `android-dev` at least weekly and before every Android test build, and merge
  `android-dev` back into `main` (pull request) once a change passes the Windows and Linux checks: the
  branch must never become a fork. Shared-code fixes found on Android go to `main` first.
- No separate Android repository: nothing found so far needs one (the module, runtime and renderer are
  the same code on all three platforms).

## 6. Builds and checks per platform

| Platform | CI job | What it proves | What it does not |
| --- | --- | --- | --- |
| Windows x86-64 | `windows` | runtime builds, regression checks, standalone setup, packaged version, multiplayer launch files | gameplay (needs the disc: local runs) |
| Linux x86-64 | `linux` | runtime builds in an Ubuntu 22.04 container, packaged version, AppImage starts (`--version`) | gameplay, SteamOS hardware |
| Android ARM64 | `android-apk` (+ `android-kit`) | APK builds; `tools/check_android_apk.py` checks its libraries, Turnip, licenses and manifest | **anything on a phone**: a green APK job is not a working Android port |

Local Android checks before a test build: the x86_64 APK in the emulator reaches the title screen
(`TENCHU_VULKAN_DRIVER=lavapipe`), and the arm64 APK builds. Results go into ANDROID_COMPATIBILITY.md.

## 7. Releases

- One version history (`v*` tags). Each release carries separately named Windows, Linux and Android
  files. The Android APK is always described as **Experimental** in the release notes until the minimum
  bar below is met on real phones; it is never promoted automatically.
- Android-only fixes can go out between desktop releases as Actions builds from `android-dev` (the APK
  artifact of the run) for testers, and as a normal tagged release once desktop checks also pass. A
  tagged release always passes all four CI jobs.
- Minimum bar for calling a GPU family "supported": two different testers' logs on it reach the main
  menu and a mission with picture and sound, on the current release.
- Supported and unsupported phones are listed in ANDROID_COMPATIBILITY.md, only from tester evidence.

## 8. Evidence log

- 2026-12-09: copy presentation rewritten from the emulator-only linear-image version to GPU images +
  a copy (works over any driver). Emulator (x86_64 APK, lavapipe, TENCHU_PRESENT=copy from the new
  Drivers toggle): title screen on screen, 1,200+ frames, no Vulkan errors.
- 2026-12-09, found in the emulator: after Home and back, copy presentation kept drawing into the
  abandoned window (logcat "BufferQueue has been abandoned", then DXVK rebuilt a 1x1 swapchain forever:
  black after resume). DXVK makes a new surface only when creating the swapchain fails with
  SURFACE_LOST. Fix: the wrapper answers SURFACE_LOST from present, acquire, surface capabilities and
  swapchain creation once the window's size queries fail. Verified: Home, back through Recents, the
  title screen returns. Seen in the same run: while in the background the game keeps running (DXVK
  retries the surface every frame: "Failed to create Vulkan surface"), which costs battery; pausing in
  the background is a lifecycle item for later.
