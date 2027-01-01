#pragma once
// Light and shadows in real time ([graphics] real_time_light): rays through the stage's triangles (gpu/ray_tree.h)
// and the characters' limbs find what each lantern, candle and fire reaches, and with "high" also the light
// that bounces off walls. Worked out for the finished scene from its depth, at the title's own resolution,
// gathered over some frames, smoothed, and multiplied into the picture before its bloom.
#include <d3d11.h>

#include <cstdint>
#include <string>

namespace tz::gpu {

struct Projection;
struct Orientation;

class RayLight {
public:
    bool ready(ID3D11Device* device, ID3D11DeviceContext* context);  // makes the shaders first, on a thread
    // The scene in the new light, or nullptr. scene: RGBA8, depth: its depth resolve. frame: which one this is.
    ID3D11ShaderResourceView* draw(ID3D11ShaderResourceView* scene, ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthView,
                                   const Projection& camera, const Orientation& view, uint64_t frame, bool swapped);
    static std::string source(const char* entry);  // for shader_cache::prepare
    static constexpr const char* kEntries[] = {"psSurface", "psTrace", "psTraceLow", "psKeep", "psSmooth", "psLight"};

private:
    struct Target {
        ID3D11Texture2D* texture = nullptr;
        ID3D11RenderTargetView* target = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
    };
    bool make(Target& target, UINT width, UINT height, DXGI_FORMAT format);
    bool ensureTargets(UINT width, UINT height, UINT smallWidth, UINT smallHeight);
    bool ensureStage();
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    struct Shaders;
    Shaders* shaders_ = nullptr;
    ID3D11Buffer *constants_ = nullptr, *pass_ = nullptr;
    ID3D11SamplerState* clamp_ = nullptr;
    ID3D11RasterizerState* raster_ = nullptr;
    Target picture_, surface_[2], traced_[2], kept_[2][2], smooth_[2][2];
    UINT width_ = 0, height_ = 0, smallWidth_ = 0, smallHeight_ = 0;
    int now_ = 0;               // which of surface_ and kept_ is this frame's
    uint64_t lastFrame_ = 0;
    float before_[5][4]{};      // the camera of the frame before
    uint32_t stage_ = 0;        // the StageShape's number
    ID3D11Buffer *nodes_ = nullptr, *triangles_ = nullptr;
    ID3D11ShaderResourceView *nodesView_ = nullptr, *trianglesView_ = nullptr;
};

}  // namespace tz::gpu
