# Android port: investigation (2026-12-02)

Requested in issue #13. Status: step 1 done (ARM64 Linux build runs under qemu); nothing runs on
Android yet. Decision: the game module for Android is built on the player's PC (option A below).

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
   player's ISO, logging to a file. First frame on an Adreno device.
3. **Playable on Adreno**: performance at 1x scale, audio, controller input, saves, touch controls.
4. **Player-facing build path** (option B), then Mali renderer work.

Testing needs an ARM64 Android device with an Adreno GPU (Snapdragon 8xx/Adreno 650 or newer) from step 2.
