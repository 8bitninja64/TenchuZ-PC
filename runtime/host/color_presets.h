#pragma once
// The [color] looks offered by F1 > Color and Options > Recomp Settings > Color & Lighting.
#include <cmath>
#include <cstdint>

#include "host/settings.h"

namespace tz::host {

struct ColorPreset {
    const char* name;
    float exposure;
    int temperature, tint, contrast, saturation, vibrance, haze, hazeDistance;
    uint32_t hazeColor;
    int highlightRolloff;
};

inline constexpr ColorPreset kColorPresets[] = {
    {"Original", 0.0f, 0, 0, 100, 100, 0, 0, 6000, 0x4A5C80, 0},  // first: "Reset to original"
    {"Moonlit night", 0.25f, -20, 0, 110, 90, 20, 25, 5000, 0x3E4E6E, 0},
    {"Warm lanterns", 0.15f, 25, 0, 108, 105, 15, 15, 7000, 0x5E5040, 0},
    {"Vivid", 0.1f, 0, 0, 115, 125, 30, 0, 6000, 0x4A5C80, 0},
    {"Soft highlights", 0.0f, 0, 0, 100, 100, 0, 0, 6000, 0x4A5C80, 60},
    {"Autumn dusk", 0.1f, 35, 5, 105, 95, 10, 20, 7000, 0x6E5038, 40},
    {"Cold rain", 0.0f, -35, -5, 100, 70, 0, 35, 4500, 0x56606A, 30},
    {"Faded film", 0.1f, 10, 0, 88, 75, 10, 0, 6000, 0x4A5C80, 70},
    {"Ink", 0.1f, 0, 0, 130, 0, 0, 0, 6000, 0x4A5C80, 30},
};

inline bool matches(const Settings& st, const ColorPreset& p) {
    return std::fabs(st.exposure - p.exposure) < 0.005f && st.temperature == p.temperature && st.tint == p.tint &&
           st.contrast == p.contrast && st.saturation == p.saturation && st.vibrance == p.vibrance &&
           st.highlightRolloff == p.highlightRolloff && st.haze == p.haze &&
           (p.haze == 0 || (st.hazeDistance == p.hazeDistance && st.hazeColor == p.hazeColor));
}

inline void applyPreset(Settings& st, const ColorPreset& p) {
    st.exposure = p.exposure;
    st.temperature = p.temperature;
    st.tint = p.tint;
    st.contrast = p.contrast;
    st.saturation = p.saturation;
    st.vibrance = p.vibrance;
    st.highlightRolloff = p.highlightRolloff;
    st.haze = p.haze;
    st.hazeDistance = p.hazeDistance;
    st.hazeColor = p.hazeColor;
}

}  // namespace tz::host
