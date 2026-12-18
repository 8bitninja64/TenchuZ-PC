# Animation modding and stealth-kill variants

Status (2026-12-16, branch `anim/stealth-kill-expansion`): the motion formats are parsed and written
byte-exact, the standing kill (rear, front, side, hold outcomes) and the crouched kills (rear, front, both
sides) are traced end to end, and a runtime hook can send any motion request to
another clip without touching the disc. Verified in Mission 1: the rear kill's grab and finisher swapped
for other clips of the same family; several finishers offered as alternatives (attacker and victim stay
paired); and **new clips** (not on the disc) added to the player's motion set and played as the finisher,
with every original motion unchanged. Packs, a Blender pipeline and menu options are not built yet (see
[Plan](#plan)).

Everything here was recovered from the game's own code and from runtime traces of the recompiled build.
Addresses are guest addresses in `default.xex` (Tenchu Z, disc USA/Europe). No game data is in the
repository: the tools read your own disc.

## Motion files

`DATA/MOTION/<set>.m` and `<set>.squ`, big endian. `tools/tz_motion.py` reads, lists, diffs, exports one
motion to JSON and rewrites them byte-exact (`roundtrip` checked on player.m, common.m, RK.m and AC.m).

```
.m    char[4] "mOT\0"; u16 motionCount; u16 boneCount
      per motion: f32 length (ticks, 160 per frame); u32 frames
        per bone: u16 rotKeys; u16 posKeys
                  rotKeys x { f32 t; f32 x, y, z, w }    rotation quaternion
                  posKeys x { f32 t; f32 x, y, z }       translation
.squ  u32 offset per motion (0 = no events), 0xFFFFFFFF ends the table;
      each block: 32-byte header, records (variable length by type), 0xFFFFFFFF
```

- **Runtime ids are reversed.** The parser `sub_823AB8F0` fills its motion array from the last slot down,
  so the game's motion number (what characters store and what every table holds) is
  `runtime id = motionCount - 1 - position in the .m file`. Verified: the runtime array entry for id 328
  holds 30 frames / 4800 ticks = file position 112. `tz_motion.py` prints both; "id" means runtime id.
- **`.squ` is indexed by runtime id** (not file position): the event lookup `sub_82367AE8(out, set, index)`
  reads `squ[set][index]` with the playing clip's index (`+0xE24`). A substituted clip therefore fires its
  own events (blood, sounds). Records: see "Event records" below.
- All human sets (`player.m` 441 motions, `common.m` 164, `RK.m` 129, ...) use the same 28 bones; animal
  sets (`AC`, `AD`, `AH`, `AN`, `ab`) have other skeletons (AC: 22 bones).
- Loaded sets: name table at `0x82A6ECD8` (64-byte rows: `.M` name, `.SQU` name; row = set slot: 0 COMMON,
  1 PLAYER, 2 RK, 3 RJ, ...). Loader `sub_823AD1E8` (`.m` into a set object at `0x833A2900[slot]`:
  `+4` motion array of 12-byte entries `{u32 frames, f32 length, bone tracks*}`, `+18` bones, `+22`
  count) and `sub_82369620` (`.squ` into `0x82B65958[slot]`). Mission 1 loads slots 0, 1, 2, 3, 7, 8,
  10, 12, 13, 15, 19 and 40.
- **`.m` sizes come from a table, not the file** (2026-12-17). `sub_823AD1E8` opens the file, takes the
  size from `0x82A716D0[slot]` (u32 per slot, the disc file sizes: COMMON 0x326230, PLAYER 0x914BA0, RK
  0x34BE5C, ...), allocates exactly that and reads that much. A larger `.m` (packs merged into
  player.m, or a file mod) was cut short: the parser then walked past the buffer for the last motion in
  the file (runtime id 0). The runtime now writes the served file's size into the slot that holds the
  disc size when it serves a `.m` of another size (`imports_io.cpp` fitMotionSizeTable, logged
  `[mods] ... motion size table slot N updated`). `.squ` files are read at their real size.

## Event records (2026-12-18)

The event walker is `sub_82367BE0(chara, cursor)`, called every frame through `sub_822CB4C8` (cursor at
`chara+0x10B0`: block pointer, record pointer; `sub_82367AE8` sets it when a clip starts; `+0x10B8` holds the
last frame handled). It reads records while their frame is at most the clip's current frame:
`u16 frame, u16 type, data`, and a record with frame `0xFFFF` ends the block (the disc writes `ffffffff`,
then zero padding). Type is a 36-way switch (jump table `0x82367D70`); the record length depends on the type:

| Types | Length |
|---|---|
| 1-5, 8-13, 15, 16, 22, 25, 26, 28-35 | 8 |
| 0, 7, 19, 21, 27 | 12 |
| 18, 20, 23, 24 | 16 |
| 6, 14 | 40 |
| 17 | 44 |

That table parses 317 of PLAYER.squ's 320 blocks and most blocks of the other sets; the few failures sit
in rare types whose length may vary (14 at least). An unknown type is skipped with the last step used,
so never write one.

Known types:
- **0** (12): `u32 condition` (-1 = always), `u16 set`, `u16 clear`: bits in `chara+0x10C4` (the chain
  window is bit 0x1; victim clip 146 sets it at frame 60).
- **4** (8): `u32 n`, plays entry `n` of the sound table at `0x820242E8` (u16 ids) at the character
  (`sub_8228AD60`). Attacker clips 145/149 use 25 and 23; victim clip 146 uses 52 at frame 55.
- **10** (8): `u8 mode`, `u8 volume index`, `u16 value`: a voice; mode 1 places it at bone `value`
  (`sub_8237E860`), mode 0 plays voice `value` (`sub_82380C68`).
- **26** (8): `u16 kind`: starts the character's effect `kind` (`sub_822CB9B8(chara, kind, 0)`, its
  per-character table at `chara+0x110C`) at its point 23 (`sub_822CC0D0`). The kill clips' blood: 44 (victim
  146 frame 39, the throat spray) and 43 (victim 150 frame 52). Fires only within 8 frames of its frame.
- 3, 8, 12 and 29 handle weapon hits, positional sounds and grabs (not decoded further).

Animation packs turn their `blood` and `sound` events into type 26 and type 4 records
(`animpacks::mergeEvents`, docs/ANIMATION_PACKS.md section 6). `TENCHU_TRACE=anim` logs every
`sub_822CB9B8` call as `effect <kind> (clip <index>@<set>)` (a pass-through override).

## How a character picks a motion

Characters (player `*0x82B58A58`, AI list `0x82B57930`) carry:

| Offset | Meaning |
|---|---|
| `+0xE1E` (u16) | stance variant: 0 sword sheathed, 1 sword drawn (B); called "crouched" below, see the correction in Kill contexts |
| `+0xE24` / `+0xE28` | requested clip: runtime index / set slot |
| `+0xE2C` / `+0xE30` | applied clip (the animation update copies the request here) |
| `+0xE34` | requested **logical** id |
| `+0xE40` (f32) | blend length in frames |
| `+0x1220` / `+0x1224` | action state / substate |
| `+0x1240` | remap table pointer (player `0x829D4D58`, guards `0x829D61F8`; 660 ids) |

1. State handlers ask for a **logical** id through `sub_822CBAF8(chara, id, blend, flag)` or its twin
   `sub_822CBA98` (victims).
2. Both look up `table[(id * 2 + stance) * 4]` = `{u16 index, u16 set}`.
3. Both call **`sub_822CAA80(chara, index, set, logical id, blend, flag)`**, which stores the request.
4. The per-character animation update `sub_823425A8` starts the clip when the request differs from the
   applied one (`sub_823AF0C8`), and looks up the clip's `.squ` events.

`sub_822CAA80` sees the logical id *and* the resolved clip of every request, for every character. That is
where substitution happens (`runtime/kernel/anim_variants.cpp`).

## The rear stealth kill

Traced with `TENCHU_TRACE=anim` and hardware watchpoints (`watchw`) on the request fields, Mission 1,
three runs each (`build/live/killtrace.py`, local).

| Step | Code | Attacker logical → clip | Victim logical → clip | Length |
|---|---|---|---|---|
| Attack pressed behind an unaware guard | `sub_8235ECD8` (attack input `+0x10FC` bit 0x4000, standing) calls `sub_82355FA0` | | | |
| Kill allowed? | `sub_82355FA0`: needs `+0x1530` bit 0x80 and a target id at `+0x1510`; enters state 121; target to `+0x10EC`; facing comparison → `+0x152C` | | | |
| Victim handed over | `sub_822F2038(victim, player)` → victim state 122 (`sub_823023F0`) | | | |
| Grab | state handler `sub_823564F0` (substates `+0x1224`, 51-case table) | 360 → 328 (facing the same way) or 358 → 330 | 361 → 329 or 359 → 331 | 30 or 41 frames |
| Hold (loops until input) | | 356 → 403 (moving: 362 → 379) | 357 → 404 (363 → 380) | 54 (33) frames |
| Attack pressed: finisher | | 384 → 362 | 385 → 363 | 119 / 135 frames |
| Death | victim life 0, state 48/5, later 169/1 (body) | | | |
| Back to play | | 0 → 244 (crouched idle) | | |

The kill state ends when the attacker's clip ends: finisher to idle took 4.13 s in all three runs
(119 frames at 30 fps + a 5-frame blend). Other outcomes of the same handler (chosen by flags at
`+0x10F8`) are the pairs 364/365, 366/367, 368/369, 370/371, 372/373, 374/375, 376/377, 378/379,
380/381, 382/383 and 386/387 (clips below). Which input or situation picks each is not traced yet.

Even ids are the attacker, the next odd id the victim. The two sides need not have the same length
(the default finisher is 119 frames for the attacker and 135 for the victim).

### Rear-kill family (player.m, runtime ids)

| Logical | Clip | Frames | Logical | Clip | Frames |
|---|---|---|---|---|---|
| 356 hold | 403 | 54 | 357 | 404 | 54 |
| 358 grab (angled) | 330 | 41 | 359 | 331 | 41 |
| 360 grab | 328 | 30 | 361 | 329 | 30 |
| 362 hold, moving | 379 | 33 | 363 | 380 | 33 |
| 364 | 304 | 20 | 365 | 305 | 20 |
| 366 | 306 | 20 | 367 | 307 | 20 |
| 368 | 405 | 78 | 369 | 406 | 78 |
| 370 | 283 | 57 | 371 | 284 | 73 |
| 372 | 364 | 138 | 373 | 365 | 132 |
| 374 | 302 | 32 | 375 | 303 | 32 |
| 376 | 300 | 32 | 377 | 301 | 32 |
| 378 | 401 | 84 | 379 | 402 | 84 |
| 380 | 360 | 90 | 381 | 361 | 75 |
| 382 | 279 | 80 | 383 | 280 | 90 |
| 384 finisher (attack) | 362 | 119 | 385 | 363 | 135 |
| 386 | 281 | 49 | 387 | 282 | 67 |

Standing and crouched entries are the same for this family. Other families that look synchronized (ids
requested by one handler in pairs or triples, e.g. 452/453, 472/473, 586-588) are candidates for the other
kill contexts; they need the same trace before they are used.

## Kill contexts: crouched, front, side (2026-12-16)

Read from the code by four readers, each checked by an independent second reader, then confirmed in game
(table below). Buttons: X attack, B draws/sheathes the sword, RB crouches.

**Naming correction (from the player, after these tests).** B draws the sword; it does not crouch (RB
does). Everything called "crouched" in this section and its tables is the **sword-drawn** stance
(`+0xE1E` = 1, `+0x1530` bit 0x10), and "standing" is sword sheathed. The functions, states and ids are
unchanged; only the label was wrong. Kill kinds 0-12 are the sword-drawn kills.

**Where the attack goes.** The attack decision `sub_8235ECD8` (at `0x82360780`) ORs `+0x1530` bit `0x10`
(crouched) or `0x80` (standing) and runs the per-frame target finder `sub_82341970`, then on attack
(`+0x10FC` bit `0x4000`):

- standing: `sub_822E2450` first (**sliding doors**, not a kill: states 43/44; test kills away from
  doors), then the standing kill `sub_82355FA0` (state 121, above);
- crouched: the crouched kill launcher `sub_8233F730`, then `sub_82345780` (a stab on an enemy already
  lying down: state 21, logical 190, no victim motion), else a plain crouched attack (states 16/18/20).

**Standing kill direction.** `sub_82355FA0` compares headings only: `+0x152C = |wrap(victim yaw -
player yaw)| <= 90 deg ? 1 : 0`. 1 (behind) grabs with 360/361, 0 (front or side) with 358/359; the rest
of the kill (hold, finisher, outcomes) is the same state 121. The finder `sub_823560B0` wants the guard
in the player's front half, within 200 units, a clear line at the guard's height + 120.

**Crouched kill kinds.** The finder `sub_82290C30` keeps the nearest valid guard (standing, AI state
>= 3, so even an alerted guard qualifies) within 200 units with a clear ray, and stores a **kind** in
`+0x152C` from the angle of the player around the guard (`a = guard +0x148C[player index] - (guard yaw
+ pi)`): rear within 60 deg, front beyond 120 deg, sides between. The launcher sets the attacker's state
from `0x82A16F90[kind]` and hands the guard over with `sub_822F1F88(victim, player, kind, perfect)`;
the guard's update (`sub_822F2988` -> `sub_822EEA08`) then plays `0x82A15008[kind]` (victim motion =
attacker motion + 1), sets life 0 and goes to state 169.

| Kind | When | Attacker state / handler | Logical (attacker / victim) | Clips | Frames |
|---|---|---|---|---|---|
| 0 | in front of the guard (> 120 deg) | 63 / `sub_82346C10` (faces the guard) | 324 / 325 | 149 / 150 | 156 / 151 |
| 1 | behind (< 60 deg) | 25 / `sub_82346A80` (guard's heading) | 326 / 327 | 145 / 146 | 127 / 145 |
| 2 | side, angle >= 0 | 65 / `sub_82346E08` | 328 / 329 | 153 / 154 | 139 / 134 |
| 3 | side, angle < 0 | 67 / `sub_82346FF8` | 330 / 331 | 155 / 156 | 105 / 85 |
| 4 | standing (not airborne) 10-150 units above or below, clear ray, no facing test | 75 / `sub_82344EB8` | 332 (then 54) / 333 | 147 / 148 | 148 / 164 |
| 5 | crouched with RB (mode bit 0x10000), any angle | 71 / `sub_82347380` | 336 / 337 | 157 / 158 | 159 / 139 |
| 6 | falling onto the guard (mode bit 0x2000000) | 69 | 334 / 335 | 151 / 152 | 172 / 172 |
| 7, 8 | wall hug sliding (mode bit 0x20000, `+0xE34` 118 / 121) | 78, 79 | 342 / 343, 344 / 345 | | |
| 9-12 | chain during a kill (mode bit 0x40, cycles) | 77 | 348-355 | | |
| 13-15 | the standing kill's hand-overs | 121 | 372/373, 380/381, 384/385 | | |

The **mode bits are a 64-bit word at `+0x1230`**: every test reads it with `ld` and masks the low half,
so the bits above live in the big-endian u32 at **`+0x1234`** (peek two words, use the second). The
finder tests them in this order and each set bit takes its own path: 0x20000 (kinds 7/8), 0x80000
(kind 16), 0x4000 (kind 17), 0x40 (chain), 0x2000000 (kind 6), then the normal loop where 0x10000 turns
every angle kind into kind 5. Kinds 16-19 (`sub_822F2118`, state 73 for 18/19) are not traced yet.
See "Other kill kinds" below. Every kill id from 324 to 387 is an attacker/victim pair (even/odd),
which the substitution hook uses for pairing.

**Standing hold outcomes.** During the standing kill's hold (substate 2), `sub_823564F0` reads the
pressed-buttons word `+0x10F8` (same bits as the pad): X `0x4000` finisher 384/385; Y `0x8000` 364; B
`0x2000` 386 (release); A `0x1000` 374 (needs two clearance rays) -> 368 -> a second hold with its own
outcomes (366, 370, 372/373); RB `0x200` 376 -> 378 -> a third hold (382, 380/381). Moving the stick
drags the victim (362/363). See the in-game results below.

### In-game results (Mission 1, 2026-12-16)

`build/live/killtrace.py` with `KT_PLACE=1`: cheats invisible + silent + infinite health, wait until the
first guard stops at a patrol point (state 0), teleport the player 70 units from it in a direction taken
from the guard's heading (characters face **yaw + pi**: guard yaw -3.138 walked toward +z), turn the
player toward it, press X. `build/live/killmatrix.sh` runs the matrix; three runs per cell.

| Approach | Sword drawn (B) | Sword sheathed |
|---|---|---|
| Behind | state 25, 326 -> 145 / 327 -> 146, 4.24-4.49 s | grab 360 / 361, hold, X finisher 384 / 385 |
| In front | state 63, 324 -> 149 / 325 -> 150, 5.18-5.27 s | grab **358 / 359**, then the same hold and finisher |
| Left side | state 67, 330 -> 155 / 331 -> 156, 3.50-3.71 s | grab 358 / 359 |
| Right side | state 65, 328 -> 153 / 329 -> 154 | grab 360 (2 runs), the 90 deg boundary of the heading test |

Every one of the 24 runs killed the guard (life 0; state 48/5, then 169/1) and gave control back
(player state 0). The crouched kills play one clip per side and end when the attacker's clip ends
(durations = clip frames at 30 fps). In the crouched kills the **victim's request comes first** (the
guard's update plays it), unlike the standing finisher.

Standing hold, buttons pressed 2 s into the hold (two runs each, same results both times):

| Button | Outcome (attacker / victim, clips) | Guard |
|---|---|---|
| X | finisher 384 / 385 (362 / 363) | dies |
| Y | 364 / 365 (304 / 305, 20 frames), then free | lives, walks on |
| B | 386 / 387 (281 / 282) | lives (left in victim substate 51) |
| RB, then X | 376 / 377 (300 / 301) -> second hold 378 / 379 (401 / 402) -> X: 380 / 381 (360 / 361) | dies (kill 10.2 s) |
| A | in open ground only a drag (362 / 363) and back to the hold: 374 needs its two clearance rays (likely a wall) | lives |

**Drop kill from above (kind 6, state 69).** Found by the player in Mission 1: sword drawn (B), jump
off a roof edge above a guard, press X while falling. The game sets kind 6 when the player falls onto a
guard (the `+0x1234` 0x2000000 bit is set only for an instant, so the finder's snapshot shows it rarely).
Requests: guard 335 -> clip 152 first, then player state 69 / 334 -> clip 151 (172 frames, 5.7 s to
control). Reproduced by the harness: `KT_DRAW=b KT_PIN=1 KT_PLACE=1 KT_HEIGHT=250|400 KT_BACK=30
KT_APPROACH=rear KT_PRESSES=20` (draw the sword, pin the guard, teleport 250 or 400 units above and 30
behind it, press X every 80 ms): both heights gave state 69, 335/334, guard dead, player back to idle.
Without the sword drawn the same drop lands in a standing grab (state 121) instead. Recordings of the
player's own drops (`build/live/record_spot.py`, F8 snapshots + a 1.5 s trail): the roof stood about
500 units above the guard.

### Other kill kinds (read from the code, 2026-12-16)

Four readers, each checked by a second one against the disassembly (constants from the image, event
windows decoded from PLAYER.squ). Only kinds 5 and 6 are confirmed in game so far.

**Common gates.** The finder runs only with the sword drawn (`+0x1530` bit 0x10, set by the states
when `+0xE1E` = 1). Valid guards (`sub_8228F300`): alive, `+0xD44` bit 0x200 clear (a victim gets
0x280), guard `+0xE1E` = 0 (weapon not drawn), AI `+0x1420` >= 3, state < 70, not type 0x2103, mode
bits 0x1010C0 (and high 0x2) clear. Distance = full 3D within 200 units; the nearest guard wins.
If `|dy|` (on `+0x74`) < 10 the angle kinds apply, 10-150 gives kind 4, more gives nothing.

**Kind 5, crouched (in game: four kills by the player, all from behind, 150-170 units).** RB held
puts the player in state 6 (crouch idle, logical 37/38), 7/8 (crouch moving, logical 40/41); all
three write mode 0x10000 and leave crouch as soon as RB is released. X then reaches the launcher and
the finder returns kind 5 for any angle (the 0x10000 test comes before the angle math): state 71,
336/337, clips 157/158. With the sword sheathed the same X goes to the standing kill. Inside
forced-crouch volumes (mode high bit 0x10, `sub_82319BC0`: crawl spaces) the finder is skipped. If
the launcher finds nothing, crouch + X is a plain crouched attack (state 18, logical 192). Holding
`+0x10F4` bit 0x400 diverts X to other moves.

**Kind 4, from a ledge.** The player stands (not airborne: an airborne player gets kind 6) 10-150
units above or below the guard within 200 units, clear bone-24 ray, any facing. State 75: the player
snaps to the guard's position, plays 332 (victim 333), falls under gravity, lands with 54. Confirmed by
the harness (`KT_GUARDLIFT=60` / `-60`: the pinned guard 60 units above or below the player on flat
ground, sword drawn, X from 80 units behind): kind 4 both times, guard 333 then player state 75 / 332
(clip 147), landing 54 about 5.1 s later, guard dead, control back after 5.4 s. In normal play this is
a guard on a step, porch, slope or wall top 10-150 units higher or lower; the game has no separate name
for it.

**Kinds 7/8, wall hug.** LS click (`+0x10F8` bit 0x40) next to a vertical wall enters state 31 (wall
hug, `sub_8234FF08`), which writes mode 0x20000; RB in the hug crouches (start motions 129/131). While
sliding (sub-mode `+0x1128` 10/11/29/30, loop motion `+0xE34` 118 or 121; the start motions do not
count) with the sword drawn and LB released, X looks for a guard within 100 units of Q = player + 80 *
dir(yaw) + 100 * dir(yaw + pi/2) for 118 (kind 7) or yaw - pi/2 for 121 (kind 8), dir(a) = (sin a, cos
a), within 30 in height, clear ray from beside the player: the guard just around the corner ahead.
States 78/79, attacker 342/344 (victims 343/345 by the pair rule). The kill does not depend on RB.

**Kinds 9-12, chain.** Every kill handler writes mode 0xC0 (0x40 = in a kill) and runs the chain check
`sub_82344C70` each frame. The clip's PLAYER.squ events set `+0x10C4` bits: 0x1 = chain window, 0x2 =
lockout (X pressed then cancels the chain for this kill), 0x20 = cancel window (RB held ends the kill
into crouch state 6, A jumps). In the window X launches on another valid guard within 400 units and
100 in height (clear ray, any facing; the last one in the list wins): state 77, attacker
348 -> 350 -> 352 -> 354 -> 348 (`+0x1508`, kept for the whole mission), victims 349-355, clips 137-144.
Chains can continue from a chain.

| Clip | Kill | Lockout 0x2 from | Chain window 0x1 | Cancel 0x20 from |
|---|---|---|---|---|
| 145 | kind 1 rear | none | f39-49 | f61 |
| 149 | kind 0 front | f20 | f52-60 | f75 |
| 153 | kind 2 side | f20 | f86-96 | f110 |
| 155 | kind 3 side | f20 | f46-56 | f70 |
| 147 | kind 4 | none | f45-55 | none |
| 157 | kind 5 crouched | f20 | f53-63 | f85 |
| 151 | kind 6 drop | none | f21-31 | f95 |
| 137 / 139 / 141 / 143 | chain 348 / 350 / 352 / 354 | f10 / f8 / f4 / none | f20-31 / f18-29 / f18-28 / f14-24 | none |

**In game, training stage (the player, 2026-12-16).** Recorded with `build/live/record_spot.py` (cheats,
pinned guards, F8 snapshot before each kill); the training stage has a guard per exercise, which makes
it the easiest place to test kills.

| Kill | Situation at F8 | Requests (attacker / victim, clips) |
|---|---|---|
| Kind 5 crouched | RB held, sword drawn, state 6; guard 94-149 units away at 89, 123, 156 and 160 deg from its facing (side, rear-side, rear) | state 71, 336 / 337 (157 / 158), victim first |
| Kind 16 hanging | hanging from a ledge (state 32/5, mode 0x2080000: 0x80000 = hanging), guard standing 221 units ABOVE on the ledge, 100-110 units away (two kills) | player state 32/60, 346 / 347 (131 / 132), victim state 80 |
| Kind 7 wall corner | wall hug (state 31/2, mode 0x20000), sword drawn, guard 182 units away around the corner | state 78, 342 / 343 (133 / 134) |
| Chain x2 | rear kill (kind 1), then X during the kill on two more guards | 326 / 327 (145 / 146) -> state 77 348 / 349 (137 / 138) -> 350 / 351 (139 / 140) |
| Standing hold | sword sheathed, grab from behind then B; and grab from the front, drag, RB, X | 360 -> 356 -> 362 -> 386 / 387; 358 -> 356 -> 362 -> 376 -> 378 -> 380 / 381 |

Second session (same stage, guards held with `pinchar`, which releases each guard on the frame it
becomes a victim): both hanging kills now looked right to the player (the plain `pin` had held the
guard in place during the pull-down); a triple chain 326 -> 348 -> 350 -> 352 followed the cycle; Y in
the standing hold played only the victim's 365 (no attacker 364), unlike the earlier scripted runs.

Kind 16 is the kill from a ledge hang: the guard above is pulled down (the finder's 0x80000 branch).
Kind 17 (mode bit 0x4000), 18/19 (a type-0x10000000 object in the way) and 4 (standing on a ledge)
were not reached yet.

**Kinds 16-19 (second code reading, checked by second readers).** The launcher hands these victims over
with `sub_822F2118(victim, player, type, perfect)` instead of `sub_822F1F88`; the victim's state comes from
`sub_822EFE68` (table 0x822EFFE4: 8 -> 80, 9 -> 81, 11/12 -> 74). The game has no other stealth-kill
path: every other `sub_822F2118` / `sub_822F20A8` / `sub_822F2208` hand-over is a throw, stun, carry or
enemy grab, and the kill grading `sub_822D5D90` lists exactly the victim ids of the kinds here (plus 389).

- **Kind 16, ledge hang** (in game, see the table above). Player state 32 (`sub_823535D8`, mode 0x80000)
  with the sword drawn; the guard within 40 in height of the ledge point `+0xF4` and within 100 of the
  point 30 units forward onto the ledge, clear ray; X pressed. Player 346 then 75 (or 96) and keeps
  hanging; guard state 80 (`sub_822FDB38`): pulled to the player, 347, falls, 615 on landing, state 48.
- **Kind 17, ceiling hang.** Needs skill 15 (level byte `+0x14F7`, set at spawn by `sub_8233EDF8`;
  hang time by level 1/2/3: drop at 300/900/2700 timer units, a warning rumble from 200/600/2400).
  Hold RB and jump into a ceiling within 80 units above the chest (or grapple to it, state 35): state
  101 (`sub_82355208`), mode 0x02004000, 441 then the hang loop 442, the sword is sheathed. X with a
  guard 200-500 below and within 100 sideways (clear ray, last match in the AI list wins): the player
  plays 388 (clip 162) and keeps hanging; guard state 81 (`sub_822FDD38`): pulled up to the player, 389
  (clip 164), falls, 615, dead. Releasing RB drops the player (448).
  **Confirmed in game (training stage, 2026-12-16)**, with the skill byte poked to 3 (no menu unlock needed:
  only the hang entry reads it): RB + jump into a ceiling 441 -> 442, shimmy 443/445, kind 17 with the guard
  379 below, X: player 388 (state 101/30), guard state 81 389 at the same moment, 615 four seconds later,
  no more requests (dead); the player went back to 442 and dropped with 448 on releasing RB.
- **Kinds 18/19, through a sliding door.** Type 0x10000000 objects are sliding-door leaves (door search
  `sub_822EA520`, doorway registry `*0x82B65740`: two arrays of 32-byte doorway points, one per axis).
  Sword drawn, guard within 200 at the same height (|dy| < 10), and the line between the chests (bone 24)
  first hits a closed, idle door leaf (not moving, door flag 0x08 clear) while the player faces the door
  square-on (yaw bands of 60 degrees per axis). 19 when leaf B is nearer the stand point, else 18; same
  animations. Player state 73 (`sub_82346858`): opens the door leaves, snaps to the doorway, plays 340
  (clip 159), no chain. Guard state 74 (`sub_82304598`): placed behind the leaf facing the door, pushed
  away, 339 (clip 161), falls, dead. An open or moving door gives the ordinary kinds instead.
  **Kind 19 confirmed in game (training stage, 2026-12-16, guards free):** sword drawn, at a closed sliding
  door with the guard behind it: player state 73 340 and guard state 74 339 in the same frame, the player back
  in idle 3.6 s later, no further guard requests (dead). Kind 18 confirmed the same way at the other half of
  the same doorway (player z -2223 against -2359 for kind 19): identical 340/339, only the leaf differs.
  The ceiling kill (kind 17) was repeated in that session with the same result.
- **Kind 8, wall hug** (mirror of the confirmed kind 7): slide the other way (loop motion 121, = 118 + 3);
  guard near player + 80 * dir(yaw) + 100 * dir(yaw - pi/2); no door may be found beside the wall; state
  79, 344 / 345 (clips 135 / 136).
  **Confirmed in game twice (training stage, 2026-12-16):** wall hug (state 31) sliding in the loop 121, X:
  player state 79 344 and the guard 345 in the same frame (the training guards keep their own patrol state
  172 while the kill takes their motion), no further guard requests (dead), the player back on the wall
  (state 31, 114) 6.4 s later. With this every kill kind the finder returns has been seen in game except the
  fourth chain step (kind 12, 354/355): chains so far ran 348 -> 350 -> 352.

**Perfect kills.** `+0x1530` bit 0x4, passed to the victim (`sub_822F1F88` 4th argument): set by every
chain, and by the timing meter `+0x1518` (phase +0x1520 random per target, amplitude by difficulty
1.35 / 1.25 / 1.15) when it touches 0; sound 70 plays on that frame. Effect: victim mode 0xE0 instead
of 0xC0 and the kill's grade in `sub_822D5D90` (perfect, chain, normal); the animation is the same.

Not reached yet: the kill from above/below at 10-150 units (kind 4: a low ledge), the
player-mode kinds 5-12, the chained crouched kill (`sub_82344C70`: attack again while the clip's event
flag `+0x10C4` bit 0 is set), the "perfect" variant (`+0x1530` bit 0x04 from the meter `+0x1518`).

## Proof of concept: substitution

`TENCHU_ANIM_SWAP` (developer switch, read at the first motion request) holds rules
`<logical id>=<index>[@<set>]`, comma-separated; `|` lists alternatives. Set defaults to 1 (PLAYER.M).

```
TENCHU_ANIM_SWAP=360=330@1,361=331@1     grab: always the angled grab pair
TENCHU_ANIM_SWAP=384=364@1,385=365@1     finisher: the 372/373 kill instead of the default one
```

- A rule whose clip is not loaded (set not in memory, index past its count) is refused and the original
  clip plays (`[anim] ... is not loaded; original ... kept`).
- Kill-family ids (324-387, every kill) pair automatically: when both the attacker's and the victim's id
  have rules, whichever side asks first picks and its partner's next request takes the same choice (the
  victim asks first in grabs and crouched kills, the attacker in the standing finisher). The first
  version let the attacker overwrite a victim's choice: the crouched kill then split its pair (found in
  game, fixed, covered by `tools/test_anim_variants.cpp`).
- Every substitution is logged; `TENCHU_TRACE=anim` logs every request with a timestamp, state, stance,
  logical id, clip, blend and flag.

Verified in Mission 1 (Windows, RTX 3070, three runs each, same route):

| Run | Grab swap 360/361 → 330/331 | Finisher swap 384/385 → 364/365 | Original |
|---|---|---|---|
| Player and victim clips | both substituted | both substituted | — |
| Synchronization | grab and hold played, then finisher | finisher played in step | — |
| Finisher to idle | — | 4.76-4.78 s (138 frames + blend) | 4.13 s |
| Victim | dies (life 0, state 48) | dies | dies |
| Blood / kanji splash | shown | shown (own blood pool) | shown |
| Afterwards | walks 350+ units | walks 350+ units | walks 310-418 units |

Not verified yet: sound timing by ear, the camera across every finisher, a victim that differs from the
first guard of Mission 1, other missions, multiplayer, saving during or after a substituted kill.

### Alternatives

`|` offers several clips for one logical id; listing the original clip keeps it in the pool. Verified
(three runs): `384=362@1|364@1|283@1,385=363@1|365@1|284@1` played 283/284 twice and the original
362/363 once; the victim always got its attacker's partner clip, and every kill completed. The choice
comes from a request counter for now (a seeded random pick is planned). The pair memory is global: two
kills at the same moment (multiplayer) could mix choices; not handled yet.

## New clips (extending a motion set)

Because runtime ids count down from the end of the file, motions **prepended** to a set get new ids above
the existing ones and every original id keeps its clip. `runtime/kernel/anim_sets.cpp` merges an
extension file (same `.m` format, same bones; motion *j* becomes runtime id `count + j`) into the set at
load time and appends its `.squ` entries; the merged pair goes to `<user dir>/anim_sets/` and is served in
place of `DATA/MOTION/player.m` / `PLAYER.squ`. If a file mod replaces the set (the kunoichi motions), the
merge builds on the mod's files. Validation refuses wrong bone counts, truncated files, broken event
tables and more than 65535 motions; the original files are then served.

Developer switch (until packs exist): `TENCHU_ANIM_EXTRA=player:<extension.m>` (events from
`<extension>.squ` beside it, if present). `tz_motion.py derive` makes a test extension from your own
disc's clips, for example the default finisher pair slowed down 1.5x:

```
python tools/tz_motion.py derive game/DATA/MOTION/player.m game/DATA/MOTION/PLAYER.squ build/anim_test/slowkill.m 362*1.5 363*1.5
TENCHU_ANIM_EXTRA=player:<path>/build/anim_test/slowkill.m
TENCHU_ANIM_SWAP=384=441@1,385=442@1
```

Verified (three runs, Mission 1): the log reports `2 extra clips as runtime ids 441-442`, the finisher
plays 441/442 (178 and 202 frames), finisher to idle took 6.11-6.12 s (178 frames at 30 fps + blend; the
original takes 4.13 s), the guard died and the ninja walked on. All 441 original ids in the merged file are
byte-identical to the disc's, and the requests during the run resolved to the same clips as without the
extension. Events are copied from the source clips unchanged (not retimed). Such derived files are game
data: keep them local.

## Compatibility rules (what makes a clip safe to swap in)

| Requirement | Why | Checked by |
|---|---|---|
| Same skeleton (28 human bones) | tracks are per bone index | `tz_motion.py info` |
| Clip in a set the mission loaded | the hook refuses unloaded clips | runtime check |
| Same family slot for both sides | attacker and victim are positioned for each other | pairing rule |
| Length may differ | the kill state waits for the attacker's clip | measured above |
| Events come with the clip | `.squ` is looked up by the clip played | `sub_82367AE8` |
| Damage and death unchanged | decided by the state machine, not the clip | victim state 48 in all runs |

**Stay within the handler family.** Swaps between crouched kills work (the crouched rear kill playing the
side kill's clips 153 / 154: three runs, 4.63 s = 139 frames, guard dead, play resumes). The standing
finisher (362 / 363) played inside the crouched rear kill (state 25) **stalled**: the guard died but the
player stayed in state 25 for good (two of two runs, correctly paired). That handler (`sub_82346A80`)
exits only when the end-of-motion flag (`+0x1238` bit 0x10000000, checked by vtable +1420 =
`sub_8233F9C0`) is raised, which did not happen with the standing clip. A validator for packs must
therefore keep alternatives inside one family (the crouched launcher's kinds, or the standing kill's
outcomes) unless a cross-family pair is verified in game.

A clip from another family (say a normal sword attack in place of a finisher) has not been tried: its root
motion and the victim's would no longer line up.

## The SomberTwilight kunoichi motion set

"Tenchu Z Female models and feminine kunoichi motion set V3" by SomberTwilight (local copy only, never
redistributed) rewrites 29 motions of `player.m` in place (same key layout, new key values) and 17 bytes of
`PLAYER.squ`. In runtime ids the motions are 94, 119, 120, 122, 206, 209-212, 221-224, 233, 234, 236, 244,
271, 298, 327, 346, 354, 355, 397, 398, 407, 409, 410 and 433: idles (409 standing, 244 crouched)
and locomotion clips (e.g. 233, 94). **None of the kill clips is changed**, which is why the mod works everywhere: it
changes what clips look like, not which clip plays. Its `.squ` edits are in entries 228-231 (runtime ids),
not in the motions it re-animated (209-212); the game looks events up by runtime id.

## Plan

Gates: each step lands only after the one before it is verified in game.

1. **Done:** formats, rear-kill trace, substitution hook, PoC (this document).
2. **Kill contexts:** done for crouched rear/front/sides, standing front/side, and the standing hold
   buttons ([Kill contexts](#kill-contexts-crouched-front-side-2026-12-16)); pairing covers 324-387. Still
   open: the kill from above (kind 4), player-mode kinds 5-12, chained and perfect kills.
3. **Variants:** done in principle (`|` alternatives, pairing, original selectable). Still to do: a
   seeded random pick, per-kill pair memory, and limiting choices to the current context.
4. **Packs:** done in principle for new clips (set extension, validated). Still to do: a pack in
   `mods/files/<pack>/` with `animation.ini` (name, author, version, game id 465307D7, rules by logical id)
   plus its extension `.m`/`.squ`, listed and switched by the existing mod manager (it currently keeps
   only game files from zips: packs need it to keep their `animation.ini` and extension files too).
   Packs ship only their own animation data.
5. **Blender:** export the 28-bone rig from the player's own disc (`FC_M_00_00_00.X`, `kernel/xmesh.cpp`),
   import/export clips as glTF; prove an unchanged round trip first, then one original kill. Coordinate
   conversion, bind pose and root motion need checking; tools only, no game-derived files committed.
6. **Options:** Original / Original + custom / Custom only, per-pack switches, in Options > Recomp
   Settings and F1 > Mods, with the mod manager as the backend.
7. **Other Tenchu games:** only after 5 works; their formats and skeletons are unknown (see CLAUDE.md,
   cross-game import shelved 2026-12-07).

## Tools and tests

- `tools/tz_motion.py`: info, list, show, diff, json, roundtrip, squ, derive. `tools/test_tz_motion.py`
  (synthetic data, byte-exact round trip, id mapping, malformed input).
- `tools/test_anim_variants.cpp`: rule parsing, alternatives, pairing, malformed rules.
- `tools/test_anim_sets.cpp`: set merge keeps every original id, new ids follow, event tables rebased,
  malformed input refused (all in `tools/test_regressions.ps1`).
- `build/live/killtrace.py` (local harness): Mission 1, cheats invisible + silent + infinite health,
  teleport behind the nearest guard, steer in, attack; `KT_PLACE=1 KT_WAITIDLE=1 KT_APPROACH=rear|front|
  left|right|<deg>` places the player exactly beside a stopped guard instead; `KT_STANCE=crouch` (B),
  buttons after the attack (`KT_FINISH=rb,w4500,x`), screenshots (`KT_SHOTS=1`), watchpoint
  (`KT_WATCH=<offset>`, `KT_GUARD=1` for the victim), `KT_PROBE=b,ls,...` (which button changes the
  stance). `build/live/killmatrix.sh` runs the direction x stance matrix and the hold buttons.
