# Tenchu Z animation packs (format `tzanim`, version 1)

An **animation pack** adds new stealth-kill animations to Tenchu Z PC without changing the disc, the
player's ISO or any original motion. Packs are ordinary mods: a folder or a `.zip` in `mods/files/`,
listed and switched on or off in Esc > Mods like every other mod. The game keeps every original kill;
a pack only adds **variants** that the game may play instead, for the same kill situations the
original game already has.

This document is the specification. It is meant for pack authors, for tools that write packs (the
planned *Tenchu Z Assassination Studio*, see [ASSASSINATION_STUDIO.md](ASSASSINATION_STUDIO.md)) and
for anyone changing the runtime. Machine-readable schema: [schemas/tzanim-1.schema.json](schemas/tzanim-1.schema.json).
Background on the game's motion system: [ANIMATION_MODDING.md](ANIMATION_MODDING.md).

Platform status (2026-12-17): **Windows** verified in game (packs, zip install, all three modes, mods off,
no packs, together with texture and model/motion mods). **Linux** (WSL, Ubuntu, headless runs without a
picture) verified in game: a zip pack plays, Original Only plays the disc's clips. **Android**: the APK
builds with this code; not run on a phone or the emulator with a pack. Steam Deck: not tested.

Status words used below: **runtime** = the game does it today; **validated only** = checked by the
validator and the game's loader, but not acted on in game yet; **reserved** = name taken for a later
version, rejected today.

## 1. A pack on disk

```
mods/files/<pack folder>/            or   mods/files/<pack>.zip
    tzanim.json                      the manifest (required, at the top of the pack)
    clips/<name>.m                   motion data in the game's own .m format (one or more motions each)
    clips/<name>.squ                 optional: game event blocks for those motions (same layout as .squ)
    README.txt, LICENSE.txt, ...     anything else; ignored by the game
```

- A zip may hold the pack in a top folder (`MyPack/tzanim.json`): the shallowest `tzanim.json` wins and
  its folder is the pack. Only that folder is extracted (to `mods/cache/<zip name>/pack/`).
- A mod that has a `tzanim.json` is an animation pack. It may also carry ordinary file-mod files next to
  the pack (they are handled as before); a pack must not replace `DATA/MOTION/*.m`/`*.squ` itself.
- Clip file names must not be names of game files (`player.m`, `common.m`, ...): the zip installer would
  take them for file mods. Keep them under `clips/`.
- Paths in the manifest are relative to the manifest's folder, `/` separated, no `..`, no drive letters.

## 2. The manifest (`tzanim.json`)

UTF-8 JSON (no comments, no trailing commas). Unknown top-level keys are an error unless they start with
`x-` (vendor data, e.g. `"x-studio": {...}` for an editor's own project data; the game ignores them).

```json
{
  "format": "tzanim",
  "formatVersion": 1,
  "id": "example.quiet-blade",
  "name": "Quiet Blade",
  "version": "1.0.0",
  "authors": [{ "name": "Example Author", "role": "animation" }],
  "license": "CC-BY-4.0",
  "description": "A slower rear kill.",
  "game": { "titleId": "465307D7", "motionSet": "player", "baseMotions": 441 },
  "skeleton": { "id": "tenchuz.human28", "bones": 28 },
  "frameRate": 30,
  "clips": [
    { "id": "rear_atk", "file": "clips/quiet_blade.m", "motion": 0, "frames": 140, "role": "attacker",
      "rootMotion": "none", "nativeEvents": { "copyFrom": 145 } },
    { "id": "rear_vic", "file": "clips/quiet_blade.m", "motion": 1, "frames": 150, "role": "victim",
      "rootMotion": "none",
      "events": [ { "frame": 52, "type": "blood", "target": "victim", "bone": 3, "amount": 0.6 } ] }
  ],
  "variants": [
    { "id": "quiet_rear", "context": "crouch-rear", "attacker": "rear_atk", "victim": "rear_vic", "weight": 1 }
  ],
  "createdWith": { "tool": "Tenchu Z Assassination Studio", "version": "0.1.0" }
}
```

### Top-level fields

| Field | Required | Rule |
|---|---|---|
| `format` | yes | `"tzanim"` |
| `formatVersion` | yes | `1`. A pack with a higher version is refused (never half-loaded). |
| `id` | yes | 3-64 chars `[a-z0-9._-]`, starts with a letter or digit. Unique per pack; two enabled packs with one id: the second is refused. |
| `name` | yes | 1-80 chars, shown in the Mods menu. |
| `version` | yes | `MAJOR.MINOR.PATCH` (digits). |
| `authors` | yes | 1+ objects `{ "name" (required), "role", "url" }`. Credit everyone whose work is in the pack. |
| `license` | yes | SPDX id or free text (`"All rights reserved"` is allowed). |
| `description` | no | up to 1000 chars. |
| `homepage` | no | URL. |
| `game` | yes | compatibility, below. |
| `skeleton` | yes | `{ "id": "tenchuz.human28", "bones": 28 }`; the only skeleton in version 1. |
| `frameRate` | yes | `30`. The game plays motions at 30 frames per second (160 ticks a frame); other rates are reserved. |
| `clips` | yes | 1-256 clip objects. |
| `variants` | yes | 1-256 variant objects. |
| `createdWith` | no | `{ "tool", "version" }`, informational. |
| `minRuntime` | no | lowest Tenchu Z PC version that can load the pack (`"0.6.0"`); older runtimes refuse it. |

### `game`: compatibility

| Field | Rule |
|---|---|
| `titleId` | `"465307D7"` (Tenchu Z; the xex title id, the same on every disc version known). |
| `motionSet` | `"player"` (`DATA/MOTION/player.m`). Every stealth-kill clip of both the player and the victim is played from this set (verified for all kill kinds, ANIMATION_MODDING.md), so version 1 extends only it. |
| `baseMotions` | `441`: how many motions the set has before packs. If the loaded `player.m` (the disc's or a file mod's) has another count, the pack is refused. |

### `clips`

| Field | Required | Rule |
|---|---|---|
| `id` | yes | `[A-Za-z0-9_.-]{1,64}`, unique in the pack. |
| `file` | yes | relative path of a `.m` file in the pack. |
| `motion` | yes | which motion of that file, counted **in file order from 0** (the first motion written is 0). Tools: just write one clip per file and use 0. |
| `frames` | yes | 1-3600; must equal the motion's frame count (its `u32 frames`), and its length must be `frames x 160` ticks. |
| `role` | yes | `"attacker"` or `"victim"`. |
| `rootMotion` | yes | `"none"`: the root bones stay where the kill places the character. `"in-place"`: the hips move but return to the start. `"translates"`: the clip moves the body away from its start. **Validated only**: the game positions both characters itself (kill handlers snap the victim to the attacker), so translation in a clip only moves the mesh, not the character's collision position. |
| `nativeEvents` | no | `{ "copyFrom": <runtime id of a player.m motion, 0-440> }`: the clip gets that original motion's block from `PLAYER.squ` (unchanged: same event frames). **Runtime.** Without it the clip has no game events. See section 5. |
| `events` | no | event track, section 6 (`blood` and `sound` are played; the other types are validated only). |

Clip data (section 3) must have the skeleton's bone count.

### `variants`

| Field | Required | Rule |
|---|---|---|
| `id` | yes | `[A-Za-z0-9_.-]{1,64}`, unique in the pack. |
| `context` | yes | a kill context name from section 4. |
| `attacker` | yes | id of a clip with role `attacker`, or `"original"` (keep the game's clip for that side). |
| `victim` | yes | id of a clip with role `victim`, or `"original"`. Both `"original"` is an error. |
| `weight` | no | 1-100 (default 1): how often this variant is picked against the others of its context. |
| `label` | no | up to 80 chars, for menus and logs. |

A variant replaces **both** halves of a synchronized kill together: the attacker and the victim always
play clips of the same variant (section 7). The two clips need not have the same length; the kill ends
when the **attacker's** clip ends (the victim stays in its last pose or dies as the game decides).

## 3. Clip data: the `.m` format

Big endian. Same format as the game's motion sets (tools/tz_motion.py reads and writes it byte-exact):

```
char[4]  "mOT\0"
u16      motionCount
u16      boneCount                    28 for tenchuz.human28
per motion (file order):
    f32  length                       ticks, 160 per frame: frames x 160
    u32  frames
    per bone (0 .. boneCount-1):
        u16 rotKeys; u16 posKeys
        rotKeys x { f32 t; f32 x, y, z, w }      local rotation, unit quaternion, t in ticks
        posKeys x { f32 t; f32 x, y, z }         local translation (game units, about 1 cm)
```

- Keys are ordered by `t`, `0 <= t <= length`; the first key at `t = 0`. The game interpolates between
  keys (rotation slerp, translation linear); a bone with one key holds it.
- **Pack extension (version 1):** a bone may have `rotKeys = 0` and/or `posKeys = 0`. The loader then
  fills that track with one key taken from the **rest pose**: the first key of the same bone in the
  base set's standing idle (`player.m` runtime id 409) of the player's own disc. The game itself never
  sees an empty track. This lets a pack carry only what its author animated: a clip with no position
  keys at all needs no measurements of the game's skeleton.
- Every original clip has at least one position key per bone: those are the bone offsets (bone 1, the
  hips, carries the body height, about 95 units, and moves in most kills).
- Quaternions must be finite and of length 0.99-1.01; positions finite and within 10000 units.
- A `.m` file in a pack may hold several motions; only those a clip references are loaded.
- `clips/<name>.squ` beside a `.m` (optional) gives game event blocks for its motions in `.squ` layout
  (one table entry per motion of that `.m`, in **file order**). `nativeEvents.copyFrom` wins when both exist.

Bone indices of `tenchuz.human28` (**verified** 2026-12-16): motion bone *i* is the *i*-th `MD_*` frame of
the player's skeleton file `DATA/MODEL/FRONT/PLAYER/FC_M_00_00_00.X`, in file (depth-first) order. The
rest pose's translations equal the frames' translations; bind frames carry no rotation (T-pose).
Sides as the game names them; the `_L` bones lie on +X in game space.

| Bone | Name | Parent | Bone | Name | Parent |
|---|---|---|---|---|---|
| 0 | MD_ROOT (origin) | - | 14 | MD_UDE_U_R (upper arm) | 13 |
| 1 | MD_KOSHI (hips, ~95 up) | 0 | 15 | MD_UDE_D_R (forearm) | 14 |
| 2 | MD_HARA (belly) | 1 | 16 | MD_TE_R (hand) | 15 |
| 3 | MD_MUNE (chest) | 2 | 17 | MD_N_BUKI_R (weapon point) | 16 |
| 4 | MD_KUBI (neck) | 3 | 18 | MD_SODE_D_R (lower sleeve) | 15 |
| 5 | MD_ATAMA (head) | 4 | 19 | MD_SODE_U_R (upper sleeve) | 14 |
| 6 | MD_KATA_L (shoulder) | 3 | 20 | MD_ASHI_U_L (thigh) | 1 |
| 7 | MD_UDE_U_L (upper arm) | 6 | 21 | MD_ASHI_D_L (shin) | 20 |
| 8 | MD_UDE_D_L (forearm) | 7 | 22 | MD_KAKATO_L (heel) | 21 |
| 9 | MD_TE_L (hand) | 8 | 23 | MD_ASHI_U_R (thigh) | 1 |
| 10 | MD_N_BUKI_L (weapon point) | 9 | 24 | MD_ASHI_D_R (shin) | 23 |
| 11 | MD_SODE_D_L (lower sleeve) | 8 | 25 | MD_KAKATO_R (heel) | 24 |
| 12 | MD_SODE_U_L (upper sleeve) | 7 | 26, 27 | MD_N_SUB_1, MD_N_SUB_2 (helpers) | 0 |
| 13 | MD_KATA_R (shoulder) | 3 | | | |

Transform rule (**verified** by forward kinematics of the standing idle: feet on the ground, hands at
the sides): a bone's local transform is its rotation key, then its position key, applied to its parent's.
The quaternion `(x, y, z, w)` is in Direct3D's row-vector order: with column vectors (Blender, glTF) the
rotation is its conjugate `(-x, -y, -z, w)`. Game space: Y up, `_L` bones on +X, the idle's hands slightly towards +Z
(left-handed). `tools/blender/tz_blender.py` implements this and round-trips the game's clips.

## 4. Kill contexts

A context names one synchronized kill of the original game: its attacker and victim **logical ids**
(the ids the game asks for; ANIMATION_MODDING.md "How a character picks a motion"). A variant can only
target these; the game decides *when* a context happens (positions, buttons, kill checks), a pack only
changes *what plays*.

| Context | Attacker / victim logical | Game situation (kill kind) | Seen in game |
|---|---|---|---|
| `crouch-front` | 324 / 325 | sword drawn, in front of the guard (kind 0) | yes |
| `crouch-rear` | 326 / 327 | sword drawn, behind (kind 1) | yes |
| `crouch-side-right` | 328 / 329 | sword drawn, right side (kind 2) | yes |
| `crouch-side-left` | 330 / 331 | sword drawn, left side (kind 3) | yes |
| `height` | 332 / 333 | guard 10-150 units above or below (kind 4) | yes |
| `drop` | 334 / 335 | falling onto the guard (kind 6) | yes |
| `crouch-rb` | 336 / 337 | crouched with RB held, any angle (kind 5) | yes |
| `door` | 340 / 339 | through a closed sliding door (kinds 18, 19) | yes |
| `wall-a` | 342 / 343 | wall hug, sliding one way (kind 7) | yes |
| `wall-b` | 344 / 345 | wall hug, sliding the other way (kind 8) | yes |
| `ledge-hang` | 346 / 347 | hanging from a ledge, guard above (kind 16) | yes |
| `chain-1` .. `chain-3` | 348/349, 350/351, 352/353 | chained kills, steps 1-3 (kinds 9-11) | yes |
| `chain-4` | 354 / 355 | chain step 4 (kind 12) | **no** (accepted, untested) |
| `ceiling-hang` | 388 / 389 | hanging from a ceiling, guard below (kind 17) | yes |
| `standing-grab` | 360 / 361 | sword sheathed, from behind: grab | yes |
| `standing-grab-front` | 358 / 359 | sword sheathed, from the front or side: grab | yes |
| `standing-hold` | 356 / 357 | the hold after a grab (loops until a button) | yes |
| `standing-hold-moving` | 362 / 363 | moving while holding | yes |
| `standing-finisher` | 384 / 385 | hold, then X: the kill | yes |
| `standing-release` | 364 / 365 | hold, then Y: let go (guard lives) | yes |
| `standing-b` | 386 / 387 | hold, then B (guard lives) | yes |
| `standing-a` | 374 / 375 | hold, then A, near a wall | partly |
| `standing-rb` | 376 / 377 | hold, then RB | yes |
| `standing-rb-hold` | 378 / 379 | the second hold after RB | yes |
| `standing-rb-finisher` | 380 / 381 | second hold, then X: the kill | yes |
| `standing-366`, `standing-368`, `standing-370`, `standing-372`, `standing-382` | id / id + 1 | other outcomes of the standing kill; trigger not traced | no |

Rules the game imposes (from the traces):

- The kill's state handler waits for the **attacker's** clip to end; a longer clip makes a longer kill.
- Damage and death are the game's: they happen at the same moment in the kill state machine whatever
  the clip shows (a pack cannot make a guard survive or die).
- In sword-drawn kills the victim's request comes first; in standing kills the attacker's. Pairing
  (section 7) handles both orders.
- Chain kills open their window from game events in the attacker's clip (PLAYER.squ): a custom attacker
  clip needs `nativeEvents.copyFrom` of the original attacker clip to keep chaining possible.

## 5. Game events (`nativeEvents`)

`PLAYER.squ` holds an event block per motion, looked up by the playing clip's runtime id. Its records
(32-byte header, then records starting with a u16 frame and a u16 type, ending in 0xFFFFFFFF) are not
fully decoded. Known effects: footstep sounds, the chain-kill window (bits in the player's `+0x10C4`).
Blood and kill sounds probably come from the same blocks. So version 1 offers only **copying** a block:

- `"nativeEvents": { "copyFrom": 145 }` copies the block of runtime id 145 (the crouch-rear attacker clip)
  unchanged. Its events fire at the **same frame numbers** as in the original. Make the new clip at least
  as long as the original's last event, or the late events never fire.
- Without `nativeEvents` and without a `.squ` file the clip plays silently and opens no chain window.

## 6. Event tracks (`events`): forward-compatible effects

Event tracks describe effects an editor wants at given frames. The runtime plays **`blood`** and
**`sound`** (`game:<n>`) events on the clip's own character: when it builds the merged set it turns them
into the game's own event records and adds them to the clip's block (after the records copied by
`nativeEvents`, if any), so the game plays them through its own code, at the same frame numbers. The other
types (`impact`, `camera`, `dismember`, and `blood`/`sound` aimed at the other character with `target`)
are validated and kept for later versions; the validator warns and the log says
"N events not supported by this version". Packs carrying them are valid today.

What the two played types become (event records, `docs/ANIMATION_MODDING.md` "Event records"):

| Event | Game record | Notes |
|---|---|---|
| `blood` | type 26: effect kind 44 (`style` `"spray"`, the default) or 43 (`"drip"`, `"pool"`) | the game places it at the character's own blood point (the kill clips' throat spray); `bone`, `amount` and `direction` are not used yet |
| `sound` | type 4: entry `<n>` of the game's sound table (`"cue": "game:<n>"`) | the numbers the game's own clips use, e.g. 25 and 23 (attacker clips 145 and 149), 52 (victim clip 146); `volume` is not used yet |

Checked in game (2026-12-18, mission 1, rear crouched kill): a victim clip with no game events and a
pack track `blood` at frames 49 (spray) and 90 (drip) started the guard's effects 44 and 43 at 1640 ms
and 3005 ms into the clip (`TENCHU_TRACE=anim` logs `effect <kind>` per character).

```json
{ "frame": 52, "type": "blood", "target": "victim", "bone": 3, "amount": 0.6, "direction": [0, 0.3, 1] }
```

Common fields: `frame` (integer, 0 .. clip frames - 1, required), `type` (required), `target`
(`"attacker"` or `"victim"`, default: the clip's role), `id` (optional, unique in the track).
Events are sorted by frame (ties keep file order).

| Type | Fields (all optional unless marked) | Meaning |
|---|---|---|
| `sound` | `cue` (string, required): a game sound id `"game:<number>"` or a pack file `"sounds/<name>.wav"` (reserved: pack sounds are rejected in version 1); `volume` 0-1 | play a sound |
| `blood` | `bone` (0-27), `amount` 0-1, `direction` [x, y, z], `style` (`"spray"`, `"drip"`, `"pool"`) | blood effect at a bone |
| `impact` | `bone`, `strength` 0-1 | hit flash / controller rumble |
| `camera` | `shot` (`"default"`, `"close"`, `"orbit"`, `"attacker-eyes"`, `"victim-eyes"`), `duration` (frames, 1-600), `blend` (frames) | camera move |
| `dismember` | `part` (required: `"head"`, `"arm-left"`, `"arm-right"`, `"leg-left"`, `"leg-right"`), `bone` | dismemberment |
| `x-<vendor>-<name>` | anything | tool-specific; ignored |

Any other type is an error. A tool that needs a new type should ask for it to be added to the spec
rather than invent one without the `x-` prefix.

## 7. What the game does with packs

1. At start, the mod manager lists `mods/files`. Every enabled mod with a valid `tzanim.json` (and its
   "Stealth-kill animations" part switched on) is an active pack, in alphabetical order of the mod's
   folder or zip name. Changes apply at the next start, as for all mods.
2. When the game opens `DATA/MOTION/player.m`, the runtime builds the merged set in
   `<user folder>/anim_sets/`: the base (disc, or a file mod's `player.m`/`PLAYER.squ`), plus every
   clip of every active pack as new motions with runtime ids **441 + n** in pack order then clip order.
   Original runtime ids 0-440 are byte-identical. Event blocks are appended the same way.
   The game reads each set's `.m` with a length from a size table in its own data (0x82A716D0, one
   entry per set slot, the disc file's size), not the file's size. The runtime writes the served
   file's size into that slot when it serves a `.m` of another size (merged packs, or a file mod), so
   the whole file is read. Before this (found 2026-12-17) the last motion in the file, runtime id 0,
   lost its final bytes.
3. A pack that fails any check is **refused as a whole** with the reason in `TenchuZ.log`
   (`[animpack] <mod name>: refused: ...`); the game then runs as if it were not there, and the other
   packs still load. Manifest errors also show on the Mods page (the pack then lists no part to switch
   on); clip data is checked when the set is built and its errors are in the log only.
4. The kill variants become substitution rules for the motion request (`sub_822CAA80`) by context:
   - **Original**: packs are not used at all (the merged set is not even built).
   - **Original + custom** (default): each kill picks at random, by weight, among the original
     (weight 1) and every active variant of that context.
   - **Custom only**: contexts that have variants always use one of them; other contexts stay original.
   The setting is `[mods] kill_animations = original | mixed | custom` in TenchuZ.ini, in
   Options > Recomp Settings > Mods and F1 > Mods.
5. Pairing: whichever side of a kill asks first picks the variant; the other side's next request takes
   the same variant. If a variant keeps one side `"original"`, that side plays the original clip.
6. Fallback: if a chosen clip is not loaded when it is requested (another mod changed the set, the
   merge failed), the original clip plays and the log says so. Nothing is ever half-applied.
7. Logging: `TENCHU_TRACE=anim` logs every request; substitutions are always logged with the variant,
   context and clip ids.

## 8. Validation

`python tools/tzanim.py validate <pack folder or zip>` runs every check the game runs, offline, without
game data (rest-pose filling and `baseMotions` need the disc: `--player-m <path>` checks those too).
Exit code 0 = valid, 1 = errors (each with the field path), warnings never fail.

Errors: anything the tables above call a rule; unreadable or truncated files; wrong bone count; frame
count or length mismatch; non-unit quaternions; keys out of order or out of range; unknown context;
a variant whose clip has the other role; ids not unique; path escaping the pack; unknown fields;
unknown event types; event frames outside the clip.

Warnings: attacker and victim length differ by more than 50%; a clip no variant uses; an attacker clip
in a chain context without `nativeEvents`; a `nativeEvents.copyFrom` id that is not that context's
original clip; event tracks present (not supported yet).

The game runs the same checks (runtime/kernel/anim_packs.cpp); `tools/test_anim_packs.cpp` and
`tools/test_tzanim.py` keep the two in step.

## 9. Versioning

- `formatVersion` increases when a version-1 runtime could misread a pack. New optional fields that a
  version-1 runtime may ignore do not increase it; they are added here with the runtime version that
  first uses them.
- A runtime refuses packs with a higher `formatVersion` and says which version it supports.
- Contexts, event types and skeletons are only ever added; names are never reused for something else.

## 10. Rights

A pack may only contain work its authors may share. Clips derived from the game's own motions
(`tz_motion.py derive`) are game data: build them locally from your own disc and never distribute them.
The repository ships no animation data of the game. The one pack it carries, `examples/animpacks/shadow-cuts`
(CC-BY-4.0), is original work keyed on the bind pose in Blender (ASSASSINATION_STUDIO.md section 6.1): its clips
hold rotations relative to the bind pose and root/hip placement only, no bone offsets or game motions.

## Appendix A: `tzclip.json`

A keyframe exchange format for one clip, for editors that would rather not write the binary `.m`
format. `python tools/tzanim.py clip <in.tzclip.json> <out.m>` converts it into a one-motion `.m`
(use `"motion": 0` for it in the manifest). It is not read by the game: packs always carry `.m` files.

```json
{
  "format": "tzclip",
  "formatVersion": 1,
  "frames": 90,
  "bones": 28,
  "tracks": [
    { "bone": 1,
      "rot": [[0, 0, 0, 0, 1], [45, 0, 0.3826834, 0, 0.9238795], [90, 0, 0, 0, 1]],
      "pos": [[0, 0, 95, 0], [90, 0, 92, 20]] },
    { "bone": 5, "rot": [[0, 0, 0, 0, 1], [30.5, 0.1, 0, 0, 0.9949874]] }
  ],
  "x-studio": { "take": 3 }
}
```

| Field | Rule |
|---|---|
| `format` | `"tzclip"` |
| `formatVersion` | `1`; a higher version is refused ("needs a newer tzanim.py"). |
| `frames` | integer 1-3600: the clip's length in frames (30 per second). The `.m` gets `frames` and `length = frames x 160` ticks. |
| `bones` | `28` (`tenchuz.human28`). |
| `tracks` | array of `{ "bone", "rot", "pos" }`; `bone` is an integer 0-27, each bone at most once. |
| `rot` | keys `[frame, x, y, z, w]`: local rotation quaternion. |
| `pos` | keys `[frame, x, y, z]`: local translation in game units. |
| `x-...` | vendor keys (top level and track objects) are ignored; any other unknown key is an error. |

- Key times are in **frames** (fractions allowed) and become ticks (`frame x 160`) in the `.m`.
- In each list: the first key at frame 0, keys strictly ascending, the last at most `frames`.
- Quaternions of length 0.99-1.01 are normalised; others are an error. Numbers must be finite,
  positions within 10000 units.
- A bone missing from `tracks`, or a missing or empty `rot`/`pos` list, gets 0 keys of that kind: the game
  fills it from the rest pose when the pack loads (section 3).
- Duplicate JSON keys are an error.
