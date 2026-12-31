# Graphics, animation and game feel audit

Date: 2026-12-30. Audited revision: `main` at `ea019e6`. The audit itself changed no code, setting or dependency.

> **Update, same day.** Roadmap items 1 to 4 are built, off or neutral by default. The tables below describe the state
> before that work. Measurements and limits: [GRAPHICS_ENHANCEMENTS.md](GRAPHICS_ENHANCEMENTS.md).
> **Update, second batch.** Items 5 and 6 are built too, off by default.
> **Update, third batch.** Items 7 (FSR 1) and 8 (SMAA) are built too, off by default. The HUD is not drawn after the
> upscale as section 5 asks; it keeps the bicubic filter instead, so FSR never sharpens it.
> **Update, fourth batch.** Items 9 (haze height, as "Haze Height Falloff") and 10 (caustic cross-fade) are built too, off
> by default. The cross-fade needed one shader, not several.
> **Update, fifth batch.** Item 11: the impact emphasis is built as "Impact Focus", off by default, without touching game
> time. The rim light was tried and dropped; reasons in GRAPHICS_ENHANCEMENTS.md.
> **After the roadmap.** Characters can get relief from their color textures ("Character Detail", off by default).
>
> **Correction on camera shake.** This report took `sub_823E1810` for an impact shake. It only runs while the ninja's
> strength gives out on a ceiling (camera mode 12); fights never shake the original's camera. Item 6 therefore became a
> new, optional shake for fights, off by default, and the ceiling shake stays as it was.
>
> **Correction.** This report first said that 974 of 1015 draws have cut-out edges. That was wrong: they have the alpha
> test switched on, but nearly all are solid surfaces. A recorded mission 1 frame has about 50 real cut-out draws (trees,
> leaves, hair) in two tiles. The weakness is real but smaller than first described.

## How to read this audit

**What was examined.** The host renderer (`runtime/gpu`), the game-side hooks (`runtime/kernel`), the settings and menus
(`runtime/host`), the build and documentation files, the constant tables of all 12 effect files on the disc
(`game/DATA/*.FXO`), the recompiled game code, and shaders recorded in earlier play sessions.

**Evidence levels.**

| Mark | Meaning |
|---|---|
| **S** | Read in this project's source |
| **P** | The game's shader ran in recorded play (its hash is in the recordings) |
| **D** | On the disc or in the executable, but not seen running |
| **N** | From measurements already in the project's notes, not repeated here |

**Limits.**

- The game was not run for this audit. Everything rests on static analysis and older recordings.
- The recordings cover the title, the hideout and mission 1. A shader marked **D** may still run in other missions.
- Visual benefit, cost and difficulty are engineering estimates unless marked **N**.
- Not settled: hitstop, which stages switch on the atmosphere (`bShader_Air`), and the look on Android and Linux
  for each effect.

**Status terms.** "Backend Supported" means that Direct3D 11 could do it but this renderer never does. It is not a
form of "implemented".

---

## 1. Executive summary

1. **The original game already has much of this list.** It ships Gerstner-wave water, planar reflections and
   refraction, normal-mapped worlds, baked light maps, filtered shadow maps, bloom with star glare, depth of field,
   motion blur, wind on trees and cloth, caustics and a damped camera. These need care more than replacement.
2. **The port already adds the enhancements that fit best**: ambient occlusion, experimental indirect light, color
   grading, haze, HDR output, sharpening, stable bloom, light-source strength, projected blood decals and texture
   packs. Nearly all run at one of three points (scene composite, bloom shrink, final blit), which new effects can reuse.
3. **A visible weakness is not on the list: hard cut-out edges.** Trees, leaves and hair (about 50 draws in a mission 1
   frame) use alpha testing, which MSAA does not smooth. Alpha-to-coverage should come first.
4. **The best items from the list are small**: a softer highlight roll-off, shadow quality choices, and strength
   controls for the game's own bloom, depth of field, blur and camera shake.
5. **Physically based rendering and its relatives do not fit.** No shader on the disc has a roughness, metallic or
   subsurface input. The materials were painted for a different lighting model.
6. **Coyote time, hitstop and squash and stretch should be left out.** The first two change gameplay timing. The third
   clashes with the game's realistic motion.
7. **Unused code was found on the disc**: automatic exposure and an interactive grass system. Both appear
   unreachable, and neither is a shortcut to a feature.

**Counts over the 39 techniques:** 19 implemented, 7 partially implemented, 2 backend supported, 10 missing, 1 not
applicable.

**Defaults that already differ from the console.** You asked for original behavior by default. These are existing
exceptions, reported here and not changed:

| Setting | Default | Console |
|---|---|---|
| `[graphics] depth_of_field` | off | on |
| `[extras] enhanced_blood`, `blood_splatter`, `bloody_footprints` | on | not present |
| `[extras]` knocked-out enemies stay down, no ceiling time limit | on | off |
| `[graphics] stable_bloom` | on (only matters above 720p) | not applicable |

A single "Original look and rules" action would cover all of them (roadmap item 2).

---

## 2. Complete feature audit

### 2.1 Assessment table

"All" means Windows, Linux/SteamOS and Android share the code. It does not mean each was tested. Android cost is
always higher: larger maps already struggle on Adreno phones (**N**).

| # | Technique | Status | Origin | Quality | Visual benefit | Performance | Difficulty | Compatibility | Recommendation |
|---|---|---|---|---|---|---|---|---|---|
| | **Lighting and shadows** | | | | | | | | |
| 1 | HDRI lighting | Missing | – | Only static, low-range reflection cubes exist | Low | Medium | Very high | All | **Avoid** |
| 2 | Soft shadows | Implemented | Original | Functional, fixed softness, one light | Medium if improved | Medium | Medium | All | **Improve** |
| 3 | Ambient occlusion | Implemented | Recomp | Functional and optimized; default off | High | Low | Done | All | **Keep** |
| | **Materials and textures** | | | | | | | | |
| 4 | Physically based rendering | Missing | – | – | Low, and off-style | Medium | Very high | All | **Avoid** |
| 5 | Normal mapping | Implemented | Original | Functional on the world; not on characters | High already | None extra | Done | All | **Keep** |
| 6 | Procedural noise | Partially Implemented | Recomp | Functional, limited to blood and dithering | Low | Low | Low | All | **Keep** |
| 7 | Subsurface scattering | Missing | – | Paper-screen silhouettes only | Low | Medium | Very high | All | **Avoid** |
| 8 | Decals | Implemented | Recomp projection; original sprites | Functional and optimized | Medium | Low | Done | All | **Keep** |
| | **Environment and effects** | | | | | | | | |
| 9 | GPU instancing | Backend Supported | – | Never used by the renderer | None directly | Could lower CPU cost | Very high | All | **Avoid** for now |
| 10 | Vertex animation | Implemented | Original | Functional; correct at high frame rates | High already | None extra | Done | All | **Keep** |
| 11 | Gerstner waves | Implemented | Original | Functional; phase corrected by the port | High already | None extra | Done | All | **Keep** |
| 12 | Water caustics | Implemented | Original | Functional; 16-picture loop at 30 Hz | Low to medium | Low | Medium | All | **Keep**, optional cross-fade |
| 13 | Planar reflections | Implemented | Original | Functional; scales with resolution | High already | Already paid | Done | All | **Keep** |
| 14 | GPU particles | Backend Supported | – | The game simulates particles on the CPU | Low | Uncertain | Very high | All, risky on Android | **Avoid** |
| | **Advanced rendering and post** | | | | | | | | |
| 15 | Tone mapping | Partially Implemented | Recomp HDR; unused original code | HDR expansion works; SDR has no curve | Medium | Low | Low | SDR: all. HDR: Windows | **Implement**, optional |
| 16 | Color grading | Implemented | Recomp | Functional and optimized; neutral default | High | Low | Done | All | **Keep**, add presets |
| 17 | Global illumination | Partially Implemented | Original baked; recomp screen-space | Baked complete; screen-space experimental | Medium | Low | High | All | **Keep** experimental |
| 18 | Fresnel rim lighting | Partially Implemented | Original | Water has a Fresnel term; characters a back light | Low to medium | Low | Medium | All | **Avoid** by default, prototype last |
| 19 | Emissive bloom | Implemented | Original; recomp stability fix | Functional; brightness-based, no emissive mask | Medium | Low | Low | All | **Improve** (strength) |
| 20 | Volumetric fog | Missing | – | Scattering and depth haze exist, neither volumetric | Medium | High | High | Desktop only in practice | **Avoid**; improve haze |
| | **Camera** | | | | | | | | |
| 21 | Depth of field | Implemented | Original | Functional; default off in the port | Medium | Low | Low | All | **Improve** (strength) |
| 22 | Camera damping | Implemented | Original | Functional, independent of frame rate | High already | None | Done | All | **Keep** |
| | **Animation and game feel** | | | | | | | | |
| 23 | Squash and stretch | Not Applicable | – | No trace found | Negative | Low | High | All | **Avoid** |
| 24 | Coyote time | Missing | – | No trace found | None | None | High | All | **Avoid** |
| 25 | Hitstop / impact freeze | Missing (static search, unconfirmed) | – | Impact light, blur, shake and rumble exist | Medium feel | None | High | All | **Avoid** a real freeze |
| 26 | Secondary motion | Partially Implemented | Original | Cloth and trees move; characters use authored motion | Medium | Low to medium | Very high | All | **Keep** |
| | **Asset pipeline** | | | | | | | | |
| 27 | AI-generated 3D model support | Missing | – | No importer of any kind | Depends on author | Low | High | Mods: all | **Avoid** as a feature |
| 28 | High-poly and low-poly models | Partially Implemented | Recomp file mods | Replacement works; no automatic detail levels | Medium | Low to medium | High | All | **Improve** documentation |
| 29 | UV mapping | Implemented | Original | Several UV sets and UV scrolling | Already present | None | Done | All | **Keep** |
| 30 | Texture baking | Implemented | Original | Baked light maps; no baking tool in the port | High already | None | Done | All | **Keep** |
| 31 | Roughness maps | Missing | – | Specular power is one value per material | Low | Low | Very high | All | **Avoid** |
| 32 | Metallic maps | Missing | – | Reflection cube per material instead | Low | Low | Very high | All | **Avoid** |
| 33 | Material transparency | Implemented | Original | Works; cut-out edges are hard | **Medium if improved** | Low to medium | Low to medium | All | **Improve first** |
| 34 | Material zones | Implemented | Original | Several materials per model, layer blending | Already present | None | Done | All | **Keep** |
| 35 | Tiled textures | Implemented | Original | Functional; 16x anisotropy added by the port | Already present | Low | Done | All | **Keep** |
| 36 | Wind effects | Implemented | Original | Trees and cloth; the grass system looks unused | Medium already | None extra | Done | All | **Keep** |
| 37 | Water foam | Partially Implemented | Original | Particle sprites and animated layers, no shoreline foam | Low to medium | Low | High | All | **Keep** |
| 38 | Animation physics | Missing | – | Only cloth and tree shaders | Low to medium | Medium | Very high | All | **Avoid** |
| 39 | In-game cinematics | Implemented | Original | Functional; held at 30 fps on purpose | High already | None | High to change | All | **Keep** |

### 2.2 Evidence for each technique

Hashes are the port's own shader identities (FNV-1a over the microcode).

#### Lighting and shadows

**1. HDRI lighting.** `K2XMesh.FXO` has eight pixel shaders with `g_EnvCubeSamp` (s6), for example `E8B2CB66BE163B18`
and `05BFC87BAEBFFCD5` (**P**). They sample a fixed DXT5 cube as a reflection. No effect has an irradiance input,
and diffuse light comes from `g_vAmbient`, one directional light and light maps. Image-based light would be applied on
top of light already painted into those maps.

**2. Soft shadows.** The game renders one 1024x1024 shadow map in two halves; receivers use a 13-tap filter through
`g_ZbufferSamp` (s8) (**P**, **S**). The map scales with internal resolution. Control: `[graphics] character_shadows`.
Character materials have no `g_ZbufferSamp`, so characters cast shadows but do not receive them. Shadows cost an
Intel iGPU about 29 to 22–25 fps (**N**).

**3. Ambient occlusion.** GTAO at half resolution with a depth-aware blur in `runtime/gpu/d3d11/post_effects.cpp`,
applied before the HUD through `substituteCompositeScene` in `xenos_backend.cpp`. Settings: `ambient_occlusion`,
`ao_strength`, `ao_radius`. Cost is about 1% on the test desktop (**N**).

#### Materials and textures

**4. Physically based rendering.** Materials use Blinn-Phong: `g_fSpecularPower`, `g_fSpecularRatio`,
`g_vSpecularColor`, with the diffuse texture's alpha as the specular mask (**P**). All twelve constant tables were
decoded; none contains a roughness, metalness or energy-conservation input.

**5. Normal mapping.** `g_NormalSamp` (s4) appears in most lit `K2XMesh` shaders. `85EE37AF86486514` (**P**) unpacks
the texture, transforms it by tangent, binormal and normal, and lights each pixel with it. **Characters differ.** Their
only shader with a sampler of that name, `6098E9F877C93F6D` (**P**), blends it over the diffuse texture as a color
layer. The name alone would have been misleading. Texture packs can replace world normal maps.

**6. Procedural noise.** Hash and value noise shape pools and splatters in `runtime/gpu/d3d11/blood_decals.cpp`.
`kHdrShader` in `renderer.cpp` uses interleaved gradient noise to hide banding. The game relies on textures.

**7. Subsurface scattering.** Nothing was found. `Shoji.FXO` draws silhouettes on paper screens from a point light
(all four pixel shaders **P**), which fakes light passing through paper.

**8. Decals.** `blood_decals.cpp` reads scene depth and projects pools, splatters and footprints onto surfaces, at
most 64 per batch. Placement: `runtime/gpu/blood_place.h`, `runtime/kernel/blood_splatter.cpp`. Measured 191–193
against 194–195 fps (**N**). The game itself has only ground-aligned particles (`Particle_Gnd`).

#### Environment and effects

**9. GPU instancing.** Every draw in `runtime/gpu` is a plain `Draw`; no instanced, indexed or indirect draw exists
(**S**). The game issues about 1040 draws per frame, and the frame is limited by the CPU: 5.8 ms against about 2 ms on
the GPU (**N**). Merging means proving at run time that the game's draws share all state, and transparency depends on
their order. Cheaper draw submission is the better target.

**10. Vertex animation.** `Tree.FXO` (`TShader_Tex_noLight_VAnim`, **P**) sways with `vSwingVec`. `Cloth.FXO`
(`ClothSim`, **P**) reads an animation texture in the vertex shader with `g_ShakePower`. Characters are skinned on the
GPU with up to four weights. `native_overrides.cpp` keeps timed effects at the right speed at high frame rates.

**11. Gerstner waves.** `Water_MoveVertices` in `water.FXO` sums four waves (`cAmplitude`, `cFrequency`, `cPhase`,
`cDirX`, `cDirY`) (**P**). `WavePhaseStepMidAsmHook` corrects the phase step in `sub_823C30E8` for high frame rates.

**12. Water caustics.** A 16-picture atlas scrolls over nearby walls, driven by `sub_823A0AB0`, which the port holds at
30 Hz. Blending two pictures would smooth it, but needs a second sample in the affected shaders.

**13. Planar reflections.** The scene is drawn again with a clip plane, and the water samples the result by screen
position through `EnvSamp`. `TransSamp` supplies refraction. Both water shaders `8F93875F4B642822` and
`CE104417E6BB11FA` are **P**.

**14. GPU particles.** The game simulates 240 types with 64 slots each on the CPU and draws them through
`Particle.FXO`, with definitions in `DATA/EFFECT/particle.efp`. The renderer uses no compute shaders or unordered
access views, and the translator rejects memory export (`translator.cpp:339`). Particle timing is tied to game events.

#### Advanced rendering and post

**15. Tone mapping.** The composite `7582CB38B8D839B4` (**P**) adds bloom and star glare, then clamps. `SampleLum`
(`sub_8239C148`) and `AdaptLum` (`sub_8239C6D8`) in `hdr.FXO` have no callers or stored pointers, their shaders were
never recorded, and `bShader_TONE` and `g_fMiddleGray` match no shader constant. Automatic exposure is therefore very
likely unused. The port's `kHdrShader` expands highlights for HDR10 on Windows only. **Constraint:** highlights are
already clipped when the port receives the picture, so an SDR curve can soften brightness but not recover detail.

**16. Color grading.** `Grade()` in `renderer.cpp:131` handles white balance, exposure, haze, contrast, saturation and
vibrance on scene pixels only, so the HUD keeps its colors. Presets are in `overlay.cpp` (`kColorPresets`). Cost is
about 0.37 ms at 4K (**N**).

**17. Global illumination.** The world has baked light maps (`g_LightMapSamp`, s7, **P**), which cover static bounced
light. `[graphics] indirect_light` adds screen-space color bleeding on the occlusion pass and is labelled experimental.
It cannot see light from outside the picture. `[color] light_sources` scales lantern and lamp light in the maps.

**18. Fresnel rim lighting.** Water blends reflection by view angle (**P**). Character vertex shaders have a reverse
light (`g_vLightReverseDir`, `g_vLightReverseColor`), which gives a back light without a view-angle term. Added rim
light would make hidden characters stand out, a **stealth readability** risk.

**19. Emissive bloom.** `hdr.FXO` runs `BrightPassFilter` (`g_fHDRlimit`), Gaussian blur, `Bloom` and `Star` (**P**).
Selection is by brightness; no emissive map exists. `[graphics] stable_bloom` stops sparkle above 720p through
`substituteBloomSource`.

**20. Volumetric fog.** Vertex shaders for the world, characters and water compute Rayleigh and Mie scattering (`BRay`,
`BMie`, `ConstG`), gated by `bShader_Air`. The port adds distance haze. Neither marches through a volume or produces
light shafts, and there is no fog density data on the disc.

#### Camera

**21. Depth of field.** The composite blends toward a smaller copy of the scene using `iDofCenter` (c4) and `iDofScale`
(c5) (**P**). `[graphics] depth_of_field` picks a shader variant (`pixelNoDepthOfField`, `xenos_backend.cpp:1958`).
Cutscene data can set it too ("Set DOF").

**22. Camera damping.** `sub_823E1E18` moves eye and target toward their goals by `1 - (1 - f)^steps`
(`sub_823E19A0`), in 16 ms steps, and skips damping on cuts. `sub_823DC650` handles collision and `sub_823E1810`
shake. The port interpolates between steps (`native_overrides.cpp:221`). Changing the damping would change how aiming
and camera-relative movement feel, so it is not only visual.

#### Animation and game feel

**23. Squash and stretch.** No scaling system was identified. Characters use authored skeletal motion in a realistic
style.

**24. Coyote time.** Jump and fall are separate player states (11, 12 and 15), and no grace period was identified.
Adding one would change ledge behavior, level routes and multiplayer agreement.

**25. Hitstop.** The global milliseconds-per-frame value (`0x82B57824`) is written only by `sub_822929D0` and at
start-up, and the damage routine `sub_822D8C20` shows no pause. **This does not rule out a hold inside single
animations**; that needs a frame-by-frame capture of a hit. A global freeze would touch 428 readers of that value,
including AI and timers. Impact is already conveyed by `g_vLightImpact*`, motion blur, sparks, shake and rumble.

**26. Secondary motion.** Cloth and trees move in shaders. No simulated hair, clothing bones or ragdoll were found.

#### Asset pipeline

**27. AI-generated 3D models.** `kernel/xmesh.*` reads and writes the game's binary `.X` files, and file mods can
replace them (`docs/MODDING.md`). There is no glTF, FBX or OBJ import. A generated model would still need cleanup,
skinning to the 57-frame `MD_*` skeleton, valid material references (missing ones hang loading) and clear rights. The
source of a model makes no technical difference to the port.

**28. High-poly and low-poly models.** Replacement meshes load through file mods; 2520 vertices are known to work and no
upper limit was found. No level-of-detail selection was identified or added.

**29. UV mapping.** The shaders use separate diffuse, normal and light map coordinates. `g_fAddUV0` and `g_UVAnim`
scroll them (**P**).

**30. Texture baking.** Light maps are baked on the disc. A baking tool would be an authoring project of its own.

**31. Roughness maps.** None. Specular power is one constant per material. Per-texel gloss would need new textures for
every surface and changes to every lit shader.

**32. Metallic maps.** None. Shiny materials use a reflection cube and specular color.

**33. Material transparency.** Alpha testing, blending and refraction (`g_vRefractFactor`) all exist. The recorded
weakness is alpha testing on trees, leaves and hair, with no alpha-to-coverage in the renderer. (974 of 1015 draws have
the test switched on, but nearly all of those are solid.)

**34. Material zones.** Models carry several materials, and `TShader_Single`, `TShader_Dual` and `TShader_Triple`
blend layers with vertex color.

**35. Tiled textures.** Repeating textures are used throughout. The port adds anisotropic filtering (default 16x) and
generated mip levels.

**36. Wind effects.** Trees and cloth: see item 10. `Grass.FXO` describes four-wave wind and bending around the player,
but its initializer `sub_82397CC8` has no caller and `GRASS.TGA` is not on the disc. Treat it as cut content.

**37. Water foam.** Foam, splashes, ripples and waterfall spray are particle types. Water also samples an animated
overlay (`AnimSamp0`, s10). No foam depends on shoreline depth or wave height.

**38. Animation physics.** Motion plays from files. No ragdoll or physics-driven bones were found. Adding them could
affect body positions, which guards react to.

**39. In-game cinematics.** `DATA/CUTSCENE` holds in-engine scenes (`.k2es`, `.k2ec`) with camera, light, motion, FOV,
depth of field and fades, and there are WMV movies. The port holds in-engine scenes at 30 fps (`sub_82273428`) because
their scripts count frames.

---

## 3. Already implemented

**From the original game:** soft shadows, normal mapping, vertex animation, Gerstner waves, caustics, planar
reflections, bloom, depth of field, camera damping, UV mapping, baked lighting, transparency, material zones, tiled
textures, wind, in-game cinematics.

**Added by the port:** ambient occlusion, color grading, projected decals.

**Partial:**

| Technique | What exists | What is absent |
|---|---|---|
| Procedural noise | Blood shapes, HDR dithering | General use in materials |
| Tone mapping | HDR10 expansion | An SDR curve; automatic exposure |
| Global illumination | Baked light, screen-space bleeding | Dynamic bounce from off screen |
| Fresnel rim lighting | Water Fresnel, character back light | A view-angle rim on characters |
| Secondary motion | Cloth, trees | Hair and clothing simulation |
| High-poly and low-poly models | File replacement | Import tools, detail levels |
| Water foam | Sprites, animated overlay | Shoreline and crest foam |

## 4. Existing features that need improvement

| Feature | Problem | Proposal | Reuses |
|---|---|---|---|
| Material transparency | Cut-out edges are hard; MSAA cannot help | Alpha-to-coverage, tied to MSAA | Translated alpha test, blend states |
| Soft shadows | Fixed 1024 map and softness | Quality choice: Original, High, Very High | Existing shadow map scaling and filter |
| Bloom and star glare | On or off only by the game | Strength from 0 to 150% | Composite shader variant |
| Depth of field | Switch only | Strength, with 100% as on the console | Composite constants c4 and c5 |
| Motion blur | No control | Strength from 0 to 100% | Composite blur constants |
| Camera shake | No control; can cause discomfort | Strength from 0 to 100% | `sub_823E1810` |
| Color presets | Few looks | More presets, no new shader | `kColorPresets`, `Grade()` |
| Haze | Distance only | Optional height falloff | `Grade()`, scene depth, camera projection |
| Indirect light | Experimental, noisy at picture edges | Keep labelled; test in more missions | `post_effects.cpp` |

## 5. Missing but technically feasible

| Enhancement | Why it is feasible | Main risk |
|---|---|---|
| SDR highlight roll-off | A few lines in `Grade()` | Can flatten the game's contrast |
| FSR 1 upscaling | Render scale below 1 exists; the scene before the HUD is available | The HUD must be drawn after upscaling |
| SMAA | Runs on the scene before the HUD | May soften textures |
| Caustic cross-fade | The atlas step is known and hooked | A second sample in several shaders |
| Height fog | Depth and projection are already found each frame | Needs the camera's world transform |
| Subtle character rim light | Depth edges are available at the composite | Harms stealth readability; art style |
| Impact emphasis without a pause | Blur, shake and impact light already exist | Must never touch game time |

FSR 1 and SMAA are not on your list. They are included because they address the port's known weak spots.

## 6. Unsuitable for this game

| Technique | Reason |
|---|---|
| Physically based rendering, roughness maps, metallic maps | No source data; every material would need repainting |
| HDRI lighting | Counts light twice with the baked maps |
| Subsurface scattering | Skin is small on screen; no data |
| Volumetric fog | High cost, no density data, and could hide or reveal guards |
| GPU particles | Rewrites a working system tied to game events |
| GPU instancing | Risky draw merging for an uncertain gain |
| Squash and stretch | Conflicts with the realistic motion |
| Coyote time | Changes jumping, routes and multiplayer |
| Global hitstop | Would pause AI and timers, and change combat balance |
| Animation physics | May move bodies that guards react to |
| AI-generated model pipeline | An authoring tool, not a game feature; file mods already accept finished models |

## 7. Recommended roadmap

Effort: S is a small change, M a contained feature, L a project of its own. Each item ships separately and leaves the
picture unchanged when off.

| Order | Item | Visual benefit | Cost | Feasibility | Effort | Default |
|---|---|---|---|---|---|---|
| **1** | Alpha-to-coverage for cut-out surfaces | Medium | Low to medium | High | S–M | Off |
| **2** | "Original look and rules" action | – | None | High | S | – |
| **3** | Strength for bloom, depth of field and motion blur | Medium | None | High | S–M | Current look |
| **4** | Highlight roll-off and more color presets | Medium | Low | High | S | Off |
| **5** | Shadow quality | Medium to high | Medium | High | M | Original |
| **6** | Camera shake strength | Comfort | None | High | S | 100% |
| **7** | FSR 1 upscaling | High on weak GPUs | Saves time | Medium | M–L | Off |
| **8** | SMAA | Medium | Low | High | M | Off |
| **9** | Height term for the haze | Medium | Low | Medium | M | Off |
| **10** | Caustic cross-fade | Low to medium | Low | Medium | M | Off |
| **11** | Rim light and impact emphasis prototypes | Uncertain | Low | Medium | M | Off, may be dropped |

**First batch: items 1 to 4, built on 2026-12-30.** They needed no new dependency. Items 5 to 11 wait for a decision.

**Checks before starting:**

1. Capture a hit frame by frame to settle hitstop.
2. Record shaders in two or three later missions, to confirm which effects run there.
3. Log `bShader_Air` per stage before touching haze or fog.

**Acceptance for every item:**

- Off matches the previous build's picture at the same spot and scale.
- The same input route gives the same positions and HUD with the item on and off.
- Frame rate is measured on the RTX 3070 and the Intel iGPU.
- Linux is built and run; Android is tested on a device before it is offered there.
- Saves are untouched. None of the items writes to them.

**Safety by type of change:**

| Group | Gameplay, timing, collision, saves | Art direction |
|---|---|---|
| Renderer items (1, 3, 4, 5, 7–10) | Not affected; they act on drawing only | Preserved when off |
| Camera shake (6) | Visual, but in game code; confirm nothing else reads the shaken camera | Preserved at 100% |
| Prototypes (11) | Must act on the picture only | At risk; review before release |

## 8. Recomp Options menu

### Proposed rows

| Category | Row | Choices | Default | Applies |
|---|---|---|---|---|
| Graphics | Smooth Foliage Edges | Off, On (needs anti-aliasing) | Off | At once |
| Graphics | Shadow Quality | Original, High, Very High | Original | Next start |
| Graphics | Bloom Strength | 0–150% | 100% | At once |
| Graphics | Depth of Field | Existing switch, later a 0–100% strength | Off, as today | At once |
| Graphics | Motion Blur | 0–100% | 100% | At once |
| Graphics | Post Anti-Aliasing | Off, SMAA | Off | At once |
| Display | Upscaling Filter | Add FSR to Bicubic, Bilinear | Bicubic | At once |
| Color & Lighting | Highlight Roll-Off | 0–100% | 0% | At once |
| Color & Lighting | Color Preset | Neutral plus named looks | Neutral | At once |
| Color & Lighting | Haze Height | 0–100% | 0% | At once |
| Controls | Camera Shake | 0–100% | 100% | At once |
| Game | Original Look and Rules | Action with confirmation | – | Some on next start |

### Integration rules

- **Every setting needs four parts:** a field in `settings.h`, load and save with a neutral default in
  `settings.cpp`, a row in `recomp_options.cpp`, and an F1 entry in `overlay.cpp`.
- **`tools/check_options_menu.py` enforces the Options row.** It passes today with 120 keys.
- **The launcher manifest is full.** `recomp-hub.toml` holds 64 rows, so new settings stay in the game's menus unless a
  row is removed.
- **The Options text atlas is limited.** The first batch overflowed it and blanked help lines, so it grew from 2048 to
  3072 rows. Look for "no room for" in the log after adding rows.
- **Grey out what cannot work**, with the reason, as the HDR rows do.
- **Keep the experimental label** on Indirect Light and any prototype.
- **Fix one description:** the Graphics category says "Effects the original does not have", but Character Shadows and
  Depth of Field are the game's own.

### Not for the menu

Hitstop, coyote time, camera damping, squash and stretch, and physics. If a gameplay change is ever wanted, it belongs
under Extras, off by default and disabled in multiplayer.
