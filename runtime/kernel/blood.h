#pragma once
// Enhanced blood ([extras] enhanced_blood): more and redder blood, longer sprays, and pools that
// stay as long as the bodies. applyFrame() runs on the title's thread between two frames.
namespace tz::blood {
void applyFrame();

// Blood on walls and the ground ([extras] blood_splatter; blood_splatter.cpp): applyFrame() finds the
// places, drawSplatter() draws the splats, called when the title has drawn its effects and starts
// copying the finished scene.
void applySplatter();
void drawSplatter();
}
