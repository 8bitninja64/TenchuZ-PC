#include "audio/weather_sound.h"

#include "host/settings.h"
#include "host/weather.h"

#include <algorithm>
#include <cmath>

namespace tz::audio {
namespace {

constexpr float kRate = 48000.0f, kTurn = 6.2831853f;
constexpr int kOut[4] = {0, 1, 4, 5};  // front left and right, back left and right

struct Noise {
    uint32_t state;
    float next() {  // -1 to 1
        state ^= state << 13, state ^= state >> 17, state ^= state << 5;
        return float(int32_t(state)) / 2147483648.0f;
    }
    float chance() { return 0.5f + 0.5f * next(); }
};

// One-pole low pass; the rest is the high pass.
struct Low {
    float held = 0.0f;
    float pass(float in, float k) { return held += k * (in - held); }
};
float poleAt(float hertz) { return 1.0f - std::exp(-kTurn * hertz / kRate); }

// A resonant band (state variable filter).
struct Band {
    float low = 0.0f, band = 0.0f;
    float pass(float in, float f, float damp) {
        low += f * band;
        const float high = in - low - damp * band;
        return band += f * high;
    }
};

struct Ear {  // one of the four directions
    Noise noise;
    Low hiss, body, rumble, wall;
    Band wind, whistle;
    struct Drip { float a = 0, b = 0, turn = 0, fall = 0; } drip[3];  // single drops close by
};
Ear g_ears[4] = {{{0x1234567u}}, {{0x89ABCDEu}}, {{0x3C6EF37u}}, {{0xA54FF53u}}};
Noise g_chance{0x510E527Fu};

struct Thunder {
    float age = -1.0f, loud = 0.0f, side = 0.0f, length = 5.0f;
    float swellAt[7]{}, swell[7]{};
    Low deep[2], deeper[2], crack[2];
};
Thunder g_thunders[2];
uint32_t g_heard = 0;
float g_rain = 0.0f, g_wind = 0.0f, g_open = 1.0f;

}  // namespace

void mixWeather(float* samples, uint32_t frames) {
    const host::weather::State& w = host::weather::g_state;
    const host::Settings& s = host::settings();
    const float volume = float(s.weatherSound) / 100.0f;
    const int kind = w.kind;
    const float strength = w.stage ? float(w.strength) : 0.0f, amount = float(s.weatherAmount) / 100.0f;
    const bool rains = kind == host::weather::kRain || kind == host::weather::kStorm;
    const float wantRain = rains ? strength * (0.25f + 0.75f * amount) : 0.0f;
    const float wantWind = strength * (kind == host::weather::kStorm ? 1.0f : kind == host::weather::kSnow ? 0.45f : kind == host::weather::kRain ? 0.25f : 0.0f);
    const uint32_t thunders = w.thunders;
    if (thunders != g_heard) {
        g_heard = thunders;
        Thunder& t = g_thunders[0].age < 0.0f || g_thunders[0].age > g_thunders[1].age ? g_thunders[0] : g_thunders[1];
        if (w.stage) {
            t.age = 0.0f, t.loud = w.thunderLoudness, t.side = w.thunderSide;
            t.length = 3.5f + 3.5f * g_chance.chance();
            for (int i = 0; i < 7; ++i) t.swellAt[i] = i ? g_chance.chance() * t.length * 0.6f : 0.0f, t.swell[i] = i ? 0.3f + 0.7f * g_chance.chance() : 1.0f;
        }
    }
    const bool thundering = g_thunders[0].age >= 0.0f || g_thunders[1].age >= 0.0f;
    if (volume <= 0.0f || (!thundering && wantRain <= 0.0f && wantWind <= 0.0f && g_rain < 1e-4f && g_wind < 1e-4f)) {
        g_rain = g_wind = 0.0f;
        return;
    }
    const float open = w.outdoors, gust = w.gust;
    const float hissK = poleAt(1500.0f), bodyK = poleAt(420.0f), rumbleK = poleAt(110.0f);
    const float windF = 2.0f * std::sin(3.14159265f * (170.0f + 260.0f * gust) / kRate), whistleF = 2.0f * std::sin(3.14159265f * (520.0f + 540.0f * gust) / kRate);
    for (uint32_t i = 0; i < frames; ++i) {
        g_rain += (wantRain - g_rain) * 4e-5f, g_wind += (wantWind - g_wind) * 4e-5f, g_open += (open - g_open) * 6e-5f;
        // Under a roof the rain is duller and softer: it drums above.
        const float wallK = 0.04f + 0.80f * g_open * g_open, near_ = 0.55f + 0.45f * g_open;
        float* out = samples + size_t(i) * 6;
        float thunder[2]{};
        for (Thunder& t : g_thunders) {
            if (t.age < 0.0f) continue;
            t.age += 1.0f / kRate;
            if (t.age > t.length + 3.0f) { t.age = -1.0f; continue; }
            float level = 0.0f;
            for (int k = 0; k < 7; ++k) {
                const float since = t.age - t.swellAt[k];
                if (since > 0.0f) level += t.swell[k] * (std::min)(since / 0.05f, 1.0f) * std::exp(-since * 1.5f);
            }
            const float crack = t.loud > 0.6f ? (t.loud - 0.6f) * 2.0f * std::exp(-t.age * 7.0f) : 0.0f;
            const float k1 = poleAt(70.0f + 260.0f * t.loud * std::exp(-t.age * 0.8f));
            for (int c = 0; c < 2; ++c) {
                const float white = g_chance.next();
                const float deep = t.deeper[c].pass(t.deep[c].pass(white, k1), k1);
                thunder[c] += deep * level * (0.6f + 1.9f * t.loud) * 1.6f + t.crack[c].pass(white, 0.35f) * crack * 0.35f;
            }
            const float pan = 0.25f * t.side;
            thunder[0] *= 1.0f - pan, thunder[1] *= 1.0f + pan;
        }
        for (int e = 0; e < 4; ++e) {
            Ear& ear = g_ears[e];
            const float white = ear.noise.next();
            const float low = ear.hiss.pass(white, hissK), high = white - low;
            const float body = ear.body.pass(white, bodyK), deep = ear.rumble.pass(white, rumbleK);
            float rain = high * 0.085f + body * 0.21f + deep * 0.22f;
            if (rains && g_chance.state % 4001u == unsigned(e)) {  // a drop close by
                Ear::Drip& d = ear.drip[g_chance.state / 4001u % 3];
                const float hertz = 900.0f + 2600.0f * ear.noise.chance();
                d.turn = 2.0f * std::cos(kTurn * hertz / kRate), d.fall = 0.9955f + 0.003f * ear.noise.chance();
                d.a = 0.030f * ear.noise.chance() * std::sin(kTurn * hertz / kRate), d.b = 0.0f;
            }
            for (Ear::Drip& d : ear.drip) {
                if (d.a == 0.0f && d.b == 0.0f) continue;
                const float next = d.fall * (d.turn * d.a - d.fall * d.b);
                d.b = d.a, d.a = std::fabs(next) < 1e-6f && std::fabs(d.b) < 1e-6f ? 0.0f : next;
                rain += d.a;
            }
            g_chance.next();
            const float wind = ear.wind.pass(white, windF, 0.55f) * 0.20f + ear.whistle.pass(white, whistleF, 0.22f) * 0.022f * gust;
            float sum = rain * g_rain * near_ + wind * g_wind * (0.35f + 0.65f * gust) * near_;
            sum += thunder[e & 1] * (e < 2 ? 0.5f : 0.35f) * (0.45f + 0.55f * g_open);
            sum = ear.wall.pass(sum, wallK);
            float& channel = out[kOut[e]];
            channel += sum * volume;
            // Only what would be cut off is bent.
            const float size = std::fabs(channel);
            if (size > 0.9f) channel = std::copysign(0.9f + 0.1f * std::tanh((size - 0.9f) * 10.0f), channel);
        }
    }
}

}  // namespace tz::audio
