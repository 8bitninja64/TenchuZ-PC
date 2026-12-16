# Animation modding and stealth-kill variants

Status (2026-12-16, branch `anim/stealth-kill-expansion`): the motion formats are parsed and written
byte-exact, the rear stealth kill is traced end to end, and a runtime hook can send any motion request to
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
  own events (blood, sounds). The records are not decoded yet.
- All human sets (`player.m` 441 motions, `common.m` 164, `RK.m` 129, ...) use the same 28 bones; animal
  sets (`AC`, `AD`, `AH`, `AN`, `ab`) have other skeletons (AC: 22 bones).
- Loaded sets: name table at `0x82A6ECD8` (64-byte rows: `.M` name, `.SQU` name; row = set slot: 0 COMMON,
  1 PLAYER, 2 RK, 3 RJ, ...). Loader `sub_823AD1E8` (`.m` into a set object at `0x833A2900[slot]`:
  `+4` motion array of 12-byte entries `{u32 frames, f32 length, bone tracks*}`, `+18` bones, `+22`
  count) and `sub_82369620` (`.squ` into `0x82B65958[slot]`). Mission 1 loads slots 0, 1, 2, 3, 7, 8,
  10, 12, 13, 15, 19 and 40.

## How a character picks a motion

Characters (player `*0x82B58A58`, AI list `0x82B57930`) carry:

| Offset | Meaning |
|---|---|
| `+0xE1E` (u16) | stance variant: 0 standing, 1 crouched |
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

## Proof of concept: substitution

`TENCHU_ANIM_SWAP` (developer switch, read at the first motion request) holds rules
`<logical id>=<index>[@<set>]`, comma-separated; `|` lists alternatives. Set defaults to 1 (PLAYER.M).

```
TENCHU_ANIM_SWAP=360=330@1,361=331@1     grab: always the angled grab pair
TENCHU_ANIM_SWAP=384=364@1,385=365@1     finisher: the 372/373 kill instead of the default one
```

- A rule whose clip is not loaded (set not in memory, index past its count) is refused and the original
  clip plays (`[anim] ... is not loaded; original ... kept`).
- Kill-family ids pair automatically: when both the attacker's and the victim's id have rules, the victim
  plays the alternative its attacker chose, whichever asks first (the victim asks first in the trace).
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
2. **Kill contexts:** trace the other attack contexts the game supports (crouched, from above, from the
   front or side, `sub_8233F730` / `sub_82345780` / `sub_822E2450` in the attack decision) and which input
   picks each rear-kill outcome; extend the family table and the pairing rule per context.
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
- `build/live/killtrace.py` (local harness): Mission 1, invisible, teleport behind the nearest guard,
  steer in, attack, optional finisher button (`KT_FINISH=x`), screenshots (`KT_SHOTS=1`), watchpoint
  (`KT_WATCH=<offset>`, `KT_GUARD=1` for the victim).
