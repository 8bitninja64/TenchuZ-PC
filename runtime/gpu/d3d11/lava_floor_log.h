#pragma once
// lava_Floor_Log.txt (issue #3: training-stage floors glowing on AMD Radeon under Windows).
//
// When the game loads the training stage (DATA\SET\TUTORIAL.set), a few frames are captured
// 10, 25 and 45 s later: after every draw of such a frame an 8x8 grid of pixels is read back
// from the draw's color target, so the log shows which draw (shaders, constants, textures) first
// writes huge, infinite or NaN values or turns dark floor pixels white. Written next to
// TenchuZ.exe (the folder of TenchuZ.ini) for players to attach to the issue. Data only, no
// images. One frame per capture costs a short hitch (tens of milliseconds).
#include <d3d11.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tz::lavalog {

// Every game file the title opens (lower case, '/' separators, relative to game:\).
// Cheap: only stage set files (data/set/*.set) do anything.
void noteGameFile(const std::string& relativeLowerPath);

struct DrawDetails {
    uint32_t primitive = 0, count = 0;
    uint64_t vs = 0, ps = 0;
    uint32_t surfaceInfo = 0, colorInfo = 0, depthInfo = 0, depthControl = 0, colorMask = 0, blend = 0,
             colorControl = 0, alphaRef = 0, windowOffset = 0, modeControl = 0;
    std::array<uint32_t, 256 * 4> pixelConstants{};  // c256.. as raw float bits
    std::array<uint32_t, 8> bools{};
    struct Fetch {
        uint32_t constant = 0;
        std::array<uint32_t, 6> words{};
    };
    std::vector<Fetch> fetches;      // the pixel shader's texture fetch constants
    std::vector<std::string> views;  // what is bound to t0.. (size, format, samples)
};

class Recorder {
public:
    Recorder(ID3D11Device* device, ID3D11DeviceContext* context);
    ~Recorder();
    // True while the current frame is being captured: call afterDraw after each draw.
    bool capturing() const { return capturing_; }
    // texture: the draw's first color target; scratch: its single-sample copy (multisampled targets).
    void afterDraw(DrawDetails&& details, ID3D11Texture2D* texture, ID3D11Texture2D* scratch, UINT samples,
                   DXGI_FORMAT format);
    // At every swap: finishes a captured frame (writes the log) and starts the next one when due.
    void endFrame(uint64_t frame);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool capturing_ = false;
};

}  // namespace tz::lavalog
