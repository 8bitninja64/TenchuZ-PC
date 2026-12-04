# Mods and texture packs

Everything lives in a `mods` folder next to `TenchuZ.ini` (the game folder):

```
mods/
  textures/          texture packs: replacement DDS files, any subfolders
  dump/textures/     textures written by "Dump textures", to make packs from
  files/
    <mod name>/      a file mod: files laid out like the disc (DATA/...)
```

Settings: Esc > Graphics (Texture packs, Reload, Dump textures), or `[mods]` in TenchuZ.ini
(`texture_packs`, `dump_textures`, `file_mods`). Nothing in this folder changes the disc.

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
