#pragma once
// Rain, snow and storms ([weather] in TenchuZ.ini), drawn into the finished scene before the title's bloom
// and its HUD: falling drops and flakes that stop at whatever is in front of them and at roofs, the splashes
// of the drops, the veil of rain or snow over what is far away, and the light of a lightning on the world.
// (Wet and white ground is part of the world's own shader: shader_cache remasteredSurface.)
#include <d3d11.h>

#include <cstdint>
#include <string>

namespace tz::gpu {

struct Projection;
struct Orientation;
struct StageShape;

class WeatherEffects {
public:
    // Makes the shaders and the roof map when they are first needed, on a thread. False until they are there.
    bool ready(ID3D11Device* device, ID3D11DeviceContext* context);
    // The scene with the weather in it, or nullptr when nothing falls. scene: RGBA8, depth: its depth resolve.
    ID3D11ShaderResourceView* draw(ID3D11ShaderResourceView* scene, ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthView,
                                   const Projection& camera, const Orientation& view, const float (&air)[3], bool swapped);
    // The heights of the stage's roofs for the shaders (texture, and how to look a place up in it); null = none.
    ID3D11ShaderResourceView* roofs(float (&where)[4]);
    static std::string source(const char* entry);  // for shader_cache::prepare
    struct Pass { const char *entry, *profile; };
    static const Pass* passes(int& count);

private:
    bool ensureTargets(UINT width, UINT height);
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    struct Shaders;
    Shaders* shaders_ = nullptr;
    ID3D11Buffer* constants_ = nullptr;
    ID3D11SamplerState* clamp_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11RasterizerState* raster_ = nullptr;
    ID3D11Texture2D* picture_ = nullptr;
    ID3D11RenderTargetView* pictureTarget_ = nullptr;
    ID3D11ShaderResourceView* pictureView_ = nullptr;
    ID3D11Texture2D* small_ = nullptr;  // the scene at 64 x 32 with mips: how bright it is here
    ID3D11RenderTargetView* smallTarget_ = nullptr;
    ID3D11ShaderResourceView* smallView_ = nullptr;
    UINT width_ = 0, height_ = 0;
    ID3D11Texture2D* roof_ = nullptr;
    ID3D11ShaderResourceView* roofView_ = nullptr;
    uint32_t roofNumber_ = 0;
    float roofWhere_[4]{};
};

}  // namespace tz::gpu
