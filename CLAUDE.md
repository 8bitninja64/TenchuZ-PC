# Tenchu Z Recomp: working notes

Xbox 360 static recomp (XenonRecomp) to a native Windows port, following The
Darkness Recomp (reference clone: `../_Tools/DarknessRecomp_ref`, GPLv3, so this
project is GPLv3 too and may reuse its code with credit).

## Rules
- Never commit game data or generated code (`game/`, `build/`).
- Shared tools live in `../_Tools` (XenonRecomp checkout, Ghidra), not in this repo.
- Generator changes go in a new patch appended to `PATCHES` in
  `tools/setup_generator.py`; keep `../_Tools/XenonRecomp` reproducible from it.
  Its local commit `c5f3f16` holds the Darkness patches; the Tenchu patch is the
  working-tree diff on top (`git diff > tools/patches/xenonrecomp-tenchuz.patch`).
- Files written from Python on Windows: use `newline="\n"` or `write_bytes`;
  CRLF breaks the patches.

## Executable facts (disc default.xex)
- XDK 2.0.4552, encrypted + basic compression, load 0x82000000, entry 0x82410E68.
- `.text` 0x82270000-0x82809DDC, seven `.embsec_` code sections 0x82809E00-0x82829DB8,
  `.data` 0x82830000 (12 MB), `.pdata` 0x8224DE00.
- Stock XDK D3D9 static library and D3DX9 effects (`DATA/*.FXO`; a D3DX effect
  compiler is linked in). Engine prefix "K2X". XACT banks `DATA/*.xsb`, `xten.xgs`.
  Movies are `.wmv`. XNet/sockets imports exist for online play.
- Inline switch 0x825EFD30 (r19, 21 cases) is bounded by hand.

- setjmp 0x82657B00 / longjmp 0x826578C0 (libjpeg/libpng error handling) are
  translated to host setjmp/longjmp by the generator.

## Runtime layout (runtime/)
### Experimental System Link (2026-11-24)
- Disabled by default. Set `TENCHU_SYSTEM_LINK=1` and `TENCHU_NET_BIND` to a
  local IPv4 address to enable the native socket bridge. `TENCHU_NET_JOIN`
  redirects discovery to a host IPv4 address; `TENCHU_NET_NAME` sets the name.
- `tools/start_system_link_test.ps1 -SaveDirectory <fixture-save-folder>` starts
  isolated host/guest copies on 127.0.0.1 and 127.0.0.2 at 30 FPS. Saves are copied
  only on first use. It uses control files under `build/multiplayer/{host,guest}`;
  these replace controller input. Drive them with `tools/drive.py`. Append `quit`
  to each control file to stop the test. `-Visible` shows the test windows.
- Rebuild the generator with the complete patch series before regenerating the
  game module: multiplayer uses the FLOAT16_2 vector unpack instruction. The
  isolated generator used for initial testing is `../_Tools/XenonRecomp-tenchu-net`.
- Verified: two Windows instances discover/join, enter mission 1, reach matching
  shared results, return to the village, leave and immediately rejoin without
  restarting. A Windows guest joins a Linux host's village and movement replicates.
  Windows/Linux socket ABI tests and both runtime builds pass. Linux software
  rendering timed out during mission entry; a headless Linux host with a rendered
  Windows guest subsequently entered a mission, killed the objective using an
  assisted attack and returned to the village. Headless tests cap at 30 FPS too.
  Two headless Linux peers also entered a mission with simulated WAN delay and
  returned under jitter/loss; village positions replicated exactly. This does
  not verify the Linux renderer. Cross-platform missions on hardware,
  separate machines, high FPS and internet remain unverified. Four Windows
  instances now also join, complete mission 1 with assisted test saves, show
  matching shared results and return to the village. Reverse XNADDR lookup must
  reconstruct abEnet consistently: the title's sub_8236B180 matches peers by it.
- Native ports are UDP 11000/11001/11004 and TCP 11003 (guest ports 1000-1004
  are translated). Outgoing TCP uses ephemeral ports to avoid TIME_WAIT preventing
  immediate reconnects. TCP destruction half-closes send before joining the
  title's receive worker. Linux pending connect errors use Winsock numbering.
- See `docs/multiplayer.md` for test procedure, evidence and remaining work.
- No voice support; null voice-engine calls are guarded. Menus do not pause an
  enabled session. Identity currently derives from bind address. No relay,
  account service, persistent network identity or cheat/settings synchronization
  is implemented. This is a developer prototype, not released multiplayer.

Original code following Darkness's architecture (not copied files).
- `kernel/memory.*`: 4 GiB placeholder reservation; 0xA0/0xC0/0xE0000000 are views
  of one 512 MiB backing (E biased by 4 KiB). Virtual 0x40-0x70M, stacks
  0x70-0x7F0M, PCR pages 0x7FF00000+, kernel bump heap 0x80000000-0x81000000.
- `kernel/kernel.cpp`: handles, dispatcher (all waitable state in guest dispatcher
  headers; one global mutex + condvar, 20 ms recheck slices), guest threads (PCR +0
  TLS ptr, +0x100 KTHREAD, +0x10C cpu; KTHREAD +0x5C/+0x60 stack, +0x68 TLS,
  +0x14C id), APCs on alertable waits, `callGuest`, bring-up.
- `kernel/imports_*.cpp`: Ke/Ex/Mm, Rtl + printf, Nt file I/O (device mounts in
  imports_io.cpp), XAM (profile settings persist under %APPDATA%\TenchuZRecomp),
  offline NetDll.
- `gpu/null_gpu.cpp`: Xenos register file behind PPCMmioRead32/Write32 (template
  hook), command processor thread for ring + indirect buffers, vblank (60 Hz in 30 fps
  mode, 1 kHz otherwise).
- `audio/audio_driver.cpp`: XAudio render client -> XAudio2 (6 planar BE float channels, 256
  samples, 48 kHz). `audio/xma.cpp`: XMA decoder contexts (APU registers 0x7FEA0000).
- `kernel/control.cpp`: TENCHU_CONTROL live command file for automated testing.
- `host/gamepad.cpp`: SDL3 gamepads (tools/fetch_sdl.py, assets/gamecontrollerdb.txt). With
  TENCHU_CONTROL active, controller 1 comes from the control file and SDL is not polled.
- `host/overlay.cpp`: F1 menu (Dear ImGui 1.91.9b, tools/fetch_imgui.py; Win32 + DX11
  backends), modeled on Blitz2003's overlay.cpp. Drawn by the renderer before Present; the
  game pauses in VdSwap while open and the CP re-presents the last frame (presentAgain).
  Back+Start is filtered in XamInputGetState (filterGamePad) so the game never sees it.
  Esc opens and closes it (F1 no longer does). While it is open the audio driver stops
  ticking the title's mixer and stops the XAudio2 voice, and the next frame delta counts
  as one ordinary frame (overlay::takePause in the sub_8228E5C8 override).
  resolution_scale is a float (1, 1.5 = 1080p, 2, 3, 4): guest coordinates map to host
  pixels through scaled() with rounding everywhere. The hideout's lighting follows the
  PC clock (day in the morning, night at 4 AM): compare shots taken at the same time.
  Settings it changes are written back into TenchuZ.ini in place (saveSettings).
  host::g_mutex is recursive: handleMessage re-enters through ReleaseCapture (combo clicks
  crashed with "resource deadlock would occur"). Panes are NavFlattened (the pad reaches
  Resume/Quit); focusFirstOption() goes right before a page's first focusable widget.
  Controller remapping ([controller] in TenchuZ.ini, gamepad.cpp remap()): the menu reads
  the physical buttons (gamepadRawState), the game the mapped ones.
- `host/update_check.cpp`: F1 > Update, ported from Blitz2003's updater (GitHub latest
  release, SHA-256 digest check, tar.exe unpack, *.old-update backups removed at the next
  start, restart). Version = TENCHU_VERSION (CMake cache, from the env; the release
  workflow sets the tag). Test against a fake API: TENCHU_UPDATE_API=http://127.0.0.1:PORT
  plus TENCHU_UPDATE_AUTOINSTALL=1 (installs and restarts without clicks). Runs with
  TENCHU_CONTROL skip the startup check unless TENCHU_UPDATE_API is set.
- Game module boundary (runtime/guest/module_abi.h): the translated code is tenchu_game.dll,
  TenchuZ.exe has none. Runtime functions the module calls register by name: TZ_IMPORT(Name)
  for imports, TZ_OVERRIDE(addr) for replaced game functions (also list the address in
  config/overrides.txt; __imp__sub_X calls the original), TZ_MIDASM_HOOK1/2 after mid-asm
  hooks. recompile.py emits build/generated/ppc_module.cpp (forwarders, originals, data
  imports, descriptor); module_loader.cpp binds it and rejects ABI/layout/name mismatches.
  Bump kModuleAbiVersion when PPCContext, ppc_config.h or the ABI structs change;
  runtime/guest/ppc_config.h must equal the generator's copy (recompile.py checks).
- app/boot.cpp: disc choice (argv[1] file or folder, TENCHU_DISC, [game] disc, a game/
  folder up the tree, file picker), default.xex SHA-256, module search (TENCHU_MODULE,
  exe dir, %APPDATA% built + kit stamp) and the first-start build (make_module.ps1).
  Disc images are mounted read-only in place (kernel/xdvdfs.cpp, imports_io.cpp).

## Running
One-command build: `powershell -ExecutionPolicy Bypass -File tools/build.ps1 [-Iso <iso>]`
(generator in ../_Tools/XenonRecomp/build-tenchu with MSVC + Ninja, recompile, deps,
Ninja + clang-cl into build/windows-clang). The older VS build in build/native also works
(`cmake -S . -B build/native -G "Visual Studio 17 2022" -A x64 -T ClangCL`; tenchu_game
builds when build/generated has sources). Run `<build>/TenchuZ.exe game` (folder) or
`TenchuZ.exe <iso>`. Env: `TENCHU_TRACE=thread,file,io,xam,mem,mmio,dbg,swap` (or `all`),
`TENCHU_EXIT_AFTER_FRAMES=N`, `TENCHU_MODULE=<dll>`, `TENCHU_DISC=<iso>`, `TENCHU_AUTO_BUILD=1`
(skip the first-start prompt). Release: tools/package.ps1 -Zip; the first start of a release
runs tools/make_module.ps1 (recompile.py --strict + compile_module.py, about 110 s here).
Patches are byte-exact (.gitattributes): Git for Windows' autocrlf broke them in clones.
GitHub: github.com/8bitninja64/TenchuZ-PC (public). The build workflow builds and packages
the runtime on every push; a `v*` tag publishes TenchuZ-windows-x64.zip as a release. FFmpeg
for builds is the `deps-ffmpeg-n8.1.2-1` pre-release asset (ffmpeg workflow, run by hand),
pinned by SHA-256 in tools/fetch_ffmpeg.py: when build_xma_codec.py changes, run the
workflow with a new tag and update URL and SHA256 there.

Driving the game (preferred over timed scripts): `TENCHU_CONTROL=<file>` executes lines
appended at runtime (press/hold/release/stick/wait/shot/traceframe/dumpframe/quit, see
runtime/kernel/control.h). `python tools/drive.py <file> "press a" "wait 2000" --shot out`
appends commands and waits for the PNG. Path to the hideout from boot (with
`TENCHU_SKIP_MOVIES=1`, otherwise the logo and opening movies play first):
wait 14000, start, wait 3000, a (load save), wait 3000, down, a (Continue), wait 4000,
a (Solo Mission), ~16 s load. Forward-slash paths for `shot`.
Debug aids: `TENCHU_PS_OVERRIDE=<hash>=<hlsl>` replaces a pixel shader's color (e.g. r[6],
input.t[5]); `TENCHU_TRACE_FRAME`/traceframe logs every draw; dumpframe writes resolved
textures to build/resolved; `TENCHU_PROF=start,seconds` with trace `prof`;
`TENCHU_AUDIO_DUMP=x.wav` + tools/wav_levels.py.

## Status (2026-10-23)
- Title, menus, save/load, hideout and Mission 1 render on D3D11 at 30 fps; movies play
  through the title's own WMV player in real time; music and sound effects play.
- Fixed along the way (see git log): XAPI heap needs MEM_LARGE_PAGES 64 KiB commit
  rounding; eieio stores are ordinary memory unless in MMIO ranges; scratch
  registers are 0x1DC/0x1DD; INTERRUPT dispatches per CPU in its mask with the PCR
  processor number set; predicated type-3 packets (header bit 0) depend on bin
  mask/select; EVENT_WRITE_EXT (0x5A) must report screen extents or predicated tiling
  drops draws; rectangle lists do not always start at the right-angle corner;
  scalar ops with write mask 0 still update ps; threads keep their ExCreateThread
  affinity (flags bits 24-29) as PCR processor number (audio workers barrier on it).
- Audio: XAudio2 render driver works; 99% of waves are XMA (runtime/audio/xma.cpp
  emulates the decoder contexts with FFmpeg's xma2 in raw-frame mode, loops at packet
  granularity).
- Modern features: TenchuZ.ini (runtime/host/settings.cpp), borderless fullscreen
  (Alt+Enter/F11), keyboard+mouse merged into controller 1, resolution_scale 1-4,
  anisotropic filtering, host-generated mips, discrete GPU preferred.
- Frame rate: the title presents with interval 2 (device+13248) and times its logic with
  QueryPerformanceCounter (sub_824104E8), so unlocking is safe. frame_rate_limit != 30
  forces interval 1, runs the emulated vblank at 1 kHz, and paces with Present's sync
  interval (when refresh % limit == 0) or a timer in the CP (limitFrameRate).
- Performance: two threads bound the frame rate, the command processor and the title's
  frame thread (the one calling VdSwap). TENCHU_TRACE=hostprof + the control file's
  `profile` command samples both (the runtime has /Z7 symbols); gputime's "cp idle" and
  "mem waits" show which one waits on the other. Sweep scripts: build/live/sweep.sh
  (TENCHU_FRAME_RATE=240 measures headroom).
- Guest memory mirror: physical memory has a 512 MB GPU copy (xenos_backend mirrorRange),
  uploaded per 4 KiB page. Memory::watchPages write-protects uploaded pages in all three
  views; the first guest write faults, a vectored handler unprotects the page and clears
  it for every watch client (mirror, textures). OS writes into guest memory do not fault:
  call Memory::prepareHostWrite first (NtReadFile does). Vertex streams and list-primitive
  indices are read from the mirror in place (direct draws); pages rewritten every frame
  turn hot and use the per-draw ring copy. Textures are revalidated only after a write.
- Vertex data must never be reused from an earlier copy without that check: the title
  rewrites dynamic buffers (same base/size) between draws (one-frame black tiles and
  stretched polygons). Ring copies take only the draw's index range (vertexStreams).
- Generator: CR/CTR/XER/reservation are function locals (config/tenchuz.toml). Register
  and non-volatile locals stay off: ~90 analyzer-split functions read r11/r12 (and
  non-volatiles) live from the code that jumps into them, and the game hangs on save
  load with them on. /fp:precise measured no gain over /fp:strict: keep strict.
- Guest loads/stores (runtime/guest/ppc_context.template.h) are plain host accesses with
  no checks. MMIO (0x7FC00000-0x7FCFFFFF, 0x7FE00000-0x7FEFFFFF) stays unmapped: plain
  accesses fault into kernel/mmio_fault.cpp, which decodes the x86 mov/movzx and calls
  PPCMmioRead32/Write32 (~5 per frame). Never commit memory in those ranges. Null
  (first 64 KiB) is committed zero memory. eieio-marked PPC_MM_* keep explicit routing.
- Emulated vblank is 1 kHz for unlocked rates (60 Hz in 30 fps mode): Present parks the
  GPU until the next vblank, so a coarse tick quantizes frame times.
- Command processor hot paths: type-0 register runs without side-effect registers are
  bulk-copied (writeRegisterRun); shader constants upload straight from the register
  file when constantsWritten is set; the backend's BoundState skips unchanged D3D calls
  (anything else that binds state must call forgetBoundState, e.g. resolve, swap, the
  texture cache's mip generation via pipelineChanges). TENCHU_TRACE=cpstats counts packets.
- Native replacements of hot guest functions live in runtime/kernel/native_overrides.cpp
  (TENCHU_TRACE=verifynative runs the original too and logs differences).
- Never block the title's threads on host devices: gamepad.cpp publishes snapshots; SDL
  calls (enumeration, rumble) ran under the title's lock and caused 30-250 ms hitches.
- The upload ring must not wrap inside a draw: wrapping maps with DISCARD (renames the
  buffer), so streams copied before the wrap are gone for that draw. Draws reserve their
  total upload first (reserveUploads). This was the remaining one-tile glitch source.
- Shaders compile on worker threads (draws skip until ready) and are cached on disk in
  %APPDATA%\TenchuZRecomp\shadercache keyed by translated HLSL + flags; skinned vertex
  shaders take ~5 s each in FXC, which used to freeze scene loads for up to a minute.
  TENCHU_SYNC_SHADERS=1 compiles inline (deterministic captures).
- Only player 1 is signed in: all controllers merge into user 0 (a pad seen as player 2
  made the game refuse to load/save). Test the real input path with build/live/keys.py
  (posted keys, no control file); TENCHU_CONTROL_USER picks the control file's player.
- Jump tables: tools/audit_switch_tables.py checks every generated switch register against
  the disassembly; run it after regenerating with new switch tables.
- Flicker hunting: control-file `burst <n> <dir>` saves consecutive frames;
  `python tools/flicker.py <dir>` reports one-frame glitches (region ratio > 1.5 is real;
  the per-block "spike" list also catches ordinary motion). Navigation by timing alone is
  fragile: keep waits generous (build/live/nav_hideout.txt uses 17/6/6/6/18 s).
- Hybrid laptop (Intel iGPU + RTX 3070, 240 Hz): verify rendering on NVIDIA. GPU
  differences found so far: interpolated alpha just below 1.0 (alpha test now
  quantized), 0*inf in normalizations (XMul helpers).
- Save (content/00000001/TENCHU_Z/tenchu.bin, 5216 bytes, no checksum): chapters of mission
  records at +0x500, per-difficulty status bits 0|1 = cleared; tools/save_unlock.py marks
  missions cleared so Mission Select offers all 50. Unset XAM title settings must read as
  source 1 (default), or the game copies zeros (dead buttons, volume 0).
- XMA (runtime/audio/xma.cpp): streams start at the title's input read offset (not packet
  0), a failed packet moves on (retrying it reset the position: endless failures, lag, a
  freeze through the context mutex), packet header byte 3 skips other streams' packets
  (Xenia's rule), passes are bounded and silent loops end. FFmpeg's log is quiet unless
  TENCHU_TRACE=ffmpeg. The rustling bushes in Mission 1 exercise all of this.
- Frame time: 0x82B57824 is milliseconds per frame (sub_822929D0). Effect code (water
  ripples, type 85) converts it to 30 Hz ticks with int(ms * 0.03 + 0.5), 0 above ~60 fps,
  so effect lives never counted down. midasm_hook entries in config/tenchuz.toml replace
  those values with carried whole ticks/ms (native_overrides.cpp). New frame-rate bugs:
  look for fctiwz of values derived from 0x82B57824. Debug aids: TENCHU_SKIP_VS,
  TENCHU_FIND_WRITER=<vs hash> / TENCHU_PROBE_RANGE=<pages> (guest writers of memory),
  TENCHU_PROF_LINES=<function> (hot source lines; the generated code has /Z7 symbols), control
  commands findf (search guest memory for floats) and watchw (hardware write watchpoint;
  its fn is the last function entered, often a save helper: read the backtrace/lr).
- Frame delta: sub_8228E5C8 stores the QPC delta in seconds at 0x82B577BC (read through
  sub_8228E5B8 by everything that moves). Measured on the title's thread it swung 7-10 ms at
  120 fps (player shook against the camera: "motion blur" while running); the override
  smooths it (display period while the limit holds, else an average; the rest carried).
  TENCHU_TRACE=rawdelta disables it; TENCHU_TRACE=playerpos logs ms and position per frame.
- Game camera (vtable 0x821DB970, update sub_823E1F30) steps in fixed 16 ms steps (carry
  +348, steps +432), so above 62.5 fps it moved every other frame: the real cause of the
  "motion blur" on the character. The camera copy sub_823E0C40 (eye +16, target +32 to the
  renderer via globals 0x8340BD80/BD50) now gets the camera interpolated between its last
  two steps (written into the camera for the copy, true state restored before the next
  update; native_overrides.cpp). TENCHU_TRACE=judder logs the first static mesh's
  view-projection rows per frame (project the player with them to see on-screen motion);
  nocamlerp disables the interpolation. Lighting features cost ~1%: the hideout runs ~190
  fps unlimited either way (CPU-bound emulation).
- User clip planes: PA_CL_CLIP_CNTL bits 0-5 + PA_CL_UCP_n (0x2388) become SV_ClipDistance
  in translated vertex shaders (cbuffer b2). The water reflection pass clips at the water
  plane with plane 0; without it submerged legs showed upside down. TENCHU_TRACE=noucp.
- Shader debugging: TENCHU_DUMP_SHADERS=<dir> writes every translated shader's HLSL;
  traceframe also logs resolves in order ([draw] resolve ... -> dest).
- Wave water (sub_823C30E8, type 1 Gerstner waves, table 0x833AF5E0): the phase advanced
  a constant per frame; WavePhaseStepMidAsmHook scales it by the frame time.
- Shader exports: with export_data set, the scalar op also writes the vector destination;
  a component in both write masks is 1.0, in neither (scalar_dest_rel set) 0.0 (Xenia's
  rule). Writing the scalar to scalar_dest left water's projected w unset: no reflection.
- Front end: the game mode task (scheduler list head 0x82B5A65C, next +40, callbacks
  +24/+28) runs title 822A5CB8/822A2370, load prompt 822A2CC0, main menu 822A55B8/
  822A24B8, hideout 822A3920. Their animations count frames: overrides note front-end
  frames and host::activeFrameRateLimit() holds presents to 30 meanwhile
  (TENCHU_FRONTEND_UNCAPPED=1 disables). Control command 'list' walks such lists.
- Grapple (works; LT is the Aid/guard button, not the hook): RS click aims, LB fires. The
  verdict sub_82363860 needs the look direction >14.5 deg up, a 1400-unit ray hit
  (823DC650) without attribute bits 0x44, and the hit within 1100 of bone 24; it stores the
  hook point at player+4416/+5200 (player = *0x82B58A58). Lit reticle tint 0xFFFFFFFF, dim
  0xFFA0A0A0. States: 34 throw, 35 zip, 15 fall (hook points mid-wall end in a fall).
- Launcher steps (app/boot.cpp, recomp-hub.toml; no window, "progress <0-1> <text>" lines):
  --prepare, --launcher-art (host/launcher_art.cpp: title.xpr ttl + ttl_bg to PNG, the menu letters
  of native_text.cpp traced to a TrueType font; <user>/launcher, "ready" last) and
  --compile-shaders (gpu/d3d11/shader_cache.cpp, also the cache the renderer uses). Everything made
  from the disc stays on the player's PC: never commit or package it.
- Open Launcher (host/launcher_link.cpp; Esc menu and Recomp Settings > Game): writes the file
  named by RECOMP_HUB_RETURN, which the waiting Recomp Hub looks for after the game, or starts
  recomp-hub next to the game with --show-hub. Hidden when neither is there.
- Shaders ahead of play (gpu/effect_shaders.cpp): the title's shaders are in 12 DATA/*.FXO files.
  Pixel shaders are loaded as stored; D3D fills a vertex shader's fetch words from the vertex
  declaration, which bindLayout() repeats for each layout in vertexLayouts(). Check after a change:
  test_effect_shaders <DATA> <TENCHU_DUMP_SHADERS folders> (81 of 84 recorded shaders found; the
  other 3 are small ones inside default.xex and compile in play). A new layout in play shows as
  "compiled vs_5_0" with TENCHU_TRACE=compile after --compile-shaders.
- Cheats (runtime/kernel/cheats.cpp, F1 > Cheats; control-file "cheat <id> on|off"; the toggles are
  kept in [cheats] of TenchuZ.ini, ignored when multiplayer is on): characters
  keep life at +0x118C (max +0x1188, guard gauge +0x1190, poison +0x11CC.. +0x11D8, type +0xA0
  with bit 0x1000 = player); every hit goes through the damage routine sub_822D8C20 (r3 target,
  f1 damage, r5 attacker; items carry the owner id at +0xCC). AI list u32[64] 0x82B57930, count
  0x82B58E6C; AI state +0x1420 (3 patrol, 6 noise, 7 spotted, 10 combat), sight check
  sub_82309910, think sub_822F2988 (contact timer +0x1458), noise sub_8228F3C0. MGR =
  *0x82B57814 (game data): profile MGR+0xA0 (money +0x1E8 from MGR, skill masks MGR+0x440/0x444,
  costume masks MGR+0x1F0/0x230, mission stats MGR+0x400), inventory MGR+0x470 (entries
  {id 0x10000+i, stock, flags} at +8, carried ids +536 / counts +708). Jump table 0x829D4998
  (32-byte rows, height at +0x1C), gravity 0x8200E600, grapple zip 0x820242D4 and hit distance
  0x820242BC. Player states: 0 idle, 11/12 jump, 15 fall, 34/35 grapple, 36 swimming. Jumping is
  disabled in the hideout. Verified in game: health (combat at 140/140 vs 140 -> 0 without),
  invisible (+ silent: a guard 80 units away stays on patrol; without: combat), actions, jump
  (rise 232 -> 402), run (top speed x1.75, also when on before spawning), data patches; the
  damage hook sees player attacks (TENCHU_TRACE=cheats logs every damage call). Guards block
  most swings, so a boosted normal hit (one-hit kills) was not observed yet.
  Costumes: equipped menu choice u8 PROFILE+528+c (c 0 hair, 1 hood, 2 torso, 3 waist cloth,
  4 arms, 5 legs, 6 scabbard, 7/8 swords); the model is built from a 192-byte descriptor at
  PROFILE+672 (+0 face, +4 hood, +8 arms, +0xC torso, +0x10 waist, +0x14 legs, variants
  +0x18.., +0x30 hair, +0x8C gender) copied by sub_8234BDD0 into the costume object
  (player+0x1250) and loaded by the PlayerModelLoad task (sub_8234B558; -1 skips a slot). Parts
  are complete meshes (no body underneath); index 0 of arms/torso/legs is bare skin.
  Testing aids: control "poke <addr> <hex>..." writes guest words; the player moves by
  writing both +0x70 and +0xD80 (x, y, z floats). A closed-loop test bot (peek positions,
  steer the stick from the observed motion, teleport next to a guard) drove these checks.
- Resolved textures are allocated padded (resolve widths round up): fetches scale UVs by
  fetch size / host size (g_textureScale), or blur chains drift (lantern bloom offset).
- Saved profile settings once had all volumes at 0 from button-mashing tests: if the
  game is silent, check Options > Sound Settings before debugging audio.
- Graphics extras ([graphics], F1 > Graphics, gpu/d3d11/post_effects.*): the scene composite
  ps 7582CB38B8D839B4 (DOF + bloom before the HUD; scene on fetch 2, depth resolve on fetch 3
  as 20e4-as-unorm, reversed Z) reads a processed copy: GTAO, CAS, experimental indirect
  light. The camera is voted from depth-writing draws' vertex constants (c0-c3 rows, c3-c6
  columns; validated 16:9 perspective). TENCHU_TRACE=postfx logs it and skipped composites
  (and other composite-like shaders), aoview shows the occlusion. Stable bloom: at scale > 1
  the bloom shrink ps 723D9B291D342106 reads a guest-size FP16 box average of the scene.
  MSAA override: host sample count of the 2x targets (keys and guest sizes stay 2x). The
  present scales with Catmull-Rom (up) or a box filter (down). Offline tests of the passes
  are easy: post_effects.cpp only needs host::settings, logf and traceEnabled.
- HDR: ResizeBuffers needs the back buffer unbound (the F1 menu re-presents). The HUD mask
  is a copy of the composite's target taken right after the composite (the HUD follows in
  the same target); the present's blit writes "still matches" into alpha
  (TENCHU_TRACE=hudmask screenshots show it). Nits 0 = the display's peak / Windows' SDR
  white (polled on its own thread).

## Linux (2026-10-25)
- Same renderer: D3D11 through DXVK-native 3.1.1 (SDL3 WSI, DXVK_WSI_DRIVER=SDL3 set in main),
  HLSL through vkd3d-shader 1.19 (runtime/platform/d3dcompile_vkd3d.cpp: own D3DCompile, since
  vkd3d-utils' COM uses ms_abi; prelude defines isnan/isfinite; failures are logged
  [d3dcompile]). tools/patches/vkd3d-clipdistance.patch: SV_ClipDistance in VS/GS/PS signatures
  and GS input arrays (rectangle lists drew half quads without it). 2x MSAA is optional in
  Vulkan: validatedMsaa falls back to 4x, else 1x (lavapipe).
- Platform layer: runtime/platform/win32_compat.h (force-included on Linux: small Win32 calls,
  VK_/WM_ constants, waitable timers), win32_files.h (CreateFileW/ReadFile/... on fds, FILETIME),
  window_sdl.cpp (SDL events -> the Win32 messages input.cpp and the F1 menu already handle;
  PostMessageW = SDL user event; platform::currentEvent() for ImGui's SDL3 backend and relative
  mouse motion). kernel/fault.cpp: one access-fault dispatcher (vectored handler / SIGSEGV with
  REG_ERR bit 1 = write) for the watched pages and MMIO. Memory: mmap PROT_NONE 4 GiB + memfd
  mapped at A0/C0/E0 (E at offset 4 KiB). Guest threads: pthreads with 16 MB stacks; Suspend is
  cooperative (new threads start suspended; waits are suspension points). Crypto (XEX AES,
  SHA-256) is portable (runtime/platform/crypto.cpp) on both platforms. watchw and hostprof are
  Windows-only. User dir $XDG_DATA_HOME/TenchuZRecomp (userDataDirectory()).
- Module: tools/make_module.sh (bundled Zig from tools/zig.tar.xz, else clang++; g++ cannot
  build the generated code), compile_module.py's Linux mode, first start window
  app/first_start_linux.cpp (from Blitz). The Linux generator is built with
  -DCMAKE_CXX_FLAGS=-UXENON_RECOMP_USE_ALIAS: its output is then byte-identical to the MSVC
  generator's (with aliases it emits weak aliases instead of wrappers). recompile.py runs on
  Python 3.10 (TOML subset reader, no file_digest); xex_image.py decrypts with libcrypto via
  ctypes or pure Python.
- Build: tools/build_linux.sh (dev, build/linux-clang), tools/build_linux_release.sh (Ubuntu
  22.04 container, CI), tools/package_linux.sh (TENCHU_MAX_GLIBC=2.35). Dependencies:
  tools/install_linux_deps.sh (apt), tools/setup_linux_deps.sh (pinned sources into
  build/deps-linux or TENCHU_DEPS_DIR; work tree TENCHU_DEPS_WORK, default ~/tenchu-deps).
- WSL testing (Ubuntu 26.04, lavapipe, WSLg): scripts in build/linux (build_runtime.sh,
  module_build.sh, run_title.sh with a control file; nav_hideout.txt). Copy saves into
  ~/.local/share/TenchuZRecomp/content or the game starts at character creation.

## D3D facts (device at *VdGlobalDevice = 0x40001600)
- Present = sub_8241BDE0 (park GPU on SCRATCH1 + vsync callback 8241BD50) then
  sub_8241BF50. Interrupt handler 82425D88. Kick-off thread 82431D28 runs recorded
  command lists (interpreter 824318A8) handed over through interrupts.
- Kick (ring IB submission) sub_824262B8; resolve-like sub_8241CC58.
- Fence/status block *(dev+10768) = physical 0xB000 (+0 fence, +4 consumed CB ptr).
- FXO files are a custom effect format (magic A3D70141), no XDK shader containers.

## Next steps
1. Gameplay check of missions (combat, stealth kills, cutscenes in DATA/CUTSCENE).
2. Modern features as in Darkness: keyboard/mouse, settings file, fullscreen/borderless
   with Alt+Enter, resolution scaling (render targets are host textures already) and
   widescreen/ultrawide, frame pacing.
3. XMA loop fields (loop_start/end/count) are not implemented; check that looping
   sounds and music keep playing.

## High-FPS animation fixes (2026-11-24)
- Water caustics: mission 1, enter the water at spawn and face the stone walls.
  Stage metadata uses a zero-delay 16-image texture atlas. sub_823A0AB0 receives
  elapsed 30 Hz ticks in f2, but its zero-delay path advanced every presentation.
  The override carries the fraction in material+0x130 and uses the original UV
  calculation only when a whole tick passes. Positive-delay materials retain
  their existing path. Freezing just this atlas in a test made the wall pixels
  identical between shots while the water continued moving.
- In-engine cutscenes: sub_82273428 drives frame-indexed script events
  (sub_822725A0, +0x22) and camera tracks (+0x1968). Event dispatch compares exact
  frame indices. Hold presentation at 30 while this player has an active script;
  the selected gameplay limit resumes within 250 ms afterward. The diagnostic
  TENCHU_CUTSCENE_UNCAPPED environment variable bypasses this hold.
- Verification: Windows and Linux runtime builds passed. Full existing regression
  suite passed; test_animation_timing covers 15/30/60/120/144/240 Hz, wrap, carried
  fractions, invalid deltas, and the temporary cutscene cap/restoration. In-game
  at a 120 FPS limit: mission 1 wall atlas advanced 61 images in 2.0367 s (29.95/s);
  mission 2 intro camera advanced 15 frames per 0.5 s and completed normally.
  Gameplay afterward measured 345 scene updates in 3 s (115/s, cap released).
  Evidence is local and ignored under build/fps-effects-baseline; no game data
  belongs in commits. Linux was compile-checked, not gameplay-tested here.

## Performance and presentation (2026-11-26, issues #7, #9, #10)
- The frame thread spun a whole core in D3D's GPU wait step sub_82425790 (callers 82425B10,
  82425BA8, 824267D0, 82431820): 99% CPU even at 31 fps on an Intel iGPU. The override spins
  50 us, then sleeps on gpu/gpu_progress.h (command processor progress counter; WaitOnAddress /
  futex, at most 1 ms per round). Measured on the Intel UHD (TENCHU_TRACE=defaultadapter): frame
  thread 99.5% -> 21%, 1.40 -> 0.64 CPUs, same fps. TENCHU_TRACE=gpuspin restores the spin.
- MSAA "off" (msaa = 1): Intel UHD mission 1 28-31 -> 34-35 fps; RTX 3070 +4%. Anisotropy and
  stable_bloom changed nothing measurable on the iGPU.
- Tearing: the swap chain has DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING when supported and vsync-off
  presents use DXGI_PRESENT_ALLOW_TEARING; without it a borderless fullscreen window (independent
  flip) was held to the refresh rate, and only while it had focus (#7). Not verified on a 60 Hz
  monitor here (the laptop panel is 240 Hz).
- Game speed holds at low fps: mission 1 run speed 387 units/s at 60 fps, 386 at 20, 374 at 15,
  355 at 10 (build/live/speed_m1.py, control command `fps <limit>` changes the limit at runtime).
- Measuring: build/live/perf_m1.py <label> [ini key=value...] [cpus=N] [igpu] [threads] (mission 1
  spawn, unlimited fps, [present] trace); tools/thread_cpu.py (CPU per named thread; the runtime
  names its threads on Windows and Linux). An exact 20.0 fps run = NVIDIA's background-window cap
  (the test window lost focus): discard it. The laptop's speed varies between sessions; compare
  A/B runs taken back to back.
- #10 (v0.3.5 "worse visuals"): the released v0.3.4 and v0.3.5 packages, each with its own
  bundled-Zig module, render mission 1 at resolution_scale 2 identically here (0.05% of 3D pixels
  differ, animation timing). Needs the reporter's v0.3.5 screenshot, GPU and settings.
- Generator: Tenchu now uses its own tree ../_Tools/XenonRecomp-tenchu. The shared
  ../_Tools/XenonRecomp (also used by the Lollipop Chainsaw port) carries a manual float16_2 edit
  that duplicates xenonrecomp-system-link-half.patch, so it no longer compiles with Tenchu's
  series ("case value '3' already used").

## Character shadows (2026-11-28, issue #11)
- Shadow map: a 1024x1024 D24FS8 depth target rendered from the shadow light in two 512-wide
  passes (window offset 0 / -512 into a 560-pitch EDRAM surface), resolved (src 4) into one
  texture at 063F0000 in mission 1. Receivers (K2XMesh/K2XSkinMesh, e.g. ps 85EE37AF86486514)
  read it as g_ZbufferSamp = fetch constant 8, format 23 (k_24_8_FLOAT), with a 13-tap filter.
  The effect parameters and their registers are in DATA/*.FXO (raw D3D constant tables,
  header 0x1C, no CTAB magic): g_bShadowEnable = PS bool b0 (BoolConstant(128) in the
  microcode), g_bImpactLightFlag = c10, g_vImpactLightRange = c8 (500).
- Cause 1: control-flow opcode 13/14 (COND_EXEC_PRED_CLEAN) tests a bool constant like
  COND_EXEC (Xenia ucode.h), not the predicate. The translator tested p, so the shadow blocks
  ran only when a stale predicate happened to be set: never. tools/test_shader_control.cpp.
- Cause 2: depth resolves were stored as the k_24_8 reading (20e4 bits as unorm). A
  k_24_8_FLOAT fetch returns the 20e4 value itself. Depth resolves are now R32G32_FLOAT
  (x k_24_8, y k_24_8_FLOAT; ResolvedTexture::depth) and bindTextures remaps the fetch
  swizzle by format (depthResolveSwizzle). The scene composite still reads x.
- Resolves land at the rectangle's position after the window offset (Xenia GetResolveInfo):
  the shadow map's second-tile resolve during the first pass used to overwrite 48 columns of
  the left half. Copies clipped to nothing are skipped; clears keep the EDRAM rectangle.
- Debug aids: dumpframe saves depth resolves as gray (range logged as [dump]); traceframe
  logs fetch format and swizzle of resolved textures. build/live/shadow_m1.py (mission 1
  frame capture) and shadow_run.sh (runs around, screenshots after each move).
- Cost: the shadows are real work again. RTX 3070: no measurable change (168 -> 176 fps,
  noise). Intel UHD: 29 -> 22-25 fps at msaa 2 (MSAA off gains more than that back).
- Depth of field: the scene composite (ps 7582CB38B8D839B4) reads the scene depth resolve as
  k_24_8_FLOAT too, so before #11 its depth of field got the wrong reading and barely blurred.
  Now it softens distant scenery like the original (far gate edge energy at scale 3: 2.13 -> 1.76).
  [graphics] depth_of_field = false (F1/Esc > Graphics) binds a variant of that shader whose blend
  factor saturate((depth - c4.x)^2 * c255.x * c5.x) is forced to sharp (CompiledShader::
  pixelNoDepthOfField, built from the translated HLSL; bloom unchanged; far gate back to 2.12).
  The scene depth resolve needs both readings (composite k_24_8_FLOAT, our ambient occlusion
  k_24_8): keep depth resolves R32G32. A single-channel variant with lazy conversion was tried
  and dropped for that reason.
- Test runs: build/live scripts force fullscreen=false and a 1280x720 window whatever the player's
  TenchuZ.ini says, and restore the file afterwards.

## Color & lighting (2026-11-29)
- F1/Esc > Color ([color] in TenchuZ.ini): exposure, temperature, tint, contrast, saturation,
  vibrance, atmospheric haze (strength, distance, color) and presets (Original, Moonlit night,
  Warm lanterns, Vivid; overlay.cpp kColorPresets). host::colorGradingActive() is false at the
  neutral defaults, and then nothing changes: no scene copy, the plain blit.
- Graded at presentation (renderer.cpp kBlitShader psGraded), not mid-frame: the F1 menu
  re-presents the paused frame, so slider changes show at once. Only pixels that still match
  the copy of the composite's target taken before the HUD (sceneOnly, the HDR mask's test) are
  graded: HUD, menus and movies keep their colors. Linear light: white balance and exposure,
  haze, contrast around mid grey on luminance, saturation and vibrance; alpha = scene mask (HDR).
- Haze distance: the composite's depth resolve (fetch constant 3, y = k_24_8_FLOAT reading)
  and the voted camera projection (PostEffects::cameraProjection; wantsProjection is on while
  haze > 0), handed to present as SceneDepth (held for presentAgain). The sky gets full haze.
- Live preview from neutral settings: the scene copy is also taken while the menu is open, and
  VdSwap lets the game finish one more frame after each opening before it pauses (controls are
  already neutral; overlay::openings), so the paused frame has its copy; notePauseEnded re-arms
  takePause for the resume. The haze's depth and camera are noted while the menu is open too.
- Cost (mission 1, unlimited): RTX 3070 at scale 3, neutral 171/165 fps, Moonlit night 161/155
  (~0.37 ms: the 4K scene copy); Intel UHD at scale 1, 26.6/26.9 -> 26.2/26.3 (~1.5%).
  Neutral settings cost nothing (no copy, plain blit).
- Testing: control-file 'set <section> <key> <value>' changes a setting for the run; 'shot' also
  takes the paused frame under the menu (captured before the menu is drawn).
- build/live/shadow_m1.py and perf_m1.py add [color]/depth_of_field keys missing from the
  player's TenchuZ.ini for a run (and restore the file).

## Linux audio stutter (2026-11-30, issue #12)
- Steam Deck: a 3 s stutter every 80 s. The audio thread ticked every 5333 us (true frame
  5333.33 us: 62.5 ppm fast, so ticks slid past the device's pulls by a frame every ~85 s), and
  kept 4 frames (1024 samples) queued: exactly SDL3's default device buffer at 48 kHz
  (SDL_GetDefaultSampleFramesFromFreq; PipeWire's node.latency), so pulls had no margin.
- Fix (audio_driver.cpp): exact ticks (start + n * 256/48000 s); on Linux the queue target is the
  device buffer (SDL_GetAudioDeviceFormat, re-read every 10 s) plus kHeadroom = 4 frames.
  TENCHU_AUDIO_HEADROOM overrides it. Windows keeps 4 frames (XAudio2 takes 10 ms passes).
- Underrun detector: SDL's get callback (additional_amount) / XAudio2 OnVoiceProcessingPassStart
  (BytesRequired). Logged as "[audio] N underruns in the last 10 s"; TENCHU_TRACE=audioq logs each.
- WSL (PulseAudio over WSLg, 768-sample buffer), title screen 300 s: before 2018 underruns
  (3.5% of the sound missing), exact tick + 2 frames 456 (0.8%), + 4 frames 18 (0.02%, a few ms
  each). build/linux/audio_log.sh summarizes a run. Not verified on a Steam Deck.

## Online identity, presence and Steam (2026-12-02)
- Esc > Multiplayer ([multiplayer] enabled/network/address/name/steam_findable) or the launcher's
  environment (TENCHU_SYSTEM_LINK=1 wins: TENCHU_NET_BIND/JOIN/NAME, TENCHU_NET_MODE=steam) decide
  multiplayer once at start (net/config.cpp, app/main.cpp -> net::startMultiplayer). Menu changes
  apply after "Restart now". While on, frame_rate_limit is held at 30 in memory; TenchuZ.ini keeps
  the player's own value (settings.cpp chosenRate / rateOverridden).
- Identity (net/identity.cpp): Ed25519 key (Monocypher 4.0.2, runtime/third_party, BSD-2/CC0,
  compiled as C++) in <user dir>/identity.key (TENCHU_IDENTITY_FILE overrides). Player ID =
  BLAKE2b-128(public key), friend code = its first 40 bits in Crockford base 32 (XXXX-XXXX), XUID =
  0xE0000000 | first 32 bits (XamUserGetXUID while multiplayer is on; offline keeps the fixed one).
- Presence (net/presence.cpp): UDP 11010, packets "TZP1" + type + time + public key + key=value
  fields + signature (decode checks signature, +-15 min clock window). HELLO every 6 s (2 s while
  the page shows) to broadcast (LAN mode, not on 127.x), launcher join address, typed addresses,
  friends' saved addresses, known players, Steam peers; HERE answers. Players keyed by Player ID with
  all their addresses (LAN/VPN/Steam/this PC). friends.txt in the user dir. INVITE/ANSWER to one
  player (notice drawn at the top while the menu is closed). The title's System Link broadcast
  (imports_net sendto 255.255.255.255) also goes to presence::discoveryTargets(); hosting = the
  title listening on TCP 11003. Control commands: mp add|invite|accept|decline|players.
- Steam (net/steam.cpp): no SDK; steamclient64.dll (registry ActiveProcess/SteamClientDll64) or
  ~/.steam/sdk64/steamclient.so, CreateInterface("SteamClient023"), vtable slots from the SDK's
  steam_api.json (Steamworks.NET CodeGen copy), manual callbacks through Steam_BGetCallback /
  Steam_FreeLastCallback / Steam_GetAPICallResult. App 480 (Spacewar), rich presence tenchuz=1 and
  code; friends running it become peers. Findable: an invisible lobby with tenchuz/code/sid/name,
  found by RequestLobbyList string filters (worldwide). Virtual address per SteamID in 127.64/10;
  the bridge binds each peer's address on UDP 11000/11001/11004/11010 and TCP 11003; channel 0
  datagrams [src port][dst port][data] unreliable, channel 1 streams [op][opener][id] OPEN/DATA/
  FIN/RESET reliable. CSteamID returns go through a hidden pointer on Windows (MSVC member ABI).
  TENCHU_STEAM_FAKE=<n> + TENCHU_STEAM_FAKE_PEERS ("id:name@ip") + TENCHU_STEAM_FAKE_BIND replace
  Steam by UDP <ip>:21000+n for tests. Two copies on ONE PC cannot run Steam mode: the title puts
  its own address in what it sends, so each player's virtual address must be the same everywhere,
  and both copies would bind it. Test it in two Linux network namespaces (tools/virtual_network.sh).
  tools/start_system_link_test.ps1 -NoJoin tests presence-only discovery in LAN mode.

## RecompLauncher (2026-12-02, issue #14)
- recomplauncher.json (repo root, schema https://recomplauncher.com/schema/recomplauncher.json) is
  packaged next to the executable by tools/package.ps1 and tools/package_linux.sh. It asks for the
  disc (.iso or folder, checked for default.xex), starts TenchuZ(.exe) with it, edits TenchuZ.ini
  ("section/key" settings) and backs up {data}/content, {data}/friends.txt and TenchuZ.ini. The
  player identity key is deliberately not in "saves" (cloud sync).
- Under the launcher: RECOMPLAUNCHER_DATA is the user folder (kernel.cpp userDataDirectory, before
  portable mode), and RECOMPLAUNCHER=1 turns the updater off (update::launcherManaged; the Update
  page says the launcher updates the game). Started normally nothing changes.
- Validate after edits: pip install jsonschema, then Draft7Validator against the schema.
- 2026-12-09 audit against docs/ADD-SUPPORT.md: check.ids ["465307D7"] (the xex title ID) and
  dumps from Redump disc 11829 (USA, Europe: 7835492352 bytes, CRC32 b26af6db) for Verified Copies;
  "prepare" = `TenchuZ --prepare --disc=<disc>` (boot.cpp prepareForLauncher): no window, no question,
  make_module output turned into "progress <0-1> <text>" lines, "progress 1 Already built" when the
  module stamp matches, wrong-input game <reason> for a bad disc (exit 2). done = {data}/game_code.ready
  (same name on every system, written with the stamp by markBuilt, removed by unmarkBuilt).
  folders.mods = {install}/mods (next to TenchuZ.ini) with an Open Mods Folder action. README badge
  links recomplauncher.com/game/tenchuz-pc.
- Recomp Standards follow-ups (2026-12-09):
  - TenchuZ.ini (and mods/, lava_Floor_Log.txt beside it) live in RECOMPLAUNCHER_DATA under the
    launcher, and in the user folder when APPIMAGE is set (a mounted, read-only AppImage); otherwise
    next to the executable as before (host/settings.cpp settingsPath). recomplauncher.json lists
    {data}/TenchuZ.ini in place of {install}/TenchuZ.ini (same position in saves), and {data}/mods.
    THE NEXT RELEASE NOTES must tell RecompLauncher players: settings start from defaults once (or
    restore a backup on the Saves tab), and texture packs/file mods move to recompdata/mods.
  - Shader cache: <user>/cache/shaders (cache/ is skipped by launcher backups; it is also the
    guest's cache: device). The old <user>/shadercache is deleted at start.
  - Releases carry each package twice: TenchuZ-<tag>-<platform> and the fixed name the in-game updater
    of older releases downloads (update_check.cpp kPackage). Linux also ships TenchuZ-linux-x64.AppImage
    (tools/make_appimage.sh: the tarball folder + AppRun/.desktop/assets/TenchuZ.png; CI pins
    appimagetool 1.9.1 and type2-runtime 20251108 by SHA-256). Run from an AppImage (APPIMAGE set), the updater
    downloads TenchuZ-linux-x64.AppImage, checks its SHA-256, writes <image>.update beside it, renames it
    over the old file and restarts into it (tested in WSL with a fake API and a stand-in file). Local runs of appimagetool were refused by the session's safety check (downloaded
    binary): the AppImage itself is only built and checked in CI.
  - Android: RecompSaveDoor.java (unchanged copy from elripalda/RecompLauncher docs/android, GPL-3.0)
    with recomplauncher.saves = {external}/user/content, for RecompLauncher cloud saves.
  - make_module: python -B (no __pycache__ in the release's tools/); compile_module.py deletes the
    import library Zig's Windows link leaves beside tenchu_game.dll.
  - Achievements: the game calls XUserWriteAchievements (sub_8240ED18, XGI message 0xFB/0xB0008:
    {count, ptr} of {user index, id}) from its own wrapper sub_82282D40. imports_xam.cpp catches it
    before net::dispatch and host/achievements.cpp keeps <user>/achievements/465307D7.toml in
    ReXGlue's format, which RecompLauncher watches (Recomp Achievements "native" x360; the launcher
    hosts the list and reads names/gamerscore from the disc, no manifest field, no SDK). 0xB0025 is
    XSessionWriteStats, not achievements. Not yet seen firing in a real mission (tools/test_achievements.cpp
    covers the file). userDataDirectory() moved to host/settings.cpp so settings.cpp needs no kernel.

## Android (2026-12-02, issue #13)
- docs/ANDROID_PORT.md has the plan and evidence. tools/setup_android_deps.sh <abi> and
  tools/build_android.sh <abi> (WSL: ANDROID_HOME=~/android-sdk, ANDROID_NDK_HOME=~/android-sdk/ndk/
  29.0.14206865, Java 17) build build/android-<abi>/TenchuZ-<abi>.apk; android/ is the Gradle project.
- Emulator (Windows SDK in ../_Tools/android-sdk, AVD tenchu_x86_64): renders nothing (no
  VK_EXT_robustness2 for DXVK); test headless through env.txt in the app's files folder. Start it
  from a background task: it stops when the starting shell ends. Keep it in landscape (the user asked):
  AVD hw.initialOrientation=landscape, `adb emu rotate` and `adb shell cmd window user-rotation lock 1`.
- Players build the APK's module on their PC: "Android module.cmd" / `TenchuZ --android-module` (boot.cpp
  buildAndroidModule -> make_module -AndroidAbi / TENCHU_ANDROID_ABI -> compile_module.py --android with
  the bundled Zig and tools/android_kit.tar.xz from tools/make_android_kit.py). PowerShell variables are
  case-insensitive: $p and $P are the same variable in test scripts.
- CI job android-apk builds TenchuZ-android-arm64.apk (tools/build_android.sh, checked by
  tools/check_android_apk.py). Signed and published only with the ANDROID_KEYSTORE_BASE64 /
  ANDROID_KEYSTORE_PASSWORD / ANDROID_KEY_ALIAS / ANDROID_KEY_PASSWORD secrets; otherwise artifact
  android-apk-debug. The release job never waits on its success. Test CI changes in a fresh
  ubuntu:24.04 podman container in WSL before pushing (it found missing host packages twice).
- Vulkan drivers (2026-12-06, #13/#17; docs/ANDROID_PORT.md "Vulkan drivers"): Qualcomm's own drivers
  fail DXVK 3.1 (Adreno 650/725: Vulkan 1.1; 740: no shaderInt64). The arm64 APK carries Turnip (Mesa
  26.3.1, built by setup_android_deps.sh, libc++ static) loaded by libadrenotools (+ liblinkernsbypass,
  hook .so files in the APK's lib folder); app/android_vulkan.cpp probes the system driver and picks
  Turnip on Adreno when it falls short (env.txt TENCHU_VULKAN_DRIVER=auto|system|turnip). The DXVK
  Android patch takes the driver's vkGetInstanceProcAddr (DXVK_ANDROID_VK_GET_INSTANCE_PROC_ADDR) and
  creates the surface through it, and fixes DXVK's Singleton (a failed DxvkInstance made the next
  CreateDXGIFactory/D3D11CreateDevice crash: the crash in every tester log). No usable GPU: rendererFailed
  in app/main.cpp shows the reason and quits (verified in the emulator, which lacks robustness2).
  Turnip itself is unverified: it needs an Adreno phone. Mesa needs meson >= 1.5 (CI: pip).
  TENCHU_RUNTIME_ONLY=1 tools/build_android.sh skips the game module. APKs carry assets/licenses/.

## Low-end GPUs (2026-12-04, issue #9)
- Ryzen 3 3250U + Vega 3 report: ~14 fps at msaa 1, scale 1. Here the Intel UHD (similar raw
  power) gives the same fps on all 12 or on 4 logical CPUs (28.5 / 28.3), and the RTX on 4 CPUs
  174: integrated graphics are GPU-bound, not CPU-bound.
- resolution_scale now goes down to 0.5 (0.75 = 540p, 0.5 = 360p; menu entries), upscaled at
  present. Intel UHD, mission 1, msaa 1, 4 CPUs: 1x 29.2, 0.75x 37.7 (+29%), 0.5x 46.5 (+59%).
  No tile seams; bloom and shadows intact (build/live/perf/ig_s0*).
- [graphics] character_shadows = false: receivers see g_bShadowEnable (pixel b0) cleared
  (readsShadowMap: fetch 8, format 23) and the shadow map's depth-only passes (560-pitch float
  depth surface) are skipped. Only +4-5% at msaa 1 (28.6 -> 30.0); shadows cost more with MSAA.
- Tried and dropped: removing the alpha-test discard from every pixel shader (upper bound for an
  early-Z variant) gained nothing on the Intel UHD.
- Shader compile workers run below normal priority (nice +5 on Linux) so first-sight compiles
  take less time from the frame and command processor threads on 4-thread CPUs.
- build/live/perf_m1.py stops only its own build's TenchuZ.exe (not the player's game).

## Back + Start combo gate (2026-12-04, issue #15)
- Nobody presses Back and Start in the same frame: the first one reached the game alone for a few
  frames. Back alone toggles the mission map, which muffles the sound, so closing the menu with the
  combo left the game "muffled" (the map was open under it). Reproduced with control-file
  `hold back` / `wait 150` / `hold start` in mission 1 and TENCHU_TRACE=inputstate ("buttons 0020").
- host/combo_gate.h (ComboGate, used by overlay::filterGamePad): a lone Back/Start is withheld for
  250 ms (150 still leaked one frame with a 150 ms stagger); released inside that window it is
  replayed to the game as a 100 ms tap, held longer it passes. While the menu owns input the gate
  resets, so the half of the combo still held after closing is never replayed. tools/test_combo_gate.cpp.

## Mods and texture packs (2026-12-04)
- docs/MODDING.md is the player/modder guide. mods/ sits next to TenchuZ.ini (host::modsDirectory()).
  No Tenchu Z modding scene or Xbox 360 texture-pack standard exists (searched); Darkness has none.
  The scheme follows Dolphin/PPSSPP: dump by content hash, replace by name.
- Texture packs (gpu/d3d11/texture_replace.*): TextureCache::view hashes the decoded linear image
  (untiled, byte-swapped, before 16-bit expansion; contentHash counts every byte + size) into
  tex_WxH_fFMT_HASH. dump() writes DDS once per key (legacy headers for DXT1/3/5, ATI1/2, RGBA8, R8;
  DX10 otherwise); load() takes any 2D DDS D3D11 can sample, larger sizes and mips allowed, and
  generates mips for BC replacements through withMips. volatileData entries (movies) are skipped.
  generation() bumps on Reload/toggle and the cache drops all uploads. Mission 1 from the title:
  723 textures (693 DXT5, 22 DXT1, 7 DXT3, 1 RGBA8), 90 MB; dumped images decode upright with natural
  colors (no fetch swizzle needed). Verified: 60 red-tinted 2x RGBA8 replacements of DXT textures
  (HUD ring, lanterns, trees) drew in place. tools/test_texture_replace.cpp (DDS round trips).
- File mods (kernel/imports_io.cpp fileMods): mods/files/<mod>/<disc path> replaces game:\ files,
  case-insensitive, mods in alphabetical order (later wins), indexed once at the first open, only
  existing files (directory listings unchanged). Verified: FRENCH/title.xpr as ENGLISH/TITLE.XPR shows
  "APPUYEZ SUR START" on the title. [mods] texture_packs / dump_textures / file_mods.
- Zip mods (2026-12-06, kernel/zip_mods.*, own inflate, tools/test_zip_mods.cpp): mods/files/<name>.zip as
  downloaded (ISO layout, top folder, with or without DATA/). gamePathFor = longest path suffix that is a game
  file (as is or under DATA/); only files differing from the game are extracted to mods/cache/<name>/ (stamp
  <name>.source = zip size + mtime; caches of deleted zips are removed). Kunoichi V3 zip: 655 game files, 159
  changed, 3.9 s once; same idle pose as the hand-installed folder. Mod_Test/ holds downloaded mods (ignored).
- Esc > Mods (2026-12-06, kernel/mod_manager.*, overlay drawMods): catalog of mods/files (folders + zips),
  each split into parts by (zip root folder, game group: groupOf = 2 folders under DATA); choices in
  mods/mods.ini ("part <root>|<group>"); activeFiles() is built once at the first game file open (imports_io
  fileMods), so changes need a restart (restartNeeded compares signatures). Add mod: GetOpenFileNameW on its own
  thread (Windows) / SDL_ShowOpenFileDialog (Linux/Android, content URIs copied through SDL_IOFromFile), copy +
  install on a worker. Zip caches are now <cache>/<root index>/<disc path> (stamp v2 lists roots). Control:
  `mods add <zip>`, `mods on|off <mod>[::<part key>]`, `menu 9` = Mods, `shotui <bmp>` captures with the menu.
  `mods pick` opens the file chooser. build/live/mods_menu.py runs such checks at the title (find_dialog.py
  detects/closes the chooser). Verified: add via control (159 files), part off -> 158 files after restart,
  restart notice, Windows chooser opens and cancels. Posted mouse clicks did not reach ImGui in tests.
  Linux (WSL, released v0.4.6 package, 2026-12-06): module built from the disc on first start, zip installed
  (159 files, 7 s), modded idle/run in the hideout; without zenity/portal SDL reports "File dialog driver
  unsupported" (the page now says to copy the zip into mods/files); with zenity installed the chooser opens
  (zenity --file-selection ... --file-filter=Zip mods). Checkbox labels never wrap in ImGui: wrappedCheckbox.
  build/linux/v046_run.sh runs a package in WSL with a control file (DATA= sets RECOMPLAUNCHER_DATA).

## Extras > Play as (2026-12-06)
- Esc > Extras (`menu 10`; Update is now 11, About 12), [extras] play_as = CHAR.bin id (control: `set extras
  play_as EV00`). kernel/play_as.cpp + kernel/xmesh.cpp (binary .X tree, byte-exact round trip; split; empty
  part), tools/test_xmesh.cpp (unit tests; `test_xmesh <CHAR.bin> <FC_M_00_00_00.X>` splits all 46 entries).
- CHAR.bin = 46 [XPR2 textures][binary .X] pairs: TA00-12 mission targets, EN00-16 enemies, EV00 Rikimaru
  (EV02 = Rikimaru again, inline materials + VertexDuplicationIndices), EV01 story character, AN00-06
  animals (offered: no), NC00-05 villagers. Offered = same skeleton as the player only (user, 2026-12-06):
  all humans share the MD_* bones/parents/frame matrices, but SkinWeights offset matrices differ for TA01
  (<=1.2 units) and TA09 (<=3.4, 2 extra skinned bones), and EN15 has another bone set: those 3 are left
  out (kOtherSkeleton in play_as.cpp). Measured by comparing frames + offset matrices with FC_M_00_00_00.X.
  Mission 1's target Rokube Echigoya = TA00 (TENCHU_TRACE=io shows the CHAR.bin entries a mission reads;
  set files M-xx.set: records of 0x3C bytes at the header's section 0x40, first u16 = character type). NPCs load through a separate path (records at 0x82A32xxx); the
  player is built by PlayerModelLoad (sub_8234B558) from resource types (table 0x82A17200 per slot/gender,
  generic loader sub_823AAC30(type, index), type table 0x8202B6E0 stride 8196) = files in MODEL/FRONT/PLAYER.
- Raw NPC meshes as player parts hang the loading screen forever (no crash, the loader task waits). Proven
  cause: a material reference naming no Material (after renaming materials, references must follow).
  Untested on its own: the NPC's own skeleton (55 frames, lacks the end frames under KAKATO_L/R; the one
  raw test was also cut short by a byte). Working form: the NPC Mesh moved into a copy of a player part file (its
  57-frame MD_* skeleton), materials named after their textures + ".tga". Not limits: vertex
  count (2520 loads), bones per piece, multiple materials, 2 MB XPR. A bone missing from the player skeleton
  would hang too: split() refuses it.
- Redirect (imports_io resolve, before file mods): fc/am/bu/bs/lg *.x -> head/arms/torso/hips/legs piece
  with the root frame renamed to the requested file; he/hd *.x -> one invisible triangle; fc *.xpr -> the
  character's whole XPR2 (textures resolve globally, so the other slots keep their own small XPRs). Cache:
  <user dir>/play_as/<id>/ (not mods/cache: the mod manager deletes unknown folders there).
- Verified (Windows): Rikimaru, TA00, TA06, EN06 in the hideout; Rikimaru in Mission 1 (idle, run, attack,
  jump, shadows). Linux build and Android NDK syntax check only. build/live/playas_mission.py = mission run.
- Issue #26 (2026-12-17): the game reads the player part files ONCE per session (the first hideout after a save
  loads; missions reuse them from the resource cache sub_823AAC30: 512 entries of 24 bytes at *0x833A2708, refcount
  +16, type +18, index +20), so a choice made in game never applied. playas::redirect now fixes the choice at the
  first player part read (g_loaded; asked even while off), restartNeeded() drives a Restart notice on F1 > Extras
  and Options > Recomp Settings' Restart Now row. A choice made at the title still applies without a restart.
  Offline texture decode (XPR2 DXT untile, for identifying characters): build/live/npcs/sheet.png.

## Motion files (2026-12-06, investigation for alternative assassination sets)
- DATA/MOTION/*.m: 'mOT ', u16 motions, u16 bones; per motion f32 length (ticks, 160 per frame) + u32
  frames; per bone u16 rotKeys, u16 posKeys, rot keys (f32 t + quat xyzw), pos keys (f32 t + xyz); big
  endian, no index (walk it). player.m = 441 motions; every human set (common.m 164, RK.m 129, NK, KN, ...)
  uses the same 28 bones as the player, animals (AC/AD/AH/AN/ab) not. PLAYER.squ: u32 offset table (one
  per motion, 0 = none) to per-motion event data.
- The kunoichi V3 mod keeps player.m's layout byte-for-byte (same key counts) and rewrites key values of 29
  motions (7, 30, 31, 33, 42, 43, 85, 86, 94, 113, 142, 169, 196, 204, 206, 207, 216-219, 228-231, 234,
  318, 320, 321, 346; 23 of 28 bones each) + 17 bytes of PLAYER.squ events. No disc motion matches them
  (not copies): new animation work by the mod author. Which motions are stealth kills is not known yet:
  equal lengths with common.m (victim side) are ambiguous; needs a runtime trace of the motion index.
- The mod can't name the kills (checked 2026-12-07): its instructions.txt only says where to copy files, and
  all 17 changed PLAYER.squ bytes sit in motions 228-231 (four 39-frame motions), moving event frames
  13/11/8 to 7 and 16/21/24 to 27, the pattern of footstep cues in a retimed walk cycle, not kills.
  PLAYER.squ table has 444 entries, 321 with events; an event block is a 32-byte header (bit masks, often
  ffffffff ffffdfff) then records starting u16 frame, u16 type, ... ending in ffffffff; record length
  varies by type (not decoded). Kill motions should carry a rare hit/blood event type once decoded.

## AMD floors and shader float rules (2026-12-05, issue #3)
- Training-stage floors glow white/orange on AMD Radeon under Windows only (RX 580, RX 5900 XT, a Ryzen
  APU); the same hardware is right through DXVK (Steam Deck), NVIDIA and Intel are right. Reach it: new
  profile (RECOMPLAUNCHER_DATA=<empty dir>) > New Game > Start/A through the character screens > save >
  game settings Start/A; later starts: Continue > Mode Select > Ninja Training.
- Cause (from Xenia and the Llamapixels Tenchu Z port, which hit a mission-1 floor bug on Vulkan): the
  0 * x = 0 multiply rule tested == 0, but Xenos flushes denormals and AMD's Windows driver keeps them, so a
  denormal times a huge value stayed huge. XMul now treats |x| < FLT_MIN as zero (Xenia's min-of-magnitudes
  test). Also: translated shaders compile with D3DCOMPILE_IEEE_STRICTNESS (no driver fast math, as Xenia and
  Darkness), and isinf/isfinite are bit tests (XIsInf/XIsFinite; FXC may drop isnan/isinf, Dolphin #10090).
- Not reproducible here: simulating fast-math folding (plain a*b, no isinf guard) on NVIDIA left the floor
  correct, and NVIDIA flushes denormals. Verified only: no visible change on NVIDIA (training stage, mission 1
  pixel diff = animation/HUD only), no measurable fps change (run-to-run noise 150-195 fps), vkd3d compiles
  the new prelude, regressions and both builds pass. Needs confirmation on an AMD GPU.
- Depth of field is off by default since v0.4.3 (sharpest picture). [game] settings_revision: an existing
  TenchuZ.ini without it (or < 2) gets depth_of_field = false once, and instance() saves at once (outside the
  static initializer) so later hand or launcher edits stick. Bump the revision for future default changes.

## lava_Floor_Log (2026-12-07, issue #3 data from AMD players)
- gpu/d3d11/lava_floor_log.*: the training stage (imports_io resolve sees game:\DATA\SET\TUTORIAL.set; any
  other data/set/*.set ends it) gets frames captured 10, 25 and 45 s after loading (at most 9 per session).
  After every draw of a captured frame an 8x8 grid of the first color target is copied (MSAA resolved into
  resolveScratch first) into per-format staging rows, read at the swap. lava_Floor_Log.txt next to
  TenchuZ.exe (settingsFilePath's folder): GPU, UMD driver version, d3dcompiler/d3d11 versions, settings,
  then per draw shaders/target/changed/peak/mean, HOT = non-finite, >4 on float targets, negative, or
  luma <0.35 -> >0.9; the first 24 HOT draws dump pixel constants c0-c255 (raw bits), bools, texture
  fetch constants and bound views. Data only (the user: no screenshots). Captures cost ~one hitch each.
- Every captured color target in the training stage is RGBA8 (80 depth-only shadow draws are "not read"),
  so the glow should show as dark->white. RTX 3070 run: 0 HOT. Faking it with
  TENCHU_PS_OVERRIDE=85EE37AF86486514=float4(8,8,8,1) flags 13 HOT draws with details. Shader bytecode is
  the same on every PC (FXC on the CPU, same d3dcompiler_47): an AMD-only difference is the driver's
  DXBC compile or the hardware; translated HLSL for a hash can be rebuilt here.
- Cause found (2026-12-10, a player's RX 6600 lava_Floor_Log): only ps E8B2CB66BE163B18 (lit floors/walls:
  diffuse + specular power c5.x + shadow taps + a reflection cube on fetch constant 6, DXT5 128-256 cube) turned
  black scene pixels near-white. The texture cache uploads 2D only, and bindTextures put the 1x1 white 2D
  fallback into the shader's TextureCube slot: undefined in D3D11; NVIDIA and DXVK read 0, AMD's Windows driver
  read white, added as the reflection. Fallbacks now follow the declared type (black 1D/3D/cube,
  fallbackView), and non-2D slots never get resolves or cache views. NVIDIA mission 1 frame unchanged
  (differences = animation only); mission 1 has 18 such cube slots per frame too.
- Cube maps (2026-12-10): TextureCache::view uploads fetch dimension 3 as a Texture2D with ArraySize 6 +
  TEXTURECUBE: six faces in D3D order (+X -X +Y -Y +Z -Z), each tiled like a 2D texture, face stride = face
  size rounded up to 4 KiB (Xenia's slice alignment); base level only, no texture-pack dump. bindTextures puts
  them only into TextureCube slots (a cube fetch into a 2D slot keeps the fallback). Training stage: two 128x128
  DXT5 cubes (room interiors, checked by dumping the faces); the floors gain their reflection sheen (mean pixel
  difference 8/255, floors only). TENCHU_TRACE=nocube restores the black fallback for A/B shots;
  build/live/training.txt is a Ninja Training route (Continue > Mode Select > Ninja Training).
- TENCHU_TRACE=warp: Microsoft's WARP software device (Windows). Too slow for timed navigation scripts
  (the training route landed in Character Settings).

## Hide HUD (2026-12-07, issue #18)
- F9 / Esc > Display / control `hud hide|show`: host::overlay::hudHidden(); the backend skips every draw after
  the scene composite (ps 7582CB38B8D839B4) in that frame (sceneComposited, reset at the swap; resolves still
  run). In the training stage those are 17 sprite draws, ps C148D5EC3D3F6D33 (ring, items, caption box).
  The game's pause menu and mission map are drawn the same way, so filterGamePad shows the HUD again on
  Start/Back. Not saved. A 2 s note says so (not in `shot` captures, taken before the overlay).
- The game's task list in gameplay (list 82B5A65C 28): TaskHeader, SceneBegin, PAUSE, PROCESS, TITLE,
  CharaMake, Kunai, DecideEff, PartCtrl, SceneEnd: no separate HUD task. Ghidra (GhidraMCP) has no Tenchu
  program loaded; build/image.bin has no HUD-named strings.

## Android launcher (2026-12-07, issue #13)
- LauncherActivity is the app's entry (Home/Graphics/Controls/Drivers/More, programmatic views, no XML);
  TenchuActivity is not exported. Choices -> env vars in TenchuActivity.onCreate (Launch.applyEnvironment):
  TENCHU_DISC (path or /proc/self/fd/N of a picked .iso), TENCHU_MODULE (files/module/tenchu_game.so),
  TENCHU_VULKAN_DRIVER, TENCHU_TURNIP_LIBRARY (imported driver, files/drivers/<name>/, Drivers.java).
  env.txt is read later in main.cpp and overrides them. Graphics edits TenchuZ.ini in place (IniFile.java).
  docs/ANDROID_PORT.md "Launcher screen". Emulator: tabs at y=2325 (x 115/327/539/751/963 portrait);
  `uiautomator dump` + MSYS_NO_PATHCONV=1 finds button bounds.
- Emulator rendering (2026-12-07): the x86_64 APK carries lavapipe behind app/android_soft_present.cpp
  (own android surface + swapchain, CPU copy into the ANativeWindow). gfxstream lacks
  load_store_op_none/maintenance5/6/robustness2. Build with TENCHU_ANDROID_LAVAPIPE=1
  tools/setup_android_deps.sh x86_64. Verified: title, menus, hideout in the emulator (-gpu host), about
  3 minutes for the first load. Drive the game with env.txt TENCHU_CONTROL=<files>/control.txt plus
  `adb shell "echo 'press a' >> .../control.txt"`; adb keyevents do not reach the game. `am start` of
  TenchuActivity fails (not exported): start through the launcher (tap Play at 540,520 portrait).

## Ultrawide (2026-12-07)
- [display] aspect_ratio = 16:9 | 21:9 | 32:9 | auto (primary monitor: GetSystemMetrics / SDL desktop mode) | W:H;
  host/aspect.cpp fixes pictureAspect() and wideFactor() (= aspect / 16:9) at the first call: next start.
- Game side: the camera aspect is one global. sub_822A6AE8 stores 16:9 (0x8200B73C) into 0x829BF1B4;
  getter sub_822A6C30 (only caller: thunk sub_8239ED70 <- camera setup sub_823E0F90) -> 0x8340BD48, read by
  sub_823E1210/sub_823E15B0 into the projection builder sub_823E1128(f1 fov, f2 aspect, f3 near, f4 far).
  TZ_OVERRIDE(822A6C30) multiplies by wideFactor: Hor+ (fov 48 deg vertical stays; postfx camera shows
  aspect 2.333 / 3.556). The game's view culling follows (no pop-in at the edges seen in mission 1).
- Host side (anamorphic): the guest still renders 1280x720; xenos_backend scales X by renderScale *
  wideFactor (scaledX/scaledY) for render targets, resolves, viewports, scissors and clears, so host pixels
  are square at the wide aspect. 2D is squeezed back to a centered 16:9 (squeezeX: frame-wide targets
  (guest width >= 1280) after this frame's scene composite, or in frames without one judged by the previous
  frame: title, menus, loading, movies, briefing). VTE x scale / wideFactor, offset around guest x 640, before
  the window offset. Present letterboxes to pictureAspect(). Stable bloom boxes boxWidth = scale * wide.
- Verified (Windows, RTX, 1280x549 / 1280x360 windows): title, loading screen and briefing pillarboxed, hideout
  and mission 1 wide with the HUD in the 16:9 middle, pause menu; Restart Mission cuts without a fade.
  Untested: a full-screen fade or flash drawn after the composite would cover only the middle 16:9 (none
  found yet); in-engine cutscenes show more at the sides. build/live/aspect_shots.py <label> aspect_ratio=21:9
  window_height=549 takes title/menu/hideout/mission shots. Linux compile only; Android launcher has
  "Picture shape" (16:9 / Fit screen / 21:9), not built here.


## Android: tester reports and ngbrecomp (2026-12-08, #13)
- Reference: ../_Tools/ngbrecomp_ref/src (gamboozino/ngbrecomp, Ninja Gaiden Black, GPL-3, own Vulkan renderer,
  no DXVK; Pixel 9a Mali 60 fps, Pixel 4a Adreno with Turnip). docs/TECHNICAL.md "Android" is the summary.
- Black screen with sound (Adreno 740, imported Turnip v30): the log showed VK_SUBOPTIMAL_KHR on every present
  and DXVK recreating the swapchain every frame. A phone held sideways reports its surface turned
  (currentTransform ROTATE_90, extents in the display's own orientation); ngbrecomp's present_sdl.c keeps the
  swapchain unrotated at the window's size and lets the system turn it, ignoring SUBOPTIMAL then. The DXVK
  patch now does the same (Presenter m_systemTurns / ignoreSystemTurn, logged "the system turns the
  pictures"). Needs a phone to verify: the emulator's lavapipe wrapper reports no transform.
  Review fix: the surface's extents are already in the window's orientation (the log's 2772x1240 on a
  portrait phone), so they are not swapped; a turned swapchain takes the app's size (ResizeBuffers) when
  the surface limits allow, and the patch backports upstream's D3D11SwapChain::ChangeProperties fix
  (3.1.1 passed the previous size, so with SUBOPTIMAL ignored a resize left the swapchain a size behind).
  The log's final "Failed to create Vulkan surface" lines are the app in the background: SDL clears
  SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER on surfaceDestroyed and sets it again on return.
- Retest of the 231b18f Actions build (rdblac, Adreno 740, 2026-12-08, bundled Turnip 26.3.1 and imported v30):
  folder picking works on the phone; the loop is gone ("the system turns the pictures (transform 2),
  2772x1240", so ROTATE_90 is confirmed); 1,200+ frames presented without an error, yet the screen stays black.
  The SURFACE_LOST + "Failed to create Vulkan surface" lines after that are the app leaving the foreground.
  adrenotools opens a private copy of /system/lib64/libvulkan.so hooked to Turnip, so presentation is Android's
  own WSI over Turnip's VK_ANDROID_native_buffer (gralloc). Open question: does DXVK on Turnip draw a black
  picture, or do good pictures not reach the display? TENCHU_SCREENSHOTS=<dir>,<N> (env.txt) saves back
  buffers as BMP and would tell, but testers cannot easily write env.txt under Android/data.
- Launcher "Save test pictures" (More page, pref test_pictures): Launch.applyEnvironment clears
  user/test_pictures and sets TENCHU_SCREENSHOTS=<that>,600,latest (",latest" = one latest.bmp, written
  as latest.tmp then renamed). "Share TenchuZ.log" then converts it to a PNG in Pictures/TenchuZ
  (MediaStore, no permission on API 30+), shares it as EXTRA_STREAM and puts "N% black, average
  brightness N/255" above the log. Verified in the emulator (lavapipe): title-screen picture, overwrite,
  share sheet, summary line. Not yet run on a phone.
- Adreno 6xx + bundled Turnip (2026-12-09, android-dev): DXVK 3.1 required storageBuffer8BitAccess (and 16-bit),
  which Turnip has only on Adreno 7xx (8-bit) / 6xx gen3+ (16-bit). Only D3D9 software vertex processing reads
  such storage (doitsujin/dxvk#6102: D3D8-11 captures ran on A6XX without; upstream declined, Mesa carries a
  patch), so dxvk-android.patch makes both optional; the probe needs shaderInt8 only (Turnip: always true).
  Turnip has no storagePushConstant16/8, so DXVK lowers 16-bit push data (sampler indices) to dword loads +
  bit extract. Emulator check: env.txt TENCHU_TEST_ADRENO6XX=1 hides 8/16-bit storage and push constants in
  the copy-present wrapper (android_soft_present.cpp); DXVK_SHADER_DUMP_PATH (folder chmod 2777, else adb
  cannot read the app's files) + spirv-dis/spirv-val in WSL: 76 shaders title->hideout, all valid Vulkan 1.3,
  no 8/16-bit storage capabilities, the lowered path taken, hideout picture unchanged. Needs an Adreno 6xx phone.
- Disc folder outside Android/data was always refused: Launch.pathOf called
  DocumentsContract.isDocumentUri(null, treeUri), which needs a Context and threw. Now decided from the path
  segments (tree/<id> vs tree/<id>/document/<id>); "home:" maps to Documents.
- Touch controls (2026-12-09, android-dev): TouchControls.java (a View added to SDLActivity.mLayout by
  TenchuActivity) draws an Xbox pad: floating left stick, right-half drag = right stick, A/B/X/Y, d-pad,
  LT/LB/RB/RT, LS/RS, Back, Start, Menu (Back + Start). nativeState -> app/android_touch.cpp ->
  host/touch_pad.cpp; gamepad.cpp merges it into gamepadState/gamepadRawState for user 0 (game, combo gate and
  F1 menu all see it). A new press stays reported for 3 reads and 60 ms (adb taps were shorter than a frame).
  [input] touch_controls (auto/on/off) and touch_opacity (20-100) in TenchuZ.ini, shared by the launcher's
  Controls page, Options > Recomp Settings > Controls and F1 > Controls (Android-only rows, #ifdef __ANDROID__);
  in-game changes reach the pad at once (touch_pad applyTouchSettings -> android_touch.cpp JNI ->
  TouchControls.configure on the UI thread). The old prefs are only a fallback. Auto hides on controller
  key/motion events and comes back on the next touch (that touch only shows the pad).
  The emulator loads files/tenchu_game.so in the app's external folder (copied inside at start): replace that
  one when testing a new module (an x86_64 module: make_module.ps1 -AndroidAbi x86_64 with TENCHU_ZIG). Emulator: Start at 1420,80, B at 2265,755,
  stick 280,800 (landscape 2400x1080).
- ngbrecomp extras worth copying later: performance hints (APerformanceHint, API 33+) keep CPU clocks up
  (50 ms -> 16 ms frames on a Pixel 9a); a Turnip start marker file that falls back to the phone's driver
  after a crash; an .iso picked once is installed into the app's folder.
- App icon: android/app/src/main/res (adaptive, mipmap-anydpi/ic_launcher.xml), drawn by
  tools/make_android_icon.py (original brush Z; the issue's suggestion was the game's own logo art).

## Options > Recomp Settings (2026-12-09, branch experimental/native-recomp-options)
- The game's own Options menu ("Game Settings", main menu > Options; the hideout, mission and Mode Select
  menus have no Options, so in game the F1/Esc menu stays the way in) gets a fifth left entry. Code:
  kernel/native_options.cpp (overrides of the Option task), host/recomp_options.* (categories and rows as a
  thin adapter over host::Settings: current/set/applied per row, choose() saves TenchuZ.ini), host/native_text.*
  (stb_truetype words -> DXT5 2048x2048 atlas -> Xenos-tiled XPR2). tools/test_native_text.cpp.
- Option task (desc 0x821DCE30): update sub_82401038, draw sub_82400888 (also called by the page handler
  sub_82402030). Object: +84 25 fixed 52-byte sprite records (#17 brush, #18 selected shadow, #19.. left
  labels, #23 help, #15/16 "Back: Restore all defaults"), +1384 dynamic records (count +4348), +3828 (shown
  while +4360), +4280 kunai, +4308 context, +4312 state (0 init, 1 left list, 10/11 restore prompt, 20-23
  exit; jump table 0x824010AC), +4316 texture set (option.xpr), +4320 left index, +4324 left count.
  Sprite record: x,y,w,h (1280x720), u,v,uw,vh, +32 texture index, +36 ARGB, +40 depth (sorted), +44 blend
  0x00010003, +48 visible; sub_823FB6C0(obj, set, rec) copies it into the queue at once (one scratch record
  can be reused). Kunai: +204/+208 base x/y, +212 step, +232 vertical; sub_823FB8F8(kunai, idx, force).
- Texture sets: sub_823B6608(xpr2, size, name) registers an XPR2 under a name (copies the data),
  sub_823B5D80(name, 0) finds one (-1). Our words are set "RECOMPOPT". option.xpr textures: 3 opt_01
  (brush, check mark), 4 opt_02 (On/Off words), 6 opt_04 (left labels).
- Input table 0x82B57470 + pad*192: +12 held, +16 pressed, +20 released, +24 repeat (sub_8228CDF8(pad, kind)).
  To swallow a press, clear +16/+20/+24 only: clearing held (+12) made the next poll see a new press.
- Sounds sub_8228AC90(id, 0): 138 move, 2230 change value, 220 OK, 2228 back, 134 restore prompt.
- The left list is respaced (205 + 50*i, kunai base y moved by the same amount) so five entries fit the
  board; the game's resting label ys are captured once per task and every move is restored after the draw.
- Verified (Windows, controller via control file and keyboard via posted keys): entry, categories, every
  page, a toggle (Show FPS Counter: counter at once, show_fps saved, read back after restart), a list
  (Frame Rate Limit 120: counter 120, ini 120), Reset to Defaults with an A-again confirmation (cancel keeps
  the ini; confirm resets only the menu's rows, window keys untouched), Back chain, F1 menu still works.
  Linux full runtime build and Android NDK syntax check of the new files. Not verified: Linux/Android
  in-game (font paths: DejaVu/Noto/Roboto), languages other than English for our words.
- Lettering (2026-12-10): our words are built from the game's own name-entry alphabet, the lettering of the
  Options menu's words: DATA/TEXTURE/<lang>/pausemenu_lobby.xpr texture "save3" (512x256 DXT5, 32-pixel
  columns; rows A-P / Q-Z%() / a-p / q-z / 0-9:,-), '.' from chrmake.xpr "chm_04" (Atlas::loadGameLetters,
  read through mods::gameAccess). Missing characters (& / ' ? + ...) come from the system font scaled to the
  same capitals; no system font and no disc letters = no entry. Capitals: left entry 35 units, rows 24, help 22
  (measured against the game's own Control Settings page). Only the rectangles' grid is in the code, no game
  data. The game's help lines use a different, rounder face with no alphabet sheet.
  build/live/options_font.txt + optfont_run.py (forces a window) shoot the game's page and ours.
- Categories follow the F1 tabs: Display, Graphics, Color & Lighting, Audio, Controls, Multiplayer,
  Missions, Cheats, Mods, Extras, Game. Text fields, the address list, button remapping and the updater
  stay F1-only (the help says so). Mod rows are listed when Options first opens (their words go into the
  atlas then): mods added later need a restart to show. A "Restart Now" row appears while a restart row,
  the frame rate to/from 30 or mods differ from the start (restartPending against a settings snapshot);
  A twice -> saveSettings + update::restart(). Verified: Use Mods On -> Restart Now -> confirm -> new
  process at the title; Play As prepares the character; Unlock All Missions on a save copy.
- Coverage check: tools/check_options_menu.py (in test_regressions.ps1) maps every key of the default
  TenchuZ.ini to its Settings member (settings.cpp apply()) and fails unless recomp_options.cpp uses it or
  F1_ONLY lists it with a reason. A new setting means a new row (or an F1_ONLY entry) in the same change.

## Android stabilization (2026-12-09, branch android-dev)
- docs/ANDROID_STABILIZATION.md (platform split, report triage, top 3 blockers, branch/release rules),
  docs/ANDROID_COMPATIBILITY.md (tester procedure + results matrix: only real runs), issue template
  .github/ISSUE_TEMPLATE/android.yml, labels "platform: android", "android: <area>", "needs device test".
  android-dev is built by CI on push (its android-apk artifact = tester build); merge main in often.
- Copy presentation: TENCHU_PRESENT=copy (launcher Drivers > Presentation, pref copy_present) wraps any
  driver's vkGetInstanceProcAddr with app/android_soft_present.cpp (wrapWithCopyPresent): optimal images,
  present = cmd copy to a host-cached buffer + fence wait + ANativeWindow_lock copy (RGBX). lavapipe
  always goes through it. Lost window (getWidth <= 0) -> SURFACE_LOST from caps/create/acquire/present,
  or DXVK rebuilds a 1x1 swapchain on the dead window forever (seen in the emulator). Verified only in the
  emulator; the phone test is the point of it (#13/#20 black screen on Adreno 7xx + Turnip).

## 5.1 sound (2026-12-12)
- The title always mixes 5.1 (6 channels FL FR FC LFE BL BR) and the runtime always passed all six on; nothing
  asks the console for its speaker setup. Measured with TENCHU_AUDIO_DUMP in mission 1 (101 s): FC has its own
  content (RMS to 0.048), the rears are positioned (camera turned: BR 0.038 against FR 0.020), LFE is exactly 0.
- [audio] speakers = auto | stereo | 5.1 (F1 > Audio, Options > Recomp Settings > Audio) applies at once: the audio
  thread closes and reopens the device (applySpeakers). auto = the device's layout; 5.1 = a 6-channel XAudio2
  mastering voice whatever the device says (Windows folds it down or virtualizes it); refused = device layout.
  Linux: auto and 5.1 both send six channels (the sound server folds them), stereo is folded here.
- XAudio2 matrices (TENCHU_TRACE=audioq logs them): 5.1 and a 7.1 device get each channel 1:1 (7.1 side speakers
  silent); stereo = front + 0.708 center + 0.708 rear, LFE dropped. Linux's and Android's own fold is the same.
- Android (#22): SDL's AAudio opens the stream with the channels asked for and phones then play only part of six
  (narrator = center and positioned effects = rear were gone; the game's own Sound Output = Stereo hid it).
  auto now folds to stereo there; only speakers = 5.1 sends six.
- Verified by logs and menus only (Windows on a 7.1 device, WSL PulseAudio): not heard on 5.1 speakers.

## Issues round (2026-12-12)
- Touch layout (#13, #21): TouchLayout.java (launcher pref touch_layout: per button centre fraction, scale 0.6-2,
  hold, hidden; not in TenchuZ.ini), TouchLayoutActivity (launcher Controls > Edit touch layout; TouchControls in its
  editing mode), tap-to-hold = TouchControls.latched (cleared when the pad hides). Verified in the emulator: move,
  resize, hide, RB held until the second tap (TENCHU_TRACE=inputstate line counts; it logs only while pressed).
- Adreno 7xx black screen (#17/#20/#23): testers saw it with "Copy frames" on too, and Adreno 650 plays with the same
  Turnip v27, so Turnip probably draws black on a7xx rather than presentation failing. Launcher Drivers > Turnip
  compatibility mode (pref turnip_safe) sets TU_DEBUG=sysmem,nolrz,noubwc,nocb,noconcurrentresolves,
  noconcurrentunresolves; logged "[vulkan] Turnip compatibility mode". Untested on a phone; still needed from a
  tester: "Save test pictures" (N% black).
- #24 asks for a built-in tenchu_game.so: it is the game's own code translated, never shipped.
- #25 (white training floor) = #3's picture; fixed in v0.5.1 on paper, version of that report unknown.

## Adreno 7xx black screen: 128 MB buffer limit (2026-12-14, #13/#17/#20/#23/#24)
- Tester pictures (Adreno 725 and 740, v0.5.2) were 100% black with Turnip compatibility mode and Copy frames on:
  the frame itself is drawn black, with no errors logged. Not presentation, not the TU_DEBUG switches.
- Likely cause: the guest memory mirror was one 512 MB raw buffer (vertex data, VS t1), but Turnip's
  maxStorageBufferRange is 128 MB ("also a hw limit on later gens", tu_common.h). a650 also gets a 32-bit descriptor
  (2^27 elements, just fits), a7xx only a 16-bit one (has_isam_v; 2^28), so its reads return 0. Never bind more than
  128 MB through one view on Android.
- Fix: mirrorWindowed (Android; TENCHU_MIRROR_WINDOWS=1|0 elsewhere): two 256 MB buffers, 128 MB views 64 MB apart,
  one window per draw (MirrorSpan); what does not fit goes through the ring. Shaders unchanged. Windows' D3D11
  refuses (E_INVALIDARG) partial raw views of a 512 MB buffer, hence the split.
- TENCHU_TRACE=deadmirror makes mirror reads return 0: title and menus 100% black, missions only the fog color, as
  the testers describe. Window mode on Windows matches the normal picture (animation only differs, same fps); the
  emulator draws title, menus and hideout with it. CONFIRMED on phones with v0.5.3-beta.1 (2026-12-14): Adreno 725 (two
  testers) and 740 (#20, #23). One reports slowdown on some open maps: not looked into yet.
- v0.5.3 removed Turnip compatibility mode (pref turnip_safe, TU_DEBUG switches): it never helped and cost speed; an
  old saved "on" is ignored. Launcher Controls > Fixed left stick (pref fixed_stick, not in TenchuZ.ini): the stick
  stays at its rest place, takes touches within 1.6 radii and tilts at once. Emulator-checked with inputstate.
- Testers need a tagged beta (vX.Y.Z-beta.N): CI "dev" APKs have versionCode 1 and cannot install over a release.
- TENCHU_TRACE=d3ddebug needs Windows' Graphics Tools; without them it shows the "no graphics driver" box.

## Speed line (2026-12-15, #20 slow larger maps)
- gpu/d3d11/perf_log.*: every 10 s "[perf] fps (limit), slowest frame, GPU ms a frame (D3D11 timestamp queries from
  the frame's first draw to Present), draws a frame, CPU %: the five busiest threads (/proc/self/task, Linux and
  Android)". Always on under Android, TENCHU_TRACE=perf elsewhere. A tester's log then shows whether the CPU (one thread
  near 100%) or the GPU (GPU ms near the frame time) is the limit; their v0.5.3-beta.1 log could not tell.
- Windows RTX 3070, mission 1 unlimited: ~1040 draws, GPU 2.0 ms against ~5.8 ms frames (CPU-bound); no measurable cost.
- The #20 tester's log: imported Turnip v27, msaa 2, scale 1, an older tenchu_game.so (4 overrides unused); training
  stage 59-60 fps (lava log frame numbers); only one mirror window miss in 4,200 frames.

## Button prompts (2026-12-15)
- [input] button_prompts = auto | xbox | playstation | nintendo (Options > Recomp Settings > Controls, F1 > Controls).
  auto follows the pad last used (gamepad.cpp lastControllerFamily: SDL_GetGamepadType of the pad whose button or
  stick moved; PS3/4/5 = PlayStation, Switch Pro/Joy-Cons = Nintendo, anything else Xbox; Xbox until a pad is used).
- gpu/d3d11/button_prompts.*: the game draws its Xbox buttons from textures: an icon sheet (512x512 DXT5, A B Y X /
  RS LS RT LT / Start Back d-pad guide LB RB; English 524cb490..., Japanese d9bb3025...) and icons baked into its
  tutorial text pictures (f6c60615...). With another style, every non-cube DXT3/5 upload is decoded and searched:
  opaque blobs on a transparent background, compared (24x24 RGBA features) with templates learned from the first
  icon sheet seen (recognized by its green/red/yellow/blue row), face buttons also by hue, Start/Back by the arrow's
  direction. Results are cached per content hash; found icons are redrawn from vector shapes (no game art stored):
  face buttons grey with PlayStation symbols, or Nintendo letters by position (south B, east A, west Y, north X);
  shoulder/trigger/Start/Back labels repainted (L1/R1/L2/R2/options/share, L/R/ZL/ZR/+/-). The texture is then
  uploaded as RGBA8. Style changes and the first sight of the sheet bump generation(): the cache rebuilds uploads.
- Xbox style costs nothing (no decode). TENCHU_TRACE=prompts logs every icon found. Checked: all 120 DXT textures of
  title -> Ninja Training (no false hits), Mode Select hint and training tutorial in game, live switch with control
  `set input button_prompts <style>`. build/live/prompts/harness (local) redraws dumped DDS files offline.
  Sticks, d-pad and guide icons are left as they are. Other languages' tutorial pictures and the mission HUD were not
  checked.

## Display gamma ramp (2026-12-18, issue #27 dim areas)
- The title loads the Xenos display LUT through the ring: DC_LUT_RW_INDEX 0x1922 then DC_LUT_30_COLOR 0x1925 (256
  words, 10 bits per channel, red bits 20-29), framed by 0x1921/0x1927 writes. Tenchu Z's ramp is 0.097 + 0.903 x
  (black 99/1023, linear above), equal channels; one of four loads at start is the identity. The console applies it
  at scan-out, so shadows and night skies were darker on PC than on a TV (#27). Darkness does the same at present
  (hooks its D3D gamma emitters).
- null_gpu.cpp writeDisplayRamp captures it (both registers are excluded from the bulk register runs);
  gpu/display_ramp.h hands it to the renderer, which uploads a 256x1 R16G16B16A16 texture when the generation
  changes and applies it last in the present blit (kBlitShader Display(): psScaled/psMasked/psGraded), so HDR,
  grading and screenshots see it. [display] console_gamma, OFF by default since 2026-12-28 (user: black looked grey; v0.6.0 had it on, instance() turns it off once, marker console_gamma_revision = 1) (F1 > Display, Options > Recomp Settings >
  Display); false gives the old picture (mission 1 mean 39.2 -> 60.1 with it, darkest 1% 11 -> 34).
  TENCHU_TRACE=dclut logs every display register write.

## Light sources (2026-12-17, after #27)
- [color] light_sources (percent, 0-300, default 100 = the original picture; Esc > Color & Lighting, Options > Recomp
  Settings > Color & Lighting): the glow of lanterns, candles and lamps on walls and floors. Asked for by the user; the
  default must stay the original look.
- Every lit effect (K2XMesh, K2XSkinMesh, Tree, Cloth, Shoji) samples its light map g_LightMapSamp as fetch constant 7;
  only hdr.FXO's scene composite uses 7 otherwise (bloom; the backend passes it gain 0). Mapped by finding dumped shader
  microcode (TENCHU_DUMP_SHADERS writes *.bin) right after the raw constant tables in DATA/*.FXO (big endian,
  {name, regset, index, count} entries; FNV-1a over the words is the runtime's shader hash).
- The maps are grey DXT: main light (moon/sun) and its shadows, plus lantern pools above. Mission 1: floor ~0.23,
  moonlit ~0.4, pools to ~0.9. The translator adds texel.rgb += g_lighting.x * max(texel.rgb - g_lighting.y, 0) to
  fetch-7 samples (b1 SharedConstants.lighting: gain - 1, threshold). TextureCache measures each DXT texture's 95th
  percentile on the blocks' color endpoints (lastLightThreshold): threshold = max(0.42, p95); p95 > 0.58 = sunlit map,
  left alone. At 100 the added term is 0: Mission 1's lantern area is pixel-identical to before.
- Daytime: the hideout follows the PC clock, and by day the sun shares the maps; smaller sunlit maps still respond at
  extreme values (300%: sunlit walls white). No day/night signal found: the pixel constants c0 g_vAmbient / c2
  g_vDirLightColor read 0.70 grey both in the daytime hideout and in Mission 1 at night. Left as is (user: the default
  must look as always; other values are the player's choice).
- TENCHU_CLOCK_SHIFT=<hours> (developer switch, kernel guestSystemTime): the guest's clock shifted, e.g. -10 at 22:00
  shows the hideout by day. build/live/lights/run.py (local) shoots title/menu/hideout/mission 1 with ini overrides.

## Stick dead zone and sensitivity (2026-12-21, issue #30)
- [input] left_stick_deadzone / right_stick_deadzone (percent 0-50, default 0 = the game's own only) and
  left_stick_sensitivity / right_stick_sensitivity (percent 50-200, default 100); F1 > Controls (sliders under Button
  prompts) and Options > Recomp Settings > Controls. host/stick_shape.h shapeStick: radial dead zone with the rest
  stretched to full range, then times sensitivity, capped on the unit circle; the defaults return every value
  unchanged (tools/test_stick_shape.cpp, in test_regressions.ps1).
- Applied in gamepadState after the touch merge (SDL pads and Android touch sticks), not to gamepadRawState (F1 menu)
  and not to the control file or keyboard/mouse. Control-file runs therefore cannot test it in game: verified by the
  unit test, the menu rows (values read from TenchuZ.ini) and builds only; no physical pad test.

## Esc menu in Recomp Hub's look (2026-12-26)
- The Esc/F1 menu (host/overlay.cpp drawMenu) is laid out like Recomp Hub's pages with Tenchu Z's theme from
  recomp-hub.toml (primary #25394F, accent #D5B277, square corners, bar selection): the paused game under a navy
  scrim, the disc's logo top left, a column with a gold Resume button, the sections (bar + fading fill on the
  chosen one, drawn in a draw-list channel under the words) and Open Launcher / Quit, the page in a bordered card
  with heading + muted line (kSectionHints), and a prompt bar with key caps and the version. Colors live in
  host/menu_look.h (Recomp Hub's palette() output for that theme); kGold = accent, kCrimson = its danger red.
- host/menu_look.cpp: the first opening starts a worker that reads <user>/launcher/logo.png (SDL_LoadPNG) and
  menu.ttf, the files "TenchuZ --launcher-art" makes; when missing it makes them itself from the mounted disc
  (launcher_art::write through mods::gameAccess, waiting up to a minute for the mount) and writes "ready". applyLook
  (render thread) then rebuilds the ImGui font atlas from menu.ttf with the system font merged in for missing
  characters and uploads the logo; without them the menu keeps Segoe UI / Noto and writes "Tenchu Z". Nothing of it
  is in the repo or a package. Text size follows the launcher: 22 units per 800 lines of window.
- "Buy me a coffee" (2026-12-28; overlay.cpp drawCoffee): the launcher's button, bottom right of the prompt bar: Ko-fi's animated
  mug (assets/ko-fi, built in by CMakeLists.txt as coffee_mug.cpp) and a popup with the address and its QR code (a constant,
  made with the launcher's qrcode crate: make it again if the address changes). The version text hides when it does not fit.
- recomp-hub.toml's Controls page has the four #30 stick sliders. build/restyle/run.py (local) shoots Esc pages in an
  isolated data folder; hubshot.py shoots the trial launcher (its "waitN" is seconds).
## The game's launcher (Recomp Hub) in the releases (2026-12-26)
- The user's wish: players see "Tenchu Z Launcher", not a separate product. The Windows zip and the Linux tar.xz carry
  Recomp Hub as launcher(.exe) (+ LICENSE-launcher.txt, THIRD_PARTY_NOTICES.txt, which its About page looks for);
  Recomp Hub >= 0.2.0 names itself "<game> Launcher" = "Tenchu Z Launcher" by default (window title = game name,
  header/footer/texts use that name, About credits Recomp Hub; [game] launcher_name would override it). Pinned: 0.3.0
  (tools/fetch_recomp_hub.py; the GitHub release must be published, not a draft, for CI to download it). Never write "Recomp Hub" in player-facing text
  (README install steps, in-game strings); the README credits it once under licenses.
- TenchuZ(.exe) started with no arguments opens the launcher next to it and exits (launcher_link::openInsteadOfGame,
  app/main.cpp run()); any argument, --no-launcher, or RECOMPLAUNCHER / RECOMP_HUB_RETURN / TENCHU_NO_LAUNCHER /
  TENCHU_CONTROL / TENCHU_DISC / TENCHU_SYSTEM_LINK / TENCHU_HEADLESS / APPIMAGE plays directly. Restarts (update,
  Restart Now) set TENCHU_NO_LAUNCHER (forgetWaitingLauncher). The launcher is started without --show-hub, so its
  "Skip the launcher" choice starts the game at once. Open Launcher finds launcher(.exe), then recomp-hub(.exe).
- tools/fetch_recomp_hub.py windows|linux downloads the pinned release (VERSION + SHA-256 per asset); CI hands it to
  package.ps1 -RecompHub / package_linux.sh RECOMP_HUB_DIR and fails without it. The game's AppImage leaves it out
  (make_appimage.sh). Since 0.3.0 the launcher's updates also replace launcher(.exe) and
  recomp-hub.toml; players on v0.6.0 (0.2.0) get both only from the in-game updater or by unpacking a release by hand.
- The launcher refuses a recomp-hub.toml with more than 64 rows in all ("No game found"): the three blood switches pushed it to
  66 before v1.0.0, found by opening the packaged launcher. They share one row there now (64: full); check_options_menu.py
  counts them. Always open the packaged launcher once before a release (portable.txt + a user folder keep it isolated).
- Controller buttons: recomp-hub.toml has a kind = "button" row per [controller] key (labels as controlLabel() in
  overlay.cpp); the launcher shows them on their own page. 0.2.0 refuses such a manifest.

## Knocked-out enemies stay down (2026-12-28)
- [extras] enemies_stay_knocked_out, ON by default (the user asked for it; false = the original). Esc > Extras, Options >
  Recomp Settings > Extras, the launcher's Game page. Off in multiplayer. cheats.cpp keepKnockedOut, run from the think
  override sub_822F2988: no new override, so players need not prepare the game again.
- Grab: sword away (B), X behind a guard = player action 121 (sub_823564F0) / victim action 122 (sub_823023F0); once step 2
  holds, B knocks him out (motion 386 / 387), X and Y are other moves. Victim step 50 sets the wake timer +0x10D4 =
  178200 ms and the contact timer +0x10E8 = 2970 ms; step 51 is lying unconscious. He gets up (motion 602, step 10) when
  the wake timer ends, after 2.97 s of a character standing on him (contact id +0x30C), or when flag 0x2000 of
  +0x143A is set by a guard who found the body and shook him (guard AI steps 4002 -> 4005). The setting refills the first
  timer, and the second unless the one touching is a living enemy; the shake is untouched.
- Checked in mission 1 (Windows): on = still down after 205 s and with the player standing on him for 8 s; a guard who saw
  the body woke him; off = both timers wake him as before. Action 135 (sub_822FD600, 20 s, standing daze) and
  naturally dozing guards (action 173) are not knock-outs and are left alone.
- Options menu words: Atlas::place fills the gaps at row ends; before, the 2048x2048 atlas had run out and some help
  lines were blank. "[options] no room for" in the log names any word that no longer fits.

## Ceiling hanging without a time limit (2026-12-28)
- [extras] ceiling_no_time_limit, ON by default (the user asked for it; false = the original). Esc > Extras, Options >
  Recomp Settings > Extras, the launcher's Game page. Off in multiplayer. cheats.cpp applyFrame zeroes the timer each frame
  while the player's action is 101: no new override.
- Skill Ceiling 1-3 (level byte player+0x14F7; Wall is +0x14F8). Jump (A), then hold RB with the head at a ceiling: action 101
  (sub_82355208, entered by sub_8234D8E0). player+0x150C counts 1/30 s ticks up while clinging and recovers off the ceiling
  (sub_8234D830); table 0x82024210 = {warning rumble, limit} per level: 200/300, 600/900, 2400/2700 = 10, 30, 90 s. The cling
  to a wall in sub_82363268 shares the timer and keeps its limit.
- Checked in mission 1 at Ceiling 1 (Windows): on = still hanging after 32 s, moves, drops when RB is let go; off = falls
  by itself. The test lifted the ninja with poke: that room's ceiling is above a normal jump.

## Enhanced blood (2026-12-28)
- [extras] enhanced_blood, ON by default (the user asked for it; false = the original). Esc > Extras, Options >
  Recomp Settings > Extras, the launcher's Game page. kernel/blood.cpp runs between frames (null_gpu.cpp VdSwap); no new override.
- Effects: DATA/EFFECT/PARTICLE.EFP = 48-byte header + 240 records of 304 bytes; names at 0x82A17DA8 (240 pointers, "Blood
  S1"...). In memory: array 0x82BDF820, 240 types x 64 slots x 528 bytes. Slot: +0 type (0 = free), +16 position,
  +116..+332 the type's parameters (count, least and most life +120/+124, sizes +204.., colors +256 and +272), tracks (value,
  start, end, age, length) for color +332 and size +400, +500 set until the second half, +516 ticks left. Spawning
  (sub_8238A2C8) copies slot 0's parameters, so changing slot 0 changes all new blood. Requests: byte per type at 0x82B72788,
  position 0x82B72A10 + type * 16.
- Types: 137/139 = a hit (sub_8237E860), 129/131/133/135 + pools 132/136 = a killing blow (sub_82380C68; it finds the floor
  with sub_823DB290). 133-136 subtract light: less red taken = redder; overlapping layers otherwise turn black. A pool is 4
  + 6 particles, and grows and fades in for 440 ticks, then out for 440 (14.7 s). Pool types tick twice a frame
  because sub_82389690's case for them falls through into the next one (so on the console too).
- Pools are held at their peak, tied to the nearest dead character (AI list), and cleared when it is gone or the stage ends.
  Room for two new pools is kept free: farther pools are parked in host memory and come back when near.
- Spray toned down after the user's test (way too much in combat): kLooks' count, life, size against the original's are 1.3, 1.6
  (131/135: 1.4), 1.0 for a kill and 0.6, 1.0, 0.8 for a hit (137-140).
- Checked in mission 1 (Windows, on against off): pool still there after 20 s and after nine more kills, 52 of 64 slots at most;
  turning it off fades the pools and restores the values; Restart Mission starts clean. Not checked: other missions, Linux beyond a syntax check.

## Blood splatter on walls and the ground (2026-12-28)
- [extras] blood_splatter, ON by default (part of the blood overhaul the user asked for; false = the original, none). Beside
  Enhanced blood in the three menus, independent of it. kernel/blood_splatter.cpp; TENCHU_TRACE=blood logs rays, splats, cost.
- Finding walls (applySplatter, after applyPools): a new particle of type 132 (a kill, asked for twice per kill) or 137 (a
  hit) sends rays away from the player with the title's ray test sub_823DC650(result, r4 0, r5 1, r6 mask 0, v1 from, v2 to):
  result 144 bytes, +0 point, +96 normal, +36 = triangle index of the stage, or 0x10000000 / 0x20000000 / 0x40000000 /
  0x80000000 for things that move (r5 = 0 leaves out the first kind). Splats go on fixed walls only, not on sliding doors
  (they would hang in the air), and only where four more rays find wall behind the corners. callGuest takes vectors now.
- Ground: the same rays, slanted down from the wound (105 above the pool for a kill) to a spot 120-340 away, past the pool,
  most of them the way the blow went; a wall in between stops them. A kill's walls and ground are found in two frames
  (up to about 5 ms each at worst).
- Drawing (drawSplatter): splats are host data. sub_8239F358 copies the scene right after sub_8238A2C8 drew the effects; its first
  sub_8241D770 call (existing override, lr 0x8239F3EC, r28 = 0) lends type 136's 64 slots to one wall direction at a time, draws
  with sub_82389690(136) and restores them. sub_8241C630(device, 0) before (draw in every tile), (device, 3) after.
- A flat effect faces the vector at 0x82BDE4E0 + type * 16 (one per type), turned by atan2(z, y) about x after -atan2(x, y) about
  z. Corners are placed from slot +32, not +16. Types 141-144 are NOT spare: a separate pass (class table 0x82B662F0 = 2,
  sub_8237C238) paints them onto the characters.
- A kill's splats go with its body, a hit's stay until the stage ends; at most 768, the oldest go first. A kill asks for 15
  ground rays, then 5 (110 and 70 at most in size), a hit for 4.
- Projection (gpu/d3d11/blood_decals.*, 2026-12-28): splats and pools lay flat on the collision surface, which is not quite the
  visible ground, so they floated, and hung over ledges. blood.cpp publishes their centers; xenos_backend drawBlood takes the
  effect draws (vs 26CD7EF7E3F9015B, ps C148D5EC3D3F6D33) holding one and draws a box per square that reads the scene depth and
  colors the surface seen there. Left out: what is too far off the plane (14-28 units; 9 above the ground, so
  feet and bodies stay clean) or faces another way. No shader = the title's flat drawing. TENCHU_TRACE=oldblood = flat.
- Flicker: the title skips a whole particle once its middle is out of the picture (sub_823E0E40, point against the view at
  0x8340BE10: eye, rotation +12, slopes +28..+40, near +44, far +48), so large blood popped as the camera turned. WiderView moves
  that eye 800 units back for our draws, and drawLeftOutPools draws the pool parts the title skipped.
  TENCHU_TRACE=narrowview = the title's test. A trace name containing "flat" turns on another debug mode.
- Checked in mission 1 (Windows): plaster, wood, a folding screen, a bamboo fence; doors stay clean; toggle; Restart Mission
  clears; ground splats on tatami, stone and dirt;
  setting a dead guard's life above 0 (stands in for his removal) takes his splats away; 191-193 fps with, 194-195 without. The hit effect was triggered by its request
  flag, not by an open sword fight. Not checked: a body really being removed, other missions, slanted walls or ground, water, ultrawide, Linux beyond a syntax check.

## Bloody footprints (2026-12-28)
- [extras] bloody_footprints, ON by default (the user asked for the feature; false = the original, none). Under Blood splatter in
  the three menus, works without it (pools). kernel/blood_splatter.cpp walk(): the player only.
- Bones: virtual function 45 of a character (vtable +180): (r3 result matrix, r4 this, r5 bone), rows of 16 bytes, place at +48.
  Ankles: 5 left, 2 right, 9 units above the sole; toes point along the matrix's -z. A planted foot does under 140 units a
  second, a swinging one 400-1700. Right of a heading (x, z) is (z, -x).
- A foot low over a pool (type 132 slots) or a ground splat gets bloody, leaves about 7 prints, each fainter, and dries in 25 s; a
  print shows when the foot leaves the place, and fades between 12 and 20 s. The shape is a formula in blood_decals.cpp
  (Sole), handed over by gpu/blood_place.h; with the flat fallback a print is a small splat.
- Ray test: surfaces of kind 4 (result +112) are unseen and walked through (a sheet 15 units over mission 1's kitchen floor). r6
  is the mask of kinds to skip; castRay passes 4 now. Before, splats landed on that sheet: floating, and not drawn at all
  once they were projected.
- Never include d3d11.h in kernel headers: rpcndr.h defines `small`.
- Checked in mission 1 (Windows): walking at 30 fps, running at 120, tatami and stone, on/off, blood splatter off, both in-game
  menus, same fps. Not checked: slopes, stairs, crouching, water (blood is not washed off), other missions, Linux beyond a syntax check.

## All textures at once (2026-12-30)
- tools/dump_all_textures.cpp <DATA> <out> (clang-cl with runtime/gpu/d3d11/texture_replace.cpp and runtime/host/settings.cpp, as in
  test_regressions.ps1): every TX2D of every XPR2 (inside .xpr and .bin), 17,773 entries, 13,247 different, 27 s. Its decoding is a copy of
  texture_cache.cpp's: change both. Checked against dump_textures from the title to mission 1: 722 of 724 files byte-identical (the
  others: a half-loaded loading picture, a blank one). Output for the user's HD pack: HD_Textures/ (ignored, never commit).
- A 4x DXT5 pack without mips of mission 1 (714 files, 1.26 GB): same fps, GPU memory 1.5 -> 6.0 GB (withMips expands to RGBA8),
  single hitches of 5-7 s where many load at once (load() reads files on the render thread).

## Graphics audit findings (2026-12-30)
- Full report: docs/GRAPHICS_AND_GAME_FEEL_AUDIT.md (static analysis + shaders recorded in title, hideout, mission 1; the game was not run for it).
- .FXO constant tables name every register: table at blob offset w[4]+4, 20-byte entries. Shader hash = FNV-1a over the microcode words,
  seed 1469598103934665603. Vertex shaders are rebound per vertex layout, so their hashes differ from the disc's by a few words.
- Sampler names can mislead: g_NormalSamp (s4) is a real tangent-space normal map in K2XMesh (85EE37AF86486514), but the only
  K2XSkinMesh shader with it (6098E9F877C93F6D) blends it as a color layer. Character shaders have no g_ZbufferSamp (no received shadows).
- World, character and water vertex shaders compute Rayleigh + Mie scattering (BRay, BMie, ConstG), gated by bShader_Air (state per stage unknown).
- Very likely unused: automatic exposure (SampleLum sub_8239C148, AdaptLum sub_8239C6D8) and the grass system (init sub_82397CC8,
  GRASS.TGA not on the disc): no callers, no stored pointers. bShader_TONE and g_fMiddleGray match no shader constant.
- Scene composite 7582CB38B8D839B4: c0 g_fKillBlurTimer, c1 bShader_HDR, c2 bShader_DOF, c3 bShader_BLUR, c4 iDofCenter, c5 iDofScale.
  It clamps: highlights are already lost when the host gets the picture.
- Camera: damping sub_823E1E18 (factor sub_823E19A0 = 1-(1-f)^steps, skipped on cuts, +404 bit 0), collision sub_823DC650, shake
  sub_823E1810 (amplitude +380/+392, decay +396, interval +400), function per state at 0x82AB2C78.
- Hitstop: ms per frame 0x82B57824 has one writer besides start-up (sub_822929D0) and 428 readers; no global freeze found. A hold inside single
  animations is not ruled out (needs a frame-by-frame capture of a hit).

## First graphics batch: cut-out edges, strengths, roll-off, original look (2026-12-30)
- Settings and results: docs/GRAPHICS_ENHANCEMENTS.md. Roadmap items 7-11 of the audit wait for the user's decision.
- smooth_cutouts: shader_cache withCoverage() (SV_Coverage from alpha / fwidth, biased by the reference). Used per draw: opaque blend,
  alpha func GREATER/GEQUAL, multisampled target, never the composite. Alpha references in mission 1: 0.996 solid materials (~770 draws),
  0.502 and 0.251 leaves and hair, 0.004 trees (VS 4C6C22B390A59C58 / PS 01FCF3774ADF8223).
- Strengths: adjustableComposite() edits the composite's HLSL (g_lighting.z bloom + star, .w blur, g_alphaTest.w depth of field); only used
  when a strength is not 100. prepare() compiles both variants, so --compile-shaders covers them.
- Judge edges with haze and grading neutral: anything using the one-sample scene depth at presentation re-hardens MSAA edges
  (haze did; now a 3x3 tent of its thickness).
- Color presets live in host/color_presets.h, shared by F1 and the Options menu.
- setOriginalLookAndRules() (settings.cpp): a new picture or rule setting must be reset there too.
- Options menu words: the atlas is now 2048x3072 (Atlas::kHeight; 2048 rows overflowed and blanked help lines). check_options_menu.py does
  not see this: open Options once after adding rows and look for "[options] no room for".

## Second graphics batch: shadow quality, combat camera shake (2026-12-30)
- shadow_quality (xenos_backend shadowScale): the depth-only passes into the 560-pitch float surface get their own RenderTarget (fine = true,
  apart from the color targets of that pitch), viewport, scissor, resolve and texture scale; clears cover both. g_alphaTest.w = the scale.
- Receivers: shader_cache fineShadows() keeps uv, reference and fade as the title's filter computes them and replaces its average. Lit is
  "reference > (1 - depth) * fade". Take the FIRST use of the fade register after the taps (D578F7AC15DC5161 reuses it later).
- Filter traps met: sample steps that change per pixel, or pairs not on a fixed grid, give a comb pattern at 720p.
- The fence shadows of mission 1 are baked; judge the setting on the character's own shadow.
- combat_shake (host/combat_shake.h): noteCombatHit() from the damage routine 822D8C20, applied in 823E1328 to the copied view only.
  sub_823E1810 is the title's ceiling-strain shake (camera mode 12), not an impact shake. TENCHU_TRACE=shake,cheats logs both.
- Parallel test runs: RECOMPLAUNCHER_DATA=<folder with a copy of the save and TenchuZ.ini> gives each run its own settings and save, so
  several run at once and the player's files are never touched.

## Third graphics batch: FSR 1, SMAA (2026-12-30)
- FSR 1 (renderer.cpp filter 3, fsr1_shader.h): psEasu enlarges sceneOnly (the copy before the HUD) into a window-size R10G10B10A2 target; Scaled()
  returns RCAS of it where SceneMask() says scene, Catmull-Rom elsewhere. wantsSceneOnly() asks for the copy while fsrScaling_. It must stay off
  when the window is not larger than the picture.
- SMAA (post_effects smoothScene): hooked at the scene COPY draw (vs 327A2EFDD3DAD0BD, ps C148D5EC3D3F6D33), not at the composite. That copy
  samples on texel corners (PA_SU_VTX_CNTL = 0, D3D9 half-pixel rule; authentic console softness), so anything looking for edges must run before it.
  Shaders compile when it is first turned on (100-250 ms). SMAA.hlsl becomes a header through cmake/SmaaShader.cmake.
- An effect that "runs" may still do nothing: compare its input and output (dumpframe: build/resolved), not only on/off shots with a moving player.
- Control command `set <section> <key> <value>` switches any live setting: one run can shoot or time every state.

## Fourth graphics batch: haze height, smooth caustics (2026-12-30)
- haze_height_falloff (renderer.cpp HazeDistance): density integrated along the ray. PostEffects::noteOrientation votes the world up axis in view
  space and the eye height out of World * View * Projection; upright objects at height 0 agree (about 220 of 220 draws). Mirrored matrices (water
  reflection) are left out. Ground = player height (+0xD84) when the player object (*0x82B58A58) changes (host/stage_ground.h).
- smooth_caustics (gpu/picture_fade.h, override 823A0AB0): material +280/+284 is the atlas offset, it arrives unchanged as vertex constant c28.xy.
  Marks of n * 2^-22 in it carry the blend and the next picture to the draw; no thread or frame mismatch possible. Scrolling materials
  (823A1700) use c28 too, so both parts must match exactly. Vertex shaders 68A1C485916C1285 and 3EB20B073A30C185, pixel shader 24B4609EA06718B1.
- Stage atlases with a delay (3 ticks) run at about 9 pictures a second and are blended as well.
- Build scripts: stop on a failed build before taking pictures; an old exe looks like an effect that does nothing.

## Fifth graphics batch: impact focus (2026-12-31)
- Off by default. `[extras] impact_focus`, in `post_effects.cpp` `apply` (before the HUD). `null_gpu.cpp` publishes the player's position (`host/stage_ground.h`) at each swap; the camera votes give the full view matrix. The pulse (`host/impact_focus.h`) is fed by `noteCombatHit`, never game time. Control command `hit <0-1>`, trace `impact`. Rim light tried and dropped: docs/GRAPHICS_ENHANCEMENTS.md.

## Character detail prototype (2026-12-31)
- `[graphics] character_detail`, shader_cache `characterDetail`: a variant of the K2XSkinMesh pixel shaders; the color texture is fetch constant 2 at r[0].xy.
  The draw's vertex constants are bound to the pixel shader as b2. Lit skinned vertex shaders (`litCharacter`) all use: c0-c3 view-projection
  (clip = x*c0 + y*c1 + z*c2 + c3), c9 ambient, c10/c11 main light direction/color, c12/c13 point light, c14/c15 back light, c16 material.
- Scaling the texture alone shows nothing on black cloth; the small sheen (kSheen) does.

## Bloody sword (2027-01-01)
- `[extras] bloody_sword`, ON by default (the user asked for it). kernel/blood_sword.cpp (when, drops), gpu/blade_blood.h (hand matrices to the renderer,
  which finds the sword by vertex constants c8-c11 = the hand bone's matrix: 10 right, 17 left), shader_cache `bloodyBlade`, blood_decals `drawDrops`.
  Shared helpers: kernel/blood_parts.h. The blade lies along the bone's -z. TENCHU_TRACE=sword logs speed, body state and blood.
- Never stall a frame during a kill: the title runs its animation's events by exact frame, and a long frame skips them (a whole kill lost its blood
  while a shader was built in the draw). Build variants on the shader workers.
- Some kills ask for no blood effect at all: the scene composite's pixel constant c0 (kill blur) jumping to 1 marks the blow there.

## Remastered surfaces (2027-01-01)
- `[graphics] remastered_surfaces`, off by default. docs/GRAPHICS_ENHANCEMENTS.md has the design. gpu/d3d11/surface_maps.* (detail maps, material maps,
  worker), shader_cache `remasteredSurface` (world) and `characterDetail` (weave, g_detail.w); t20 detail array, t21 material map, s13.
- World shaders' interpolators: r5, the way to the eye, arrives NORMALIZED: its derivatives are no distances. r8 (impact light minus position) is not.
- The color texture's alpha is also the alpha test (reference 0.996 on solid walls): scaling it makes walls vanish.
- vkd3d-shader wants float3 gradients for Texture2DArray.SampleGrad. Run --compile-shaders on Linux after any shader edit.
- windows.h defines `near` and `far`: no variables of that name in files that include d3d11.h.

## Wet floors (2027-01-01)
- `[graphics] wet_floors`, off by default, in the `remasteredSurface` variant (shader_cache `kWet`; t22 kept picture, t23 its distances, s14).
  xenos_backend `wetFloor` / `keepWetScene`, post_effects `keepScene`. docs/GRAPHICS_ENHANCEMENTS.md has the design.
- World shaders: c0-c3 world-view-projection, c8-c11 world. With MSAA the scene is drawn in 640-wide tiles: never test for a 1280-wide target.
- The scene resolve holds blue and red swapped (the composite's fetch swizzle puts them right): check it when reading the scene directly.
- Read the distances unfiltered when tracing rays: filtered ones draw a net around characters.
- Plain earth is classified as plaster; on level ground treat both as earth.

## Remastered Graphics tab (2027-01-01)
- Remastered surfaces, wet floors and character detail have their own page after Graphics in both menus (overlay `drawRemastered`,
  recomp_options "Remastered Graphics"). New remaster effects go there. The ini keys stay under `[graphics]`.
- Control command `menu <n>`: 2 is now this page, so every later page moved up by one.

## Character shadows meet the feet (2027-01-01)
- `shadow_quality` is high by default now (marker `shadow_quality_revision`), with `shadow_darkness` 70. Original = the title's picture, untouched.
- The title reads its shadow map exactly 1 original texel (x and y) beside where it draws: PA_SU_VTX_CNTL = 4 draws clip 0 at 512.5, receivers look up
  513.5. xenos_backend `alignShadow` moves the casters by it, and skinned ones (`entry.skinned`) also down by 4 units.
- The title draws the map with samples = 2 in RB_SURFACE_INFO. `finerShadow()` must not ask for samples == 1: until this fix it did, and the finer map
  of `shadow_quality` was never used (its receivers' filter was).
- shader_cache: the darkest a shadow gets is a literal 0.3, raised to g_lighting.z; `ContactShadow` needs g_lighting.w; `g_shadowAmount` dims the wet mirror.
- `kShadowMaskShader` (t24): 64 x 64 highest depths; receivers skip the filter where no caster can matter. Empty map = depth 0, casters higher, the
  shaders' fade is negative. It must be unbound as a target before it is read, and its bind flag reset in forgetBoundState. Without it: 105 -> 81 fps at 4K.
- A map finer than the picture costs the Intel UHD dearly (2048 at 720p: 26 -> 16 fps). Measure both GPUs before a picture setting becomes a default.
- Variants (remastered, wet) are built from the `fineShadows` source, so --compile-shaders builds both sets.

## Sky, weather, real-time light, smoother outlines (2027-01-01)
- All off by default; docs/GRAPHICS_ENHANCEMENTS.md has design and numbers. Order in the scene copy (xenos_backend `substituteCopiedScene`): SMAA, real-time
  light, weather, then the title's bloom. Control command `menu <n>`: 3 is Sky & Weather, every later page moved up by one.
- kernel/stage_scene.cpp copies the stage's triangles once stable (roof map, gpu/ray_tree.h) on a thread; only the newest request may publish.
- kernel/light_scene.cpp: lamps = live fire effects (0x82BDF820) + light volumes type 1 and 6 (0x833B1DD8; type 0 = dark zones, not lights).
- ray_light.cpp: a low-size pixel stands for one picture pixel (part * i + part / 2). Map back through the same one, or the history creeps.
- round_outline.cpp edits the lit characters' translated vertex shaders (place from c0-c2, normal from c10) and adds hull + domain shaders. An edge is
  bent only if neither end is a seam, and both sides must compute it bit for bit alike. vkd3d has no clip distances in domain shaders.
- HS and DS are unbound right after each such draw: no other pass knows of them.
- Stop all test games before building: a running one locks TenchuZ.exe, and the old exe looks like a change that does nothing.
