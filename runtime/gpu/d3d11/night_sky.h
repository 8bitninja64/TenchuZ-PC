#pragma once
// New skies ([graphics] sky): a starry night, a full moon behind thin clouds and a stormy sky. They are
// painted in place of the title's own sky (the same draw with another pixel shader), so everything the
// title draws in front of it, its water's reflection included, still works. Everything is worked out from
// noise made here: no pictures, no game art.
#include <d3d11.h>

namespace tz::gpu {

class NightSky {
public:
    enum Kind { Original = 0, Starry = 1, FullMoon = 2, Stormy = 3 };
    // Layout of cbuffer Sky in the shader.
    struct Constants {
        float world[3][4];   // (x * w, y * w, w) of a pixel -> the way from the eye to it
        float pixel[4];      // 2 / the target's size, the kind, seconds
        float moon[4];       // the way to the moon; its size
        float flash[4];      // the way to the lightning, level; how bright it is
        float bolt[4];       // the bolt's brightness, its seed; the sky's brightness, clouds drift
        float air[4];        // the color the stage fades to in the distance, linear
    };
    // Makes the noise and the shader (a few hundred ms: on a thread). Once.
    static ID3D11PixelShader* createShader(ID3D11Device* device);
    static ID3D11ShaderResourceView* createNoise(ID3D11Device* device);
    static const char* source();
};

}  // namespace tz::gpu
