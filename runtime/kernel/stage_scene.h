#pragma once
namespace tz::stage_scene {
// Once a frame on the title's thread, between two frames: the stage's models for the renderer
// (gpu/stage_models.h) and the weather (host/weather.h).
void applyFrame();
}
