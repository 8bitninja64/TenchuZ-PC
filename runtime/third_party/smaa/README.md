# SMAA

Subpixel Morphological Antialiasing (Jimenez et al.), MIT license (`LICENSE.txt`), from
https://github.com/iryoku/smaa at commit `71c806a838bdd7d517df19192a20f0c61b3ca29d`:
`SMAA.hlsl`, `AreaTex.h` and `SearchTex.h` (from `Textures/`) are unchanged.

CMake puts the text of `SMAA.hlsl` into a generated header, so the game needs no shader files.
`runtime/gpu/d3d11/post_effects.cpp` uses it: SMAA 1x, the HIGH preset, color edge detection.
