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
| 1 | Alpha-to-coverage for alpha-tested surfaces | 974 of 1015 draws in a mission 1 frame use alpha testing (foliage, fences, cloth, hair): MSAA does not smooth their cut-out edges, which shimmer in motion. Coverage from the sharpened alpha keeps the original silhouette, antialiased | Low-medium (blend state + translated alpha test) | Low: off restores the exact alpha test | **Recommended first** |
| 2 | Render scale below 1 + FSR 1 upscaling | Weak GPUs (#9: Radeon Vega 3 at ~14 fps) and Steam Deck battery: render 540p-720p, upscale with AMD FSR 1 (MIT, spatial, no motion vectors needed). FSR 1 can also replace bicubic for scale 1-1.5 to big screens | Medium (scale < 1 through every scaled() path, FSR EASU+RCAS pass) | Medium: resolves and small targets at fractional scale need checking | **Recommended** |
| 3 | Post-process AA (SMAA 1x) | Cheap AA for weak GPUs that turn MSAA off; also catches shader aliasing. MIT-licensed reference implementation | Medium | Low (scene only, before the HUD) | Recommended after 1-2 |
| 4 | Field of view slider (16:9) | Wider view in third person; needs the camera's FOV (camera vtable 0x821DB970) found and patched render-side; game culling follows the same projection | Medium (RE) | Medium: must not change AI or detection | Worth doing |
| 5 | Texture dump and replacement packs | Proven pattern (Dolphin, PCSX2, RT64). Texture cache already hashes contents; needs stable hashing of Xenos tiled/DXT data, async loading, dump mode | Medium-high | Low when off | Later; value depends on pack authors |
| 6 | Ultrawide (21:9, 32:9) | The game renders 1280x720 guest targets with a 16:9 HUD; widening needs the device size, EDRAM tiling, projection, culling and HUD anchoring patched | High | High | Later, separate project |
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
