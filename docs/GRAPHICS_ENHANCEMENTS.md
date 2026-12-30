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
| 2 | Render scale below 1 + FSR 1 upscaling | Weak GPUs (#9: Radeon Vega 3 at ~14 fps) and Steam Deck battery: render 540p-720p, upscale with AMD FSR 1 (MIT, spatial, no motion vectors needed). FSR 1 can also replace bicubic for scale 1-1.5 to big screens | Medium (scale < 1 through every scaled() path, FSR EASU+RCAS pass) | Medium: resolves and small targets at fractional scale need checking | Render scale below 1 **shipped**; FSR 1 still open |
| 3 | Post-process AA (SMAA 1x) | Cheap AA for weak GPUs that turn MSAA off; also catches shader aliasing. MIT-licensed reference implementation | Medium | Low (scene only, before the HUD) | Recommended after 1-2 |
| 4 | Field of view slider (16:9) | Wider view in third person; needs the camera's FOV (camera vtable 0x821DB970) found and patched render-side; game culling follows the same projection | Medium (RE) | Medium: must not change AI or detection | Worth doing |
| 5 | Texture dump and replacement packs | Proven pattern (Dolphin, PCSX2, RT64). Texture cache already hashes contents; needs stable hashing of Xenos tiled/DXT data, async loading, dump mode | Medium-high | Low when off | **Shipped** (`texture_packs`) |
| 6 | Ultrawide (21:9, 32:9) | The game renders 1280x720 guest targets with a 16:9 HUD; widening needs the device size, EDRAM tiling, projection, culling and HUD anchoring patched | High | High | **Shipped** (ultrawide) |
| 7 | Shadow quality (bigger shadow map at any scale, wider filter) | Shadow map already scales with resolution; an independent size needs per-target scaling | Medium | Low | Optional |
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
