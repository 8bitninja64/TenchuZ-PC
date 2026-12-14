# Android compatibility (experimental build)

Only results from real runs are listed here: a tester's log, picture or report, or our own emulator
runs (marked as such). "Not tested" means exactly that. Plan and policy: [ANDROID_STABILIZATION.md](ANDROID_STABILIZATION.md).

## How to test and report (for volunteers)

You need: an ARM64 Android phone (Android 11 or newer), the APK from the
[Releases page](https://github.com/8bitninja64/TenchuZ-PC/releases) (or a test build linked in an issue),
your own Tenchu Z disc (an .iso or an extracted folder), and `tenchu_game.so` built from that disc on a
Windows or Linux PC with the release's `Android module.cmd` / `TenchuZ --android-module`.

1. Install the APK (over the previous one: your files are kept). Open it, choose the disc and import
   `tenchu_game.so` on the Home page.
2. Leave Drivers on **Automatic** for the first run. Turn on **More > Save test pictures**.
3. Press Play. Wait up to three minutes on the first start (shaders are compiled). Play for about a
   minute if you can: title screen, main menu, start the first mission.
4. Come back to the launcher and use **More > Share TenchuZ.log**. It shares the log of that start and,
   with test pictures on, a picture of what the game drew plus a "N% black" line.
5. If the screen stayed black but you heard the game: turn on **Drivers > Presentation > Copy frames to
   the screen**, repeat steps 3 and 4, and report both results.
6. Open an issue with the **Android report** template (one phone per report). Before attaching
   TenchuZ.log, read it: it names your phone and the folder your disc is in. Remove anything you don't
   want to share. Never attach game files, the disc, `tenchu_game.so` or saves.

What the log tells us: the `[vulkan]` lines (which driver was picked and what was missing), `[module]`
(the game code loaded), `VdSwap frame N` (the game is running), `[audio] N underruns` (sound could not
keep up), `Presenter:` lines (presentation errors).

## Results matrix

Columns: Install / Module loads / Start (renderer ready) / Title / Menu / Gameplay / Picture / Sound /
Input / Save / Performance / Crashes. Y = seen, N = failed, ? = not tested, - = not reached.

| Device (GPU) | Android | Driver | Version | Inst | Module | Start | Title | Menu | Play | Picture | Sound | Input | Save | Perf | Crashes | Source |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Adreno 740 | ? | Turnip 26.3.1 (bundled), Turnip v30 (imported) | v0.4.7 / 231b18f | Y | Y | Y | - | - | - | **N** (black) | Y | ? | ? | ? | none seen | #13 rdblac |
| Poco F5 (Adreno 725) | 15 | Turnip 26.3.1 (bundled) | v0.4.8 | Y | Y | Y | - | - | - | **N** (black) | Y, underruns | ? | ? | ? | none seen | #20 |
| Adreno 740 | ? | ? | v0.5.3-beta.1 | Y | Y | Y | Y | Y | Y | Y | ? | Y | ? | ? | none reported | #23 rdblac |
| Poco F5 (Adreno 725) | ? | ? | v0.5.3-beta.1 | Y | Y | Y | Y | Y | Y | Y | ? | ? | ? | 60 fps on closed maps, heavy on some others | none reported | #20 |
| Adreno 725 | ? | ? | v0.5.3-beta.1 | Y | Y | Y | Y | Y | Y | Y | ? | ? | ? | "running fine" | none reported | #20 Ammaralidj |
| Poco F5 (Adreno 725) | 15 | Qualcomm 0.615.95 | v0.4.4 | Y | Y | **N** (no Vulkan 1.3) | - | - | - | - | - | - | - | - | - | #17 |
| Adreno 650 | ? | Turnip 26.3.1 (bundled) | v0.4.7 | Y | Y | **N** (Turnip lacks 8-bit storage) | - | - | - | - | - | - | - | - | - | #13 |
| Adreno, model not given | ? | Turnip (bundled), others | v0.4.6 to v0.4.7 | Y | ? | **N** (error screen) | - | - | - | - | - | - | - | - | - | #13 ShinyKick11 |
| Android emulator x86_64 (lavapipe, software) | 15 | lavapipe 26.3.1 | android-dev 2026-12-09 | Y | Y | Y | Y | Y (earlier runs) | Y hideout (earlier runs) | Y | Y, underruns | control file only | ? | very slow | none | our run |

## GPU families

| GPU family | Status | Why |
| --- | --- | --- |
| Adreno 7xx (725, 730, 740, 750) | **Plays** since v0.5.3-beta.1 (725 and 740 confirmed by three testers; 730 and 750 not reported yet). Black before: one 512 MB buffer over the 128 MB limit | #13, #20, #23 |
| Adreno 6xx (618 to 690) | **Untested after the fix**: Turnip on 6xx lacks 8-bit storage; android-dev builds no longer require it (only D3D9 uses it), verified in the emulator only | #13, #17 |
| Adreno, Qualcomm's own driver | Not enough on the phones reported (Vulkan 1.1, or no shaderInt64): the app uses Turnip instead | #17 |
| Mali (Arm), Xclipse (Samsung), PowerVR | **No reports yet** | — |
