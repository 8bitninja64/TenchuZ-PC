# Example animation pack manifests

Manifests of the Tenchu Z animation pack format (`tzanim`, version 1). The specification is
[docs/ANIMATION_PACKS.md](../../docs/ANIMATION_PACKS.md); the schema is
[docs/schemas/tzanim-1.schema.json](../../docs/schemas/tzanim-1.schema.json).

| Folder | Shows |
|---|---|
| `minimal/` | the smallest useful pack: one new attacker clip for the rear kill, the victim keeps the original clip |
| `full/` | every optional field: two contexts, several authors, `minRuntime`, `createdWith`, all five event types (`sound`, `blood`, `impact`, `camera`, `dismember`), a tool-specific `x-studio-marker` event and `x-studio` vendor keys at the top level, in a clip and in a variant |

**These are manifests only.** The `clips/` folders do not exist here: clip data (`.m` files) must be
produced by the author's own tool (an editor such as the planned Tenchu Z Assassination Studio, a
Blender exporter, or `tzanim.py clip` from a `tzclip.json`). Example clips are never shipped: the
repository and releases carry no animation data.

## Validating

```
python tools/tzanim.py validate examples/animpacks/full
```

Without clip data the only errors are `clips[i].file: '...' not found in the pack`; every other rule
(manifest fields, ids, roles, contexts, event tracks) is checked. Put your `.m` files in `clips/` and
validate again; with your disc's files the validator also checks the motion count and rest-pose filling:

```
python tools/tzanim.py validate <pack> --player-m <disc>/DATA/MOTION/player.m --player-squ <disc>/DATA/MOTION/PLAYER.squ
python tools/tzanim.py info <pack>
python tools/tzanim.py pack <pack folder> <pack>.zip     # validates, then zips (folder name as top folder)
```

Start a new pack with `python tools/tzanim.py init <folder> --id me.my-pack --name "My pack" --author "Me"`.

## A local test pack from your own disc

```
python tools/tzanim.py example build/animpack_test/local-test-variants --player-m <disc>/DATA/MOTION/player.m --player-squ <disc>/DATA/MOTION/PLAYER.squ
```

builds `local.test-variants`: time-stretched copies of original kill clips (rear kill x1.25, standing
finisher x1.5, door kill x1.2, attacker and victim each, all six in one `clips/variants.m`) with the
attackers' original event blocks. It exercises pack loading, attacker/victim pairing, multi-motion clip
files and fallback in game. **It is game data derived from your disc: keep it local (under `build/`,
which git ignores) and never share it.** Copy the folder into `mods/files/` of Tenchu Z PC to try it.
