# Graphics enhancements: assessment (2026-11-30)

Rendering is accurate on the tested scenes (title, menus, hideout, mission 1; shadows since
v0.3.8), so enhancements are evaluated here. Rules: the original look stays selectable, no
enhancement may change what the game simulates, and each one is a separate toggle measured on
Windows and Linux.

## Already in the port

| Enhancement | Where | Notes |
|---|---|---|
| Resolution scale 1-4 (1.5 = 1080p, 3 = 4K) | xenos_backend `renderScale` | Render targets, resolves and the shadow map scale together |
| MSAA 1/2/4/8 | `[graphics] msaa` | Geometry edges only (see alpha testing below) |
| Anisotropic filtering, generated mips | texture cache | |
| High frame rates | frame delta smoothing, camera interpolation, 30 Hz effect fixes | Logic already runs on the frame delta |
| HDR10 | renderer | Scene/HUD mask |
| Ambient occlusion (GTAO), sharpening (CAS), stable bloom | post_effects | Before the HUD |
| Depth of field toggle, color grading, atmospheric haze | v0.3.8 | At presentation, HUD excluded |
| Bicubic / box presentation filter | renderer blit | |

## Candidates

| # | Enhancement | Fit for Tenchu Z | Effort | Risk | Verdict |
|---|---|---|---|---|---|
| 1 | Alpha-to-coverage for alpha-tested surfaces | Trees, leaves and hair: about 50 draws in a mission 1 frame (nearly all other draws have the test on but are solid) | Low-medium | Low: off uses the exact alpha test | **Shipped 2026-12-30** as `smooth_cutouts` (below) |
| 2 | Render scale below 1 + FSR 1 upscaling | Weak GPUs (#9: Radeon Vega 3 at ~14 fps) and Steam Deck battery: render 540p-720p, upscale with AMD FSR 1 (MIT, spatial, no motion vectors needed). FSR 1 can also replace bicubic for scale 1-1.5 to big screens | Medium (scale < 1 through every scaled() path, FSR EASU+RCAS pass) | Medium: resolves and small targets at fractional scale need checking | **Shipped**: render scale below 1, and FSR 1 on 2026-12-30 (below) |
| 3 | Post-process AA (SMAA 1x) | Cheap AA for weak GPUs that turn MSAA off; also catches shader aliasing. MIT-licensed reference implementation | Medium | Low (scene only, before the HUD) | **Shipped 2026-12-30** as `post_antialiasing` (below) |
| 4 | Field of view slider (16:9) | Wider view in third person; needs the camera's FOV (camera vtable 0x821DB970) found and patched render-side; game culling follows the same projection | Medium (RE) | Medium: must not change AI or detection | Worth doing |
| 5 | Texture dump and replacement packs | Proven pattern (Dolphin, PCSX2, RT64). Texture cache already hashes contents; needs stable hashing of Xenos tiled/DXT data, async loading, dump mode | Medium-high | Low when off | **Shipped** (`texture_packs`) |
| 6 | Ultrawide (21:9, 32:9) | The game renders 1280x720 guest targets with a 16:9 HUD; widening needs the device size, EDRAM tiling, projection, culling and HUD anchoring patched | High | High | **Shipped** (ultrawide) |
| 7 | Shadow quality (bigger shadow map at any scale, wider filter) | Shadow map already scales with resolution; an independent size needs per-target scaling | Medium | Low | **Shipped 2026-12-30** as `shadow_quality` (below) |
| 8 | Draw distance / LOD | Stealth AI may be tied to the same distance checks; needs RE to prove render-only | High | High (gameplay) | Rejected for now |
| - | Tessellation, subdivision, extra bones | Hard-surface world and skinned characters authored for the original meshes | - | - | Rejected |
| - | Temporal upscaling (FSR 2/3, DLSS, XeSS), frame generation | No motion vectors from the original renderer; vendor and platform limits | - | - | Rejected |
| - | Reversed-Z / depth precision | The game already renders reversed float depth (D24FS8) | - | - | Not needed |

## Testing for each enhancement

- Original mode: toggle off and compare captures with the previous build (same spot, same scale).
- Simulation: same control-file route with the toggle on and off; positions and HUD must match.
- Performance: build/live/perf_m1.py on the RTX 3070 (scale 1 and 3) and the Intel iGPU (scale 1);
  Linux build compiled and run in WSL.
- Results go into this file and CLAUDE.md.

## First batch of the 2026-12-30 audit

Items 1 to 4 of [GRAPHICS_AND_GAME_FEEL_AUDIT.md](GRAPHICS_AND_GAME_FEEL_AUDIT.md). All in F1 and in Options > Recomp Settings.

| Setting | Default | What it does |
|---|---|---|
| `[graphics] smooth_cutouts` | false | Cut-out edges write a sample mask instead of passing or failing whole pixels. Needs `msaa` 2 or more |
| `[graphics] bloom_strength` 0-150, `motion_blur` 0-100, `depth_of_field_strength` 0-100 | 100 | Mix of each effect in the scene composite. At 100 the unmodified composite shader runs |
| `[color] highlight_rolloff` 0-100 | 0 | Soft shoulder for bright light, hue kept; not used with HDR |
| Color presets | Original | New: Soft highlights, Autumn dusk, Cold rain, Faded film, Ink |
| "Original Look and Rules" | action | Picture and rule changes back to the console's. Resolution, frame rate, controls, mods and cheats stay |

The atmospheric haze now averages its thickness over 3x3 pixels: with one depth per pixel it made every antialiased
edge against the sky jagged again.

Checked:

- Composite: original and adjusted shader compared on a software device in 16 effect combinations: identical at 100%,
  each effect gone at 0, in proportion between. The motion blur of a real kill was not captured in the game.
- Mission 1, 4x MSAA: tree edges have in-between values, silhouettes keep their size. Frame-to-frame change over 40
  frames fell by 8% and 21% in two foliage areas and rose slightly in distant treetops (0.038 to 0.042), so the gain is
  smoother edges more than less shimmer.
- Highlight roll-off 60 at +1.5 stops: 298 clipped pixels to 0, median brightness unchanged.
- Speed, mission 1, two rounds each: RTX 3070 (4x MSAA) 179-204 fps, Intel UHD (2x) 25.6-26.8 fps in all settings; no
  difference beyond the noise.
- Linux: builds, and vkd3d-shader compiles all 430 shaders with the new variants. The picture was not looked at there.
  Android: not tested.

## Second batch of the audit: shadow quality and combat camera shake

| Setting | Default | What it does |
|---|---|---|
| `[graphics] shadow_quality` original / high / very_high | original (high since 2027-01-01, see "Character shadows that meet the feet") | Character shadow map at 2x (3x or 4x when `resolution_scale` is higher) or 4x its 1024 texels, with a smooth filter of its own. Next start |
| `[extras] combat_shake` 0-100 | 0 | New: a short camera shake (0.28 s) when a fight lands a hit on or by the player. The original has none. At once |

A larger map alone looked worse: the title's 13 taps shrink with the texels, and the edge turns hard and jagged. The
replacement averages the same depth test over up to 8 x 8 texels, at least as wide as a screen pixel.

The shake moves the eye and its target together for the drawn view only. The title's own camera, which aiming and
movement use, never sees it. Stealth kills have their own camera and do not shake it.

Checked:

- Mission 1 at 720p, 1440p and 4K: at 4K the original's shadow edges are jagged, High's and Very High's are smooth. At
  720p the difference is small.
- All 20 shaders of the disc that receive shadows have the same filter, and all get the new one.
- Fights: every hit taken moved the view for 17 to 20 frames, up to about 4 units, and the title's camera kept its own
  path. Seven stealth kills moved nothing. A normal hit that wounds a guard did not come up (guards blocked them all).
- Speed, mission 1, unlimited: RTX 3070 at 4K (2x MSAA) 105 fps original, 105 High, 88 Very High; Intel UHD at
  720p 25.1, 23.8 and 23.8. One round each.
- Linux: builds, and vkd3d-shader compiles all shaders with the new variants. The picture was not looked at there.
  Android: not tested.

## Third batch of the audit: FSR 1 upscaling and SMAA

| Setting | Default | What it does |
|---|---|---|
| `[display] upscale_filter = fsr` | bicubic | AMD FSR 1 (EASU, then RCAS at AMD's default of 0.2 stops) enlarges the 3D scene. Only when the window is larger than the internal resolution. At once |
| `[graphics] post_antialiasing = smaa` | off | SMAA 1x on the finished 3D scene, alone or on top of MSAA. At once |

**FSR and the HUD.** The game draws its HUD into the scene's own target, so it cannot simply be drawn after the upscale.
FSR reads the copy of the scene taken before the HUD, and the HUD, menus and movies keep the bicubic filter. During
full-screen fades the scene no longer matches that copy, and those frames are bicubic too.

**SMAA runs earlier than the other effects.** The game copies its finished scene with a full-screen draw that follows
Direct3D 9's pixel rule: every pixel lands between four texels, so the copy is half a pixel soft, on the console as well.
SMAA after that copy changed 0.13% of the pixels, because the stair steps were already blurred. Before it, it changes
1.0% and the railings and roof lines come out smooth. Its edge threshold is 0.05 instead of 0.1: at 0.1 half as many
pixels changed in this dark scenery.

Checked:

- Mission 1: FSR from 540p in a 1900-wide window and from 360p at 21:9, with color grading and haze; the HUD is the
  bicubic one. SMAA at 720p without MSAA and at 1440p with 2x, with ambient occlusion and sharpening, and with FSR.
- The HDR path with FSR on, forced on a monitor without HDR (only the picture before the HDR conversion was looked at).
- Defaults: the presentation shaders before and after give identical bytes in 30 combinations of filter, mask and grading.
- Speed, mission 1, unlimited, two rounds each in one run. SMAA: RTX 3070 at 4K 9.0 to 9.6 ms a frame, Intel UHD at 720p
  36.0 to 37.3 ms. FSR on the Intel UHD, 1900-wide window: 540p with bicubic 34 fps, 540p with FSR 30, 720p with
  bicubic 24, 720p with FSR 22.
- Linux: builds; vkd3d-shader compiles all the new shaders, and SMAA run through DXVK gives the Windows picture. The game
  itself was not looked at there. Android: not tested.

## Fourth batch of the audit: haze height and water caustics

| Setting | Default | What it does |
|---|---|---|
| `[color] haze_height_falloff` 0-100 | 0 | Keeps the atmospheric haze near the ground. 0 is the haze as it was; at 100 it is 63% thinner every 300 units (about 3 m) further up. Needs `haze` above 0. At once |
| `[graphics] smooth_caustics` | false | The animated stage textures (water light on walls) blend from picture to picture. Shows above 30 fps. At once |

**Haze height.** The density is added up along each view ray, so distant ground stays misty while roofs and the sky clear.
The camera's tilt and height come from the same matrices as its projection. "Ground" is the height at which the player
enters the stage; everything below it has the full density. A stage that starts high up and leads down is therefore
hazy as before.

**Caustics.** The title shows 16 pictures from one texture, chosen by a texture offset, 30 a second or slower. The time
since the last change travels in that offset, as less than a tenth of a texel, so it always belongs to the picture drawn.
One pixel shader reads two pictures and mixes them.

Checked:

- Caustics on mission 1's canal wall, standing still at 60 fps: the change from frame to frame was 0 and 0.4 in turn and
  is now 0.2 in every frame (brightness steps of 255). At the 120 fps limit it was 0 or 0.5 and is now 0.14 to 0.28. The
  mean brightness and the fine detail are the same.
- Haze in mission 1 (bridge, in the water, looking up and down, 16:9 and 21:9) and the training stage. The formula agrees
  with a numerical sum within 0.00002.
- Defaults: the presentation shaders before and after give identical values in 30 combinations.
- Speed, mission 1, unlimited, one round: RTX 3070 at 4K 9.0 and 8.8 ms a frame with plain haze, 9.1 with the falloff, 8.8
  with both. Intel UHD at 720p 34.8 and 35.0 ms with plain haze, 36.3 with the falloff, 36.9 with both.
- Linux: builds; vkd3d-shader compiles all shaders, and the haze run through DXVK gives the same values. The game itself
  was not looked at there. Android: not tested. Other missions: not looked at.

## Fifth batch of the audit: impact focus

| Setting | Default | What it does |
|---|---|---|
| `[extras] impact_focus` 0-100 | 0 | When a fight lands a hit, the picture blurs towards the player and its borders darken, for 0.22 s. At once |

It runs in the scene pass of `post_effects.cpp`, before the HUD, and only reads the game's state.

**Impact focus.** Uses the same hits as the combat camera shake, so not stealth kills, and never the kills' own camera.
The game does not slow down.

Checked:

- Mission 1, player and a guard fighting side by side: seven hits on the player in the first fight, each with one pulse.
- A pause right after a hit: the pulse runs out behind the pause menu. Also right in 21:9 with height haze, and
  with ambient occlusion and sharpening on.
- Speed, mission 1, unlimited, one round. RTX 3070 at 4K: 9.1 ms a frame off, 9.5 with the
  focus running nonstop, 9.0 with it on and no hit. Intel UHD at 720p: 35.1 to 35.3 ms off, 37.0 and 35.9.
- Linux: builds, and the title's shaders compile. The effect was not run there. Android: not tested.
- Not seen: a hit dealt by the player (none landed in the tests), grabs, bodies on the ground, bosses, other missions.
  With ambient occlusion or sharpening on, the changed pass was not compared with the previous version.

**Dropped: rim light.** Light on the outline of the player's ninja, from depth edges, was built and taken out again. At 50% it
was barely visible, at 100% it mostly brightened bare skin, and at 720p its edge was jagged. Cost: 0.5 ms on the RTX 3070
at 4K, about 1.5 ms on the Intel UHD at 720p.

`hit <0-1>` in the control file shows the effects of a hit without one; `TENCHU_TRACE=impact` logs the pulse.

## Character detail (prototype, after the audit)

| Setting | Default | What it does |
|---|---|---|
| `[graphics] character_detail` 0-100 | 0 | Cloth, armor and hair get relief worked out from the existing color textures. At once |

The game has normal maps for the world but none for characters, which it lights per vertex. A variant of the character
pixel shaders (`characterDetail` in `shader_cache.cpp`) reads the slopes of the color texture's brightness as small bumps,
lights them with the title's own ambient, main and back light, and scales the texture color by the difference. A faint
sheen makes the bumps show on black cloth. Skin colors keep 15% of the effect, so faces and limbs stay smooth.

Checked:

- Mission 1 (the ninja from both sides, a guard up close) and the training stage; 21:9 with ambient occlusion; with
  smooth cut-out edges and 4x MSAA.
- Speed, mission 1, unlimited, off and on twice. RTX 3070 at 4K: 9.3 and 9.4 ms off, 9.5 and 9.2 on. Intel UHD at 720p: 35.3 and
  35.6 ms off, 35.9 and 36.2 on.
- Standing still at 720p, the ninja's picture changes a little more from frame to frame (0.42 against 0.34 of 255).
- Linux: builds, and the 12 variants compile. Not looked at there. Android: not tested.
- Not seen: other missions, bosses, other player characters, fast motion.

Limits: the bumps are a guess. Painted patterns become relief too (the ninja's swirls look embroidered), and brown cloth
near a skin tone gets little. Lanterns' point light and hit flashes do not light the bumps. Swords are not included.

## Bloody sword

| Setting | Default | What it does |
|---|---|---|
| `[extras] bloody_sword` | true | A killing blow leaves blood on the player's sword; the swing of the pose after it throws the blood off. At once. false is the original, where the blade stays clean |

The renderer finds the sword among the draws by the place of the hand that holds it and uses a variant of its pixel shader
(`bloodyBlade` in `shader_cache.cpp`): streaks along the blade, darker where thick, with steel showing between them. A
worker builds that shader: building it in the frame of the blow made one long frame, and the game then skipped
its own blood effects. The drops are streaks in the air that follow the way the blade was going and leave small
splats where they land. They work without `blood_splatter`.

The blood comes off once the ninja stands and the body lies on the ground or is out of reach. Before that the blade is
also fast, while it is pulled out. Blood left over goes with the next hard swing, when the sword is put away, or after 30 seconds.

Checked:

- Mission 1, one guard: stealth kills from behind, from the front and from both sides, and a grab. At 60 fps all five; at 30
  and 120 fps some of them. With MSAA off and with smooth cut-out edges.
- Speed, RTX 3070 at 4K, unlimited, off and on twice: no difference between frames with blood on the blade and before.
- Linux: builds, and the shaders compile. Not looked at there. Android and Intel graphics: not tested.
- Not seen: open fights, bosses, other missions, other player characters and weapons.

Limits: one kind of stab on the ground has no blood of the game's own, so only the sword is bloody there.

## Remastered surfaces

| Setting | Default | What it does |
|---|---|---|
| `[graphics] remastered_surfaces` | 0 | Percent, 0-100. Wood, plaster, stone and earth get fine grain, cracks, relief and shine that answer to the lanterns; clothes get a weave, and the relief of `character_detail` at the same strength. At once. 0 is the original |

The game runs underneath unchanged: its models, skeletons, textures, normal maps and light maps drive a new top layer.
Everything new is worked out by this port's own code. No game art is stored, replaced or shipped.

- Detail maps (`surface_maps.cpp`): wood, plaster, stone and cloth, 512x512 each, made from noise at the first use.
- Material maps: one per color texture, sorted on a thread of their own from brightness, color and the way the fine
  lines run. Most textures mix materials (a plaster panel in a wooden frame), so the choice is made per texel.
- The shader (`remasteredSurface` in `shader_cache.cpp`) puts the detail on at one size in the world, whatever the
  texture's own scale, and adds it to the title's normal map. The way to a lantern is read from the light map:
  it grows brighter towards it. Characters go through `characterDetail`, which leaves skin smooth.
- A surface keeps its original look until its shader and material map are ready.

Checked:

- Ninja Training and two places of mission 1, off and on, also with MSAA 4x, smooth cut-out edges and high shadow quality.
- Speed, RTX 3070, mission 1 at 4K, unlimited, off and on three times: 9.1 and 10.5 ms of GPU time a frame (109 and 95 fps).
- Turning it on: no frame over 28 ms. It was 0.6 s, because `character_detail` built its shaders inside the draw; workers do it now.
- Shimmer while the camera turns: back-and-forth change between frames is the same share of all change as without it.
- Linux: builds, and all shaders compile. Not looked at there. Android, AMD and Intel graphics: not tested.
- Not seen: other missions, the hideout, daylight, combat.

Limits: the sorting is a guess. Light planks without clear grain can get plaster, and a few dark stones wood. Leaves,
grass, white paper and strongly colored pictures are left alone. Models keep their shape: outlines are as angular as before.

## Wet floors

In the menus: Remastered Graphics, with remastered surfaces and character detail.

| Setting | Default | What it does |
|---|---|---|
| `[graphics] wet_floors` | 0 | Percent, 0-100. Level ground and floors look wet and mirror what stands on them; puddles on stone and earth, a thin film on wood. At once. 0 is the original |

Works with `remastered_surfaces` or alone; both are the same shader variant (`kSurface` and `kWet` in `shader_cache.cpp`).

- At the scene composite the finished picture (before the HUD) is kept at half size with mips, with its distances and its
  camera. The next frame's floors look up what their mirrored rays meet in it, so a reflection is one frame old.
- The camera comes from the floors' own draws (c0-c3 to the picture, c8-c11 to the world). The scene drawn upside down for
  the water's reflections is left out by the sign of its matrix.
- Only level places of a known material get wet, so characters, walls, leaves and water stay as they are. Puddles lie at
  fixed places in the world, first in the dark hollows of a texture.

Checked:

- Ninja Training (wood) and mission 1 (earth, stone, bridge), off and on, with and without remastered surfaces, also with MSAA 4x,
  smooth cut-out edges and high shadow quality.
- Speed, RTX 3070, mission 1 at 4K, unlimited, three times each: 9.0 and 11.0 ms a frame alone (111 and 91 fps), 11.1 and
  12.4 with remastered surfaces at 100 (90 and 81 fps). No frame over 33 ms when turned on.
- Shimmer while the camera turns: the same share of back-and-forth change as without it.
- Linux: builds, and all shaders compile. Not looked at there. Android, AMD and Intel graphics: not tested.
- Not seen: other missions, the hideout, daylight, combat.

Limits: only what is in the picture can be mirrored; the rest gets a dim glow. Indoor floors get wet too: nothing tells
inside from outside. The first time, a floor waits some seconds for its shader and looks original until then.

## Character shadows that meet the feet (2027-01-01)

A fix, on by default: the player and all other characters seemed to float, because their shadows were faint and began
beside the feet.

| Setting | Default | What it does |
|---|---|---|
| `[graphics] shadow_quality` | high | High and Very High now draw the corrected shadows. High's map is as fine as the picture (1024 at 720p, 3072 at 4K), Very High's is 4096. Original is the Xbox 360's picture, unchanged. Next start |
| `[graphics] shadow_darkness` 30-90 | 70 | How dark they are; the original's are 30. Not with Original. At once |

Three causes:

- The game looks its shadow map up one texel (right and down) from where it draws into it, 3 to 6 game units. The casters are moved by that.
- Characters stand on the collision surface, about 4 units above the ground that is seen. Their shadows, not the
  characters, are lowered by that.
- A foot is thin for the map, and the filter's average loses it. A second look at the same map darkens the ground
  where a caster is within a few units of it.

On wet floors the mirrored light is dimmed by the shadow too; it used to cover most of it.

Existing TenchuZ.ini files are moved from original to high once (`shadow_quality_revision`); a later choice of Original
stays. "Original Look and Rules" sets Original and 30.

Checked on Windows: mission 1 from five sides, running, with wet floors and remastered surfaces; four other characters; Ninja
Training; the hideout by day and night; Original. Linux: builds, and all shaders compile; not looked at there. Not
checked: other missions, slopes and stairs, AMD graphics, Android.

Speed, mission 1, unlimited, MSAA 2x, original and high twice each, one after the other: RTX 3070 at 4K 107 and 102 fps original, 105
and 102 high; Intel UHD at 720p 25.7 and 25.6 original, 29.4 and 29.2 high. Without the 64 x 64 mask of where casters are (ground with none nearby
skips the filter) high was 81 at 4K; with a 2048 map at 720p the Intel UHD fell to 16.

## Night skies and weather (2027-01-01)

All off by default (Esc > Sky & Weather, Options > Recomp Settings > Sky & Weather); they apply at once. For the picture and
the sound only: guards see and hear as always.

| Setting | Default | What it does |
|---|---|---|
| `[weather] sky` original, starry, full_moon, stormy | original | A new night sky in place of the game's: stars, a full moon behind thin clouds, or storm clouds with lightning. The stage keeps its own light |
| `[weather] weather` none, rain, snow, storm | none | Rain with wet ground, puddles and rings, snow that settles, or a storm with flashes on the world. Dry under roofs |
| `[weather] amount`, `lightning`, `sound` | 60, 70, 70 | How much falls, how bright flashes are (0 = none), how loud it is |

Everything is computed: no pictures or recordings were added. A map of the stage's roofs, made from its own triangles on a
thread, says where it is dry. Checked in the hideout and mission 1; not in other missions.

Speed, mission 1, unlimited: RTX 3070 at 4K 115 fps without, 83 in rain, 75 in snow; Intel UHD at 720p 29, 23 and 19. The
skies alone cost nothing measurable. The first rain of a session can stop the picture once for about 0.15 s.

## Real-time light and shadows (2027-01-01)

| Setting | Default | What it does |
|---|---|---|
| `[graphics] real_time_light` off, low, high | off | Lanterns, candles and fires light the stage and the characters, with soft shadows that move with them. High also lets light bounce off walls and darkens corners |
| `[graphics] real_time_light_strength` 10-100 | 60 | How strong it is |

How it works: a shader follows random rays through a tree of the stage's triangles (`gpu/ray_tree.h`) and the characters' limbs,
taken as capsules (`kernel/light_scene.cpp`). No ray tracing hardware is used. It works on the finished scene, at 720 lines (low: 360),
gathers up to 28 frames, smooths along each surface and multiplies the result into the picture before its bloom. Lamps are
found where the game itself has them: its fire effects and the lit areas of a stage.

It is not full path tracing: one bounce, and it adds to the light painted into the stage instead of replacing it. Leaves
and things that move (doors, objects) cast no shadow in it. Characters' shadows are as round as their capsules.

Checked: the hideout at night and mission 1 (gate, garden), standing, running and turning: no flicker. Linux: builds, and all
shaders compile; not looked at there. Not checked: other missions, AMD graphics, Android.

Speed, mission 1, unlimited: RTX 3070 at 4K 109 fps off, 93 low, 73 high; at 720p 183, 187, 180. Intel UHD at 720p 29 off, 25 low,
9 high: high is for strong graphics cards.

## Smoother character outlines (2027-01-01)

`[graphics] smooth_outlines`, off by default (Remastered Graphics page). The GPU splits the triangles of characters and bends them along
their normals (curved PN triangles), more the larger they are on the screen. Edges where a mesh ends, or is meant to be
hard, stay straight, or gaps would open; so clothing hems and blades keep their shape. Shadows and water reflections keep
the original shape.

Checked: the player and mission 1's guards, no gaps seen. Not checked: open fights, other characters and missions. Speed: RTX 3070 at 4K 104 and 100 fps, Intel UHD
28 and 26. Linux: builds, and the shaders compile.
