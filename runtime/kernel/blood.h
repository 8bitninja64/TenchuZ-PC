#pragma once
// Enhanced blood ([extras] enhanced_blood): more and redder blood, longer sprays, and pools that
// stay as long as the bodies. applyFrame() runs on the title's thread between two frames.
namespace tz::blood {
void applyFrame();

// Blood on the walls ([extras] wall_blood; wall_blood.cpp): applyFrame() finds the walls, drawWalls() draws
// the splats, called when the title has drawn its effects and starts copying the finished scene.
void applyWalls();
void drawWalls();
}
