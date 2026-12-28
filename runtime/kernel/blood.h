#pragma once
// Enhanced blood ([graphics] enhanced_blood): more and redder blood, longer sprays, and pools that
// stay as long as the bodies. applyFrame() runs on the title's thread between two frames.
namespace tz::blood {
void applyFrame();
}
