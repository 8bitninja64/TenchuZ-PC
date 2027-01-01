#pragma once
// The sound of the weather ([weather] in TenchuZ.ini): rain, wind and thunder, made here from noise and added
// to the title's own six channels. Nothing in the game hears it.
#include <cstdint>

namespace tz::audio {

// Adds the weather to frames of interleaved FL FR FC LFE BL BR at 48 kHz. Called by the audio thread only.
void mixWeather(float* samples, uint32_t frames);

}  // namespace tz::audio
