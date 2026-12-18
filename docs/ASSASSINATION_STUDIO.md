# Tenchu Z Assassination Studio: integration guide

"Tenchu Z Assassination Studio" is a planned 3D editor for custom stealth-kill animations. It does not
exist yet. This document tells whoever builds it (a person or another Claude session) exactly what the
game accepts today, what is verified, and what is not. The format itself is in
[ANIMATION_PACKS.md](ANIMATION_PACKS.md) (`tzanim` v1); the research behind it (motion requests, kill
contexts, how they were traced) is in [ANIMATION_MODDING.md](ANIMATION_MODDING.md).

Status words below: **verified** = seen working in the game on Windows; **tested** = covered by
automated tests only; **design** = specified, not implemented or not checked yet.

## 1. What the Studio produces

One animation pack: a folder or zip with

```
tzanim.json            manifest (docs/schemas/tzanim-1.schema.json)
clips/<name>.m         the clips, in the game's own .m format (big endian, 28 bones)
clips/<name>.squ       optional game event blocks for those clips
```

The player drops it into `mods/files/` (or adds the zip on the Mods page). Nothing else is needed: the
runtime merges the clips into the player motion set at start and swaps kills by context.

Two ways to write clips:

1. **Directly as `.m`**: section 3 of ANIMATION_PACKS.md. `tools/tz_motion.py` reads and writes it
   byte-exact (Python reference implementation).
2. **As `tzclip.json`** (keyframes in frames, local quaternions and translations per bone) and convert
   with `python tools/tzanim.py clip <in.tzclip.json> <out.m>` (ANIMATION_PACKS.md appendix A). This is
   the simplest exporter target.

Then validate: `python tools/tzanim.py validate <pack> [--player-m <disc player.m>]`. The game runs the
same rules (runtime/kernel/anim_packs.cpp); a pack the validator accepts loads in the game (**tested**
by the two test suites against the same cases; **verified** with one local pack, section 7).

## 2. Data model the Studio should keep

| Studio concept | Pack field | Notes |
|---|---|---|
| Project | `tzanim.json` top level | `id` (stable, lower case), `name`, `version` (semver), `authors`, `license` |
| Synchronized take (attacker + victim) | one `variants[]` entry | `context` decides where the game plays it |
| Attacker timeline | clip with `"role": "attacker"` | the kill ends when this clip ends |
| Victim timeline | clip with `"role": "victim"` | or `"original"` to keep the game's victim clip |
| Variant probability | `weight` 1-100 | the original counts as weight 1 in "Original and Packs" mode |
| Keyframes | `.m` tracks per bone | rotation and position keys, independent times |
| Effects (blood, camera, sound, dismemberment, impacts) | `events[]` per clip | blood and sound **played**; camera, dismemberment, impacts validated only (section 5) |
| Game's own hit/sound/chain timing | `nativeEvents.copyFrom` | copies an original clip's event block unchanged |
| Studio-only data | `x-<anything>` keys | allowed at top level, in clips and variants; ignored by the game |

The attacker and the victim play in the same frame and from the positions the game places them at
(the game aligns the two characters for each kill context before the clips start). A Studio scene
should therefore author both characters in one shared space whose origin is the attacker's root at the
start of the kill. **Design:** the exact relative placement per context has not been measured yet; until
it is, start from the original clips of the context (import them, section 4) and keep the victim's
root where the original victim's root is.

## 3. Skeleton `tenchuz.human28`

- 28 bones, the same for every human motion set in the game (player.m, common.m, RK.m, ...). Animals
  use other skeletons and are not supported.
- Local transforms per bone: a rotation quaternion (x, y, z, w) and a translation (x, y, z) in game
  units (the hips sit about 95 units above the ground).
- Time: 160 ticks per frame, 30 frames per second. Keys are linearly/spherically interpolated by the
  game between the stored keys (**design**: interpolation mode not confirmed in the code yet; dense keys,
  one per frame, are always safe).
- Bone names and parents: ANIMATION_PACKS.md section 3 (**verified**: bone *i* = the *i*-th `MD_*`
  frame of `FC_M_00_00_00.X`). The quaternions are in Direct3D row-vector order: conjugate them for
  column-vector tools (Blender, glTF). `tools/blender/tz_blender.py` holds the table and the rule.
- Empty tracks are allowed: the runtime fills them with the rest pose (standing idle, runtime id 409,
  first key of each bone). A Studio may therefore export only the bones it animates. **Tested.**

## 4. Importing the game's own clips (reference poses)

The Studio needs the originals to start from, but **must never ship them**: they are the game's data.
Read them at run time from the user's own disc:

- `DATA/MOTION/player.m` (441 motions) and `DATA/MOTION/PLAYER.squ`; runtime id = 440 - file position.
- The context table (ANIMATION_PACKS.md section 4) lists each context's original attacker/victim
  runtime ids, e.g. crouch-rear = 145/146, door = 159/161, standing-finisher = 362/363.
- `tools/tz_motion.py` shows how to read a motion; `tools/tzanim.py example` builds a local test pack
  from disc clips (stretched in time) and marks it as not for sharing.

## 5. Events: what is accepted and what plays

| Event `type` | Fields | Runtime |
|---|---|---|
| `sound` | `cue: "game:<id>"`, `volume` | played (game sound table entry; `volume` not used yet) |
| `blood` | `bone`, `amount`, `direction`, `style` | played (spray = effect 44, drip/pool = 43, at the character's blood point; `bone`, `amount`, `direction` not used yet) |
| `impact` | `bone`, `strength` | validated, not played |
| `camera` | `shot`, `duration`, `blend` | validated, not played |
| `dismember` | `part`, `bone` | validated, not played |
| `x-<vendor>-<name>` | anything | ignored |

What does play today is the game's own event data copied with `nativeEvents.copyFrom` (hit timing,
sounds, chain windows), **verified** on the crouch-rear kill: the guard dies as with the original. Its
records keep the original frame numbers, so a retimed clip hears them at the original frames. Write
events anyway: packs stay valid when later runtime versions play them, and a pack never needs to change
format for that (ANIMATION_PACKS.md section 9).

## 6. Blender pipeline

`tools/blender/tz_blender.py` (tested with Blender 5.3.1, headless or from the Text editor):

```
blender --background --factory-startup --python tools/blender/tz_blender.py -- rig <player.m> <out.blend>
blender ... -- import <player.m> <runtime id> <out.blend>        a game clip as an action (reference)
blender ... -- import-m <player.m> <clip.m> <motion> <out.blend> a pack clip as an action
blender ... -- export <in.blend> <out.tzclip.json>               then: tzanim.py clip <json> <out.m>
blender ... -- roundtrip <player.m> <runtime id> <work dir>      import, export, convert, compare
```

- The armature is built from the disc at run time: bone names and parents from the verified table,
  rest pose = the first frame of the standing idle (id 409). Bone data stays in game space; only the
  armature object has a display transform (game Y up -> Blender Z up, which also fixes handedness).
- Import keys rotations and locations at their own times (linear); export samples the F-curves at their
  key times and writes `tzclip.json`. Bones without F-curves are left out (the game fills them with the
  rest pose), so an author only keys what moves.
- **Verified:** round trip (import, export, `tzanim.py clip`, compare) of 11 game clips (0, 145, 146,
  159, 161, 300, 362, 363, 388, 389, 409): same key counts and times, rotations within 1e-6, positions
  within 4e-5 units.
- **Verified:** `tools/blender/examples/author_overhead_strike.py` keys an original two-handed overhead
  strike (127 frames) in Blender, exports it, builds a pack (crouch-rear, victim `"original"`,
  `nativeEvents.copyFrom` 145) and validates it. In game the player played it as runtime id 441 for 4.24 s,
  the raised-sword wind-up visible in screenshots, the guard died with the game's own victim clip, and
  the player returned to idle.
- Its keys are composed with the rest pose read from the disc, so the built pack is local; the script is
  what can be shared. A Studio that wants shareable clips must ship its own keys (any bone it keys is
  written in full; unkeyed bones come from the player's disc at load).

### 6.1 Shareable clips: the bind-pose rig (2026-12-18)

The bind frames carry no rotation (T-pose, **verified in game**: a clip of identity rotations plays as a
clean T-pose). A rotation measured from the bind pose is therefore the author's own number, and that is
how shareable clips are made:

- `tz_blender.build_bind_rig(player)`: the armature in the bind pose, bones pointing along the limbs (so
  Blender's IK works), object at identity: Blender space = game space while animating. Only the bone
  offsets come from the disc, to place the joints.
- `tz_blender.export_sampled(obj, out.tzclip.json, frames)`: evaluates the rig (constraints and all) at
  every frame and writes each bone's local rotation relative to the bind pose, plus positions for the
  root (where the character stands) and the hips, written as `HIP_BASE` (an authored `3, 99, 9`) plus how
  far the hips moved. Bone offsets are never written; the weapon and spare nodes are left to the disc.
  Such a clip contains no game data.
- `tools/blender/tz_author.py`: a control rig on top: empties for root, hips, chest, head, hands, elbows,
  feet and knees, driving the bones through Copy Location/Rotation and two-bone IK (pole angles are
  calibrated automatically). Orientations in game terms: `ori(yaw, pitch, roll)` for the body,
  `blade_hand(blade, fingers)` and `palm_hand(fingers, palm)` for the hands, `foot_flat()`.
- **Game space for authors** (all **verified**): +Y up, the character faces **-Z**, its left side is
  **+X** (knees bend towards -Z in every crouch). The weapon hangs from `MD_N_BUKI_R` (always identity
  under the hand) and its blade lies along the right hand's **+Z** axis: a reverse grip (a hand turned 90
  degrees about X put the blade straight down in game). In the bind pose the blade points backwards.
- Attacker placement per context (from the original clips, which a new clip should keep so nothing jumps
  at the start or end): crouch-rear starts with the root at about (-14, 0, 60) and ends near (-11, 0, 52),
  the guard's head at about (31, 134, 3) when held; crouch-front starts at (-5, 0, 70) and ends near
  (0, 0, 100), the guard lying across x -12..30 from about frame 30.
- **Shipped:** `examples/animpacks/shadow-cuts` (Shadow Cuts 1.0.0, CC-BY-4.0), built by
  `tools/blender/examples/author_shadow_cuts.py`: a crouch-rear throat cut (127 frames) and a crouch-front
  collarbone stab finished on the ground (156 frames), each with the guard's original reaction clip and the
  original clip's game events. Verified in game (Windows, mission 1): both play as ids 441/442, the guard
  dies, the player returns to idle; `tools/test_tzanim.py` checks that the clips carry positions only for
  the root and hips.

```
blender --background --factory-startup --python tools/blender/examples/author_shadow_cuts.py -- \
    <disc>/DATA/MOTION/player.m <out pack folder> [<out.blend>]
```

## 7. Verified so far (2026-12-16, Windows, RTX 3070, mission 1 via build/live/killtrace.py)

| Check | Result |
|---|---|
| Crouch-rear, custom, local test pack | 326 -> 441, 327 -> 442 in the same frame; guard dead; player back to idle |
| Standing finisher, custom | attacker first 384 -> 443, victim 385 -> 444; guard dead; idle |
| Original mode | no pack built, no rules; 145/146 played |
| Mixed mode | variant drawn in two runs; with `TENCHU_ANIM_SEED=5489` the original drawn, both sides original |
| Broken pack beside a good one | `[animpack] zz-broken-pack: refused: ... 159 frames, the manifest says 166`; good pack loaded and played |
| Blender-authored clip | played as above (section 6) |
| Packs on a zip file mod's player.m | merged and played (the kunoichi mod, same 441 motions) |
| Menus | F1 > Mods "Stealth-kill animations"; Options > Recomp Settings > Mods "Kill Animations" |

Release check (2026-12-17, mission 1, crouch-rear kill, `build/live/killtrace.py`; Windows unless noted):

| Check | Result |
|---|---|
| Zip pack added through Esc > Mods > Add mod | copied into `mods/files`, "Added ...: 2 files. Restart the game to load it." |
| Zip pack, Packs Only, with the kunoichi zip mod and a texture pack on | 326 -> 441 played; guard dead; player walks again; replaced textures and the kunoichi model drawn |
| Original Only with the zip installed | no `[animpack]` lines; disc-size `PLAYER.M` read; 145/146 played |
| Use Mods off, Packs Only chosen | no packs, no file mods; 145/146 played |
| No pack installed, Packs Only chosen | 145/146 played; the kunoichi mod still loads (159 files) |
| Saves, disc files, the kunoichi zip | SHA-256 identical before and after all runs |
| Linux (WSL, headless), zip pack, Packs Only | pack loaded from the zip; 326 -> 441 played; guard dead |
| Linux (WSL, headless), Original Only | 145/146 played |

Not verified: Android in game (the APK builds), Steam Deck, Linux with a picture, the door context
(its pack variant loads; no door kill was run with it), mirrored or root-moving clips, event tracks (not
played).

## 8. Engine facts and constraints found so far

Facts a Studio (or anyone changing the runtime) needs, each with where it was established:

- **Runtime ids.** The game addresses motions by runtime id = count - 1 - file position (the `.m` parser
  fills its array in reverse). Pack clips get ids 441 + n in pack order then clip order; the 441 originals
  keep theirs. ANIMATION_MODDING.md "Motion files".
- **`.m` size table.** The game reads every motion set's `.m` with a length from a table in its own data
  (0x82A716D0, u32 per set slot: COMMON 0, PLAYER 1, RK 2, ...), not the file size, and allocates exactly
  that. The runtime corrects the slot when it serves a `.m` of another size (imports_io.cpp
  fitMotionSizeTable). A Studio's own preview runtime or any other loader must do the same, or the last
  motion in the file (runtime id 0) loses its tail. `.squ` files are read at their real size.
- **Events.** A pack `.squ` block is indexed by runtime id like PLAYER.squ; `nativeEvents.copyFrom` copies
  the original kill's block (the game's event records: sounds, hit and chain timing). Without it the
  clip has no game events; the validator warns for chain contexts, whose follow-up window lives there.
  The crouch-rear kill with a copied block was verified (guard dies as with the original).
- **Pairing.** Attacker and victim clips play together; the first requester picks the variant (the
  victim asks first in crouched kills). Door (339/340) and ceiling (388/389) kills do not follow the
  even/odd pattern. anim_variants.cpp partnerOf.
- **Clip length.** A clip may be longer than the original (1.5x tested); the kill state ends with the
  attacker's clip. Swapping clips across kill families stalled the handler in one test (362 in state 25):
  keep clips to their context.
- **Rest pose.** Bones a clip does not key are filled from runtime id 409 frame 0 of the player's own
  base set (disc or file mod), so a pack can stay small and carry only original keys.
- **When packs apply.** Packs and the mode are read once at start (as all mods); a change needs a restart.
  Packs need Use Mods on. The merged set is written to `<user folder>/anim_sets/`, built again at
  each start from the disc (or file mod) and the active packs.

Integration checklist for a Studio exporter:

1. Write `tzanim.json` that passes `docs/schemas/tzanim-1.schema.json`, then run
   `python tools/tzanim.py validate <pack>`; both must pass, warnings reviewed.
2. Clip files: one motion per `.m` file is simplest (`motion: 0`), 28 bones, `frames * 160` length, first key at t = 0 (section 3
   of ANIMATION_PACKS.md); quaternions in the game's order (conjugate of Blender's).
3. Use `nativeEvents.copyFrom` with the original clip of the same context.
4. Zip with `python tools/tzanim.py pack` (the pack folder at the zip's top level).
5. Test in game: `[mods] kill_animations = custom`, Use Mods on, the matching kill; `TENCHU_TRACE=anim`
   logs `logical N: clip X -> Y`. `build/live/killtrace.py` (local harness) automates mission 1 kills.

## 9. Rights

Ship only original work. Clips derived from the game's motions (retimed, edited, mirrored) are the
game's data and stay on the author's machine. Credit every author in `authors`; pick a license
(`license`, SPDX id or a short text). The Studio must not bundle any data read from a disc.
