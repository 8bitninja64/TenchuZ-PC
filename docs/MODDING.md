# Mods and texture packs

Everything lives in a `mods` folder next to `TenchuZ.ini` (the game folder):

```
mods/
  textures/          texture packs: replacement DDS files, any subfolders
  dump/textures/     textures written by "Dump textures", to make packs from
  files/
    <mod name>/      a file mod: files laid out like the disc (DATA/...)
    <mod name>.zip   a file mod as downloaded (installed into cache/ at the next start)
  cache/             files installed from zip mods (made and removed by the game)
  mods.ini           which mods and parts are switched on (Esc > Mods)
```

Settings: Esc > Mods (file mods: add, switch on and off), Esc > Graphics (Texture packs, Reload,
Dump textures), or `[mods]` in TenchuZ.ini (`texture_packs`, `dump_textures`, `file_mods`). Nothing
in this folder changes the disc.

## Esc > Mods

- **Add mod (.zip)...** opens a file chooser. The zip is copied into `mods/files` and installed
  (see [Zip mods](#zip-mods-as-downloaded)); restart the game to load it.
- **Open mods folder** opens `mods/files`, for mod folders or zips copied by hand (then **Refresh list**).
- **Use mods** switches all file mods off or on.
- Every mod has a switch, and its parts have their own: a mod is split by the game folders it
  changes (Player models, Animations, Weapons, ...), and a zip with several top folders that hold
  game files (for example a main folder and an "Optional" one) lists each folder's parts
  separately. Switching off a part leaves those game files as they are on your disc.
- Changes apply at the next start: the page then shows **Restart now**. The switches are saved in
  `mods/mods.ini`.

## Play as (Esc > Extras)

Esc > Extras > **Play as** replaces your ninja's model with one of the 36 characters in
`DATA/MODEL/BIN/CHAR.bin` on your disc that are built on exactly your ninja's skeleton (same bones,
same bind pose): Rikimaru (two looks), a story character, 11 mission targets, 16 enemies and 6
villagers (`[extras] play_as` in TenchuZ.ini: `EV00` Rikimaru, `EV02`, `EV01`, `TA00`-`TA12`,
`EN00`-`EN16`, `NC00`-`NC05`, except `TA01`, `TA09` and `EN15`; empty = off). How it works:

- The character's mesh is split by the bones each triangle follows into the five part files the
  player model is built from (face, arms, torso, waist, legs) and placed on the player's skeleton,
  so your ninja's animations drive it. Hair and hood get an empty mesh; the sword and scabbard stay.
- The files are made once per character (under a second) into `play_as/<id>/` in the save folder
  (`%APPDATA%\TenchuZRecomp`, Linux `~/.local/share/TenchuZRecomp`) and served in place of the
  player's part files. Your disc, saves and outfit choices are not changed.
- It applies whenever the player model is next loaded: entering the hideout or starting a mission.
- Play as comes before file mods for the player's part files.
- Left out: two mission targets with a different bind pose, one enemy with a different bone set,
  and the animals (another skeleton altogether).
- In multiplayer the other ninjas also look like this character on your screen.

## Texture packs

1. Turn on Esc > Graphics > **Dump textures** and play through the places you want to change.
   Each texture the game loads is saved once to `mods/dump/textures`, named by its content:
   `tex_<width>x<height>_f<format>_<hash>.dds` (for example `tex_512x512_f20_0610a3c3b4fdab4a.dds`).
   Mission 1 from the title screen gives about 720 files (90 MB). Turn it off again afterwards.
2. Edit the ones you want (Paint.NET, GIMP, Photoshop with a DDS plugin, or `texconv`), and put
   them anywhere under `mods/textures`, keeping the name. Text after the name is allowed:
   `tex_512x512_f20_0610a3c3b4fdab4a_hd.dds`.
3. Press **Reload** in Esc > Graphics (or restart). Replacements show at once.

What a replacement may be:
- Larger than the original (2x, 4x...): the game samples it by position, so it maps the same way.
- Any 2D DDS format the graphics card can sample: DXT1/DXT3/DXT5 (BC1-3), BC4, BC5, BC7,
  RGBA8 or BGRA8 (legacy or DX10 header). BC7 gives the best quality for its size.
- With mips or without (missing mips are generated when the game wants them).
- Not cube maps or volume textures. Movie frames (rewritten every frame) are never replaced.

The name is a hash of the texture as the game decoded it, so the same image used in several places
is replaced everywhere, and a pack works on any copy of the game (the disc data is identical). Format
numbers are the Xbox 360 GPU's: f18 DXT1, f19 DXT3, f20 DXT5, f6 RGBA8. If two files in a pack have
the same name, the alphabetically first path wins. Problems (unreadable file, unsupported format) are
logged once in the game's log as `[textures] ...`.

Sharing a pack: share your edited files only. Dumped originals are the game's own artwork.

## File mods

A file mod replaces game files. Put each mod in its own folder under `mods/files`, with the same
paths as on the disc, for example:

```
mods/files/French title/DATA/TEXTURE/ENGLISH/title.xpr
```

replaces `DATA/TEXTURE/ENGLISH/title.xpr` (case does not matter). The game reads the mod's file
instead of the disc's; everything else still comes from the disc. Mods are applied in alphabetical
order of their folder names, so for a file two mods both replace, the later name wins (prefix names
with numbers to set an order). File mods apply at the next start; the log lists each mod and its
file count (`[mods] French title: 1 files`).

### Zip mods (as downloaded)

Most Tenchu Z mods are made for rebuilding the ISO: a zip with game folders such as `MODEL/...`
and `MOTION/...`, often inside a top folder. These need no ISO editing: put the zip itself in
`mods/files` and start the game.

```
mods/files/Tenchu Z Female models and feminine kunoichi motion set V3.zip
```

At the next start the game reads the zip and keeps only what it changes. Each file in it is placed
by its path: the longest end of the path that names a file of your game (with or without `DATA/`
in front) is the file it replaces. Read-me files, pictures and other files that are not game files
are ignored, and files identical to your game's are skipped. The changed files go to
`mods/cache/<zip name>/` and the log says what happened:

```
[mods] Tenchu Z Female models and feminine kunoichi motion set V3.zip: 655 game files, 159 differ from this game (installed in 3.9 s)
```

This happens once per zip; later starts use the cache. Replacing the zip with a new version installs
it again, and deleting the zip deletes its cache. Zips and mod folders share one alphabetical order
(the zip's name without `.zip`). If a zip has the same game file in two top folders (for example an
"optional" folder next to the main one), both are kept as separate parts in Esc > Mods: switch on the
one you want (with both on, the folder listed later wins). Supported: ordinary zip files (stored or deflate), not ZIP64
(over 4 GB), encrypted zips, 7z or RAR.

The disc's files are loose, not packed in archives:

| Folder | Contents |
| --- | --- |
| `DATA/TEXTURE` | 2D artwork and menus per language (`.xpr`, Xbox 360 texture bundles) |
| `DATA/MODEL` | characters, stages and props (`.xpr` textures, DirectX `.X` meshes, `.bgo`, `.bin`) |
| `DATA/SET` | stage object placement (`.set`) |
| `DATA/MOTION` | animations (`.m`, `.squ`) |
| `DATA/CUTSCENE` | in-engine cutscenes (`.k2es`, `.k2ec`, `.xpr`) |
| `DATA/SOUND`, `*.xsb`, `xten.xgs` | XACT wave banks, sound banks and settings |
| `DATA/MOVIE` | movies (`.wmv`) |
| `DATA/*.FXO` | the game's shader effects |

Limits: only files that exist on the disc can be replaced (new files are not listed in folders the
game enumerates). Replacing `.FXO` shaders can break graphics options that recognize the original
shaders (depth of field, bloom). Formats such as `.set` and `.k2es` are undocumented.

For developers: `TENCHU_TRACE=mods` logs every redirected file, `TENCHU_TRACE=textures` every
replaced texture.

## Animations

Animation mods made for ISO rebuilding (for example a replacement `MOTION/player.m`) work as file mods or
zip mods, like any other file. A replacement `.m` may be larger or smaller than the disc's: the game reads
motion files with sizes from its own table, and the runtime corrects that entry for the file it serves.

### Stealth-kill animation packs

A stealth-kill animation pack adds new kill animations next to the game's own; it replaces nothing.
Install it like any other mod: put the folder or the `.zip` in `mods/files` (or use Esc > Mods > Add mod).
It shows on the Mods page as one switch, "Stealth-kill animations: <name>".

Choose how they are used in Options > Game Settings > Recomp Settings > Mods > **Kill Animations**, or
Esc > Mods > **Stealth-kill animations** (restart to apply):

| Choice | What you see |
|---|---|
| Original Only | the game's own kills, exactly as on the disc |
| Original and Packs (default) | each kill picks at random between the original and the installed variants |
| Packs Only | the installed variants wherever a pack has one; the original elsewhere |

Packs need **Use mods** on, like every file mod. A pack with an error is refused as a whole and the game plays its
own kills: the reason is in `TenchuZ.log` as `[animpack] <mod>: refused: ...` (errors in `tzanim.json` also
show on the Mods page). Packs never change your disc or your saves: the combined animation file is built in your user folder
(`anim_sets/`) and served to the game in place of the disc's copy.

**Shadow Cuts** is a ready-made pack to try: two new kills (a throat cut from behind, crouching; a collarbone
stab finished on the ground, crouching in front). Download `Shadow-Cuts.zip` from the release page (or zip
`examples/animpacks/shadow-cuts` yourself) and add it like any mod. It is original work (CC-BY-4.0) and holds no
game data.

Making packs: [ANIMATION_PACKS.md](ANIMATION_PACKS.md) is the format, `tools/tzanim.py` checks and zips
packs, and `tools/blender/` imports and exports clips in Blender
([ASSASSINATION_STUDIO.md](ASSASSINATION_STUDIO.md)). [ANIMATION_MODDING.md](ANIMATION_MODDING.md) has the
motion formats and how the game picks a motion.
