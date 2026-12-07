#pragma once
// Ultrawide ([display] aspect_ratio): the game is told a wider camera aspect (Hor+: the vertical
// field of view stays, more is seen at the sides) and the 3D scene is rendered that much wider.
// The HUD, menus and movies keep their 16:9 layout in the middle of the picture.

namespace tz::host {

// Picture aspect of this run (16:9 and wider); fixed at the first call, so changes apply at
// the next start. aspect_ratio = auto takes the primary monitor's shape.
float pictureAspect();
// pictureAspect() / (16 / 9): how much wider than the original the 3D scene is (1 = off).
float wideFactor();
// The primary monitor's width / height (0 if unknown).
float monitorAspect();

}  // namespace tz::host
