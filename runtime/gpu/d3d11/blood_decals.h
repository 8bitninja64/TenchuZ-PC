#pragma once
// Blood on what the picture shows. The title draws its pools (and kernel/blood_splatter.cpp its splats)
// as flat squares lying on the collision surface. That is not quite the ground the player sees: the
// squares flicker against it, float over it and reach past ledges. For the squares that publish() names,
// the renderer draws a flat box around each one instead: every pixel in it looks up the scene's depth,
// finds the point that is visible there, and takes the blood from that point's place in the square.
// Points too far off the square's plane, or on surfaces turned away from it, get none.
#include "gpu/blood_place.h"

#include <d3d11.h>
#include <cstdint>
#include <vector>

namespace tz::gpu {

class BloodDecals {
public:
    struct Quad {
        float corner[4][3];
        float color[4];
        float uv[4][2];
        float foot[3];  // as in Place
        float center[3], speed[3], drop;
    };
    using Place = BloodPlace;
    // Any thread: this frame's pools, splats and footprints (replaces the last list).
    static void publish(std::vector<Place> places);
    static bool published(Quad& quad);  // fills in foot to drop

    void initialize(ID3D11Device* device, ID3D11DeviceContext* context);
    // The caller has bound the color targets (no depth), the viewport, the scissor and the blend state,
    // and binds its own pipeline again afterwards. toClip: rows of world -> D3D clip space. False: not
    // drawn, nothing changed.
    bool ready(bool multisampled) const;  // false: the title's own flat drawing has to do
    bool draw(const std::vector<Quad>& quads, const float (&toClip)[4][4], float width, float height,
              ID3D11ShaderResourceView* depth, bool multisampled, ID3D11ShaderResourceView* picture,
              const float (&pictureScale)[2], uint32_t swizzle);
    // The squares with a drop, as streaks along their speed; the same terms.
    void drawDrops(const std::vector<Quad>& quads, const float (&toClip)[4][4], float width, float height,
                   ID3D11ShaderResourceView* depth, bool multisampled);

private:
    ID3D11VertexShader* dropVertex_ = nullptr;
    ID3D11PixelShader* dropPixel_[2]{};
    ID3D11Buffer* dropConstants_ = nullptr;
    ID3D11BlendState* dropBlend_ = nullptr;
    ID3D11RasterizerState* dropRaster_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11VertexShader* vertex_ = nullptr;
    ID3D11PixelShader* pixel_[2]{};  // single-sample depth, multisampled depth
    ID3D11Buffer* constants_ = nullptr;
    ID3D11SamplerState* sampler_ = nullptr;
    ID3D11RasterizerState* raster_[2]{};  // culling one winding or the other
};

}  // namespace tz::gpu
