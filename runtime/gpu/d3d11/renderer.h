#pragma once
// Direct3D 11 backend for the Xenos command processor.
// All methods run on the command processor thread, which owns the context.
#include <string>
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <cstdint>
#include <utility>

namespace tz::gpu {

// The 3D scene's depth for the color grading's haze: the scene depth resolve (R32G32, y = the
// k_24_8_FLOAT reading) and the camera projection that turns it into a view distance. For haze that
// thins with height: how far a pixel (x, y in clip space) rises per unit of view distance is
// rise[0] * x + rise[1] * y + rise[2], and the eye is eyeHeight above the stage's ground.
struct SceneDepth {
    ID3D11ShaderResourceView* view = nullptr;
    float projA = 0, projB = 0, depthScale = 1, depthOffset = 0;  // z_ndc = a + b / z; stored = scale * z_ndc + offset
    bool hasHeight = false;
    float rise[3] = {}, eyeHeight = 0;
};

class D3D11Renderer {
public:
    bool initialize(HWND window);
    bool ready() const { return context_ != nullptr; }
    ID3D11Device* device() const { return device_; }
    ID3D11DeviceContext* context() const { return context_; }

    // Shows a frame. `source` is the front buffer contents when available;
    // `swapRedBlue` is set when it was resolved with red and blue exchanged. `sceneOnly`
    // (HDR output, color grading or FSR 1) is the same image before the HUD was drawn, without the
    // swap; `depth` (haze) the scene's depth.
    void present(ID3D11ShaderResourceView* source, bool swapRedBlue = false,
                 ID3D11ShaderResourceView* sceneOnly = nullptr, const SceneDepth* depth = nullptr);
    // Shows the last frame again (the F1 menu over a paused game).
    void presentAgain();
    // True while the swap chain is HDR10 (frames then want a sceneOnly image).
    bool hdrOutput() const { return hdr_; }
    // True when frames should come with a sceneOnly image: HDR output, color grading or FSR 1.
    bool wantsSceneOnly() const;
    // True when Present's vsync interval holds frames at the frame rate limit.
    bool pacedByVsync() const;
    // True when the last captured frame looked like a flicker frame (trace 'flickerlog').
    bool takeSuspicious() { return std::exchange(lastCaptureSuspicious_, false); }

private:
    // HDR10 output (settings hdr, with Windows HDR on for the window's monitor): the game
    // image and the F1 menu are drawn into SDR textures, then expanded into the HDR back
    // buffer (inverse tone map, Rec.2020, PQ). Otherwise frames go to the back buffer as before.
    void updateHdr();
    bool monitorHdr();
    void createHdrTextures();
    void releaseHdrTextures();
    // ResizeBuffers fails while a view of a swap chain buffer is still bound.
    void unbindBackBuffer();
    // Paper white and peak in nits: the settings, or for 0 (auto) the display's values.
    void hdrLevels(float& paperWhite, float& peak) const;
    void updateHdrMetadata(float paperWhite, float peak);
    bool hdr_ = false;  // the swap chain is HDR10 now
    // DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING when the system supports it: with vsync off, a
    // borderless fullscreen window (independent flip) is otherwise held to the refresh rate.
    UINT swapChainFlags_ = 0;
    // Output enumeration for monitorHdr, kept until DXGI marks the factory stale or the
    // window moves to another monitor (enumerating every adapter costs milliseconds).
    IDXGIFactory1* outputFactory_ = nullptr;
    HMONITOR outputMonitor_ = nullptr;
    bool monitorHdr_ = false;
    float monitorPeakNits_ = 0.0f;  // DXGI_OUTPUT_DESC1::MaxLuminance (from the EDID)
    float sdrWhiteNits_ = 200.0f;   // Windows "SDR content brightness" for that monitor
    float metadataPaperWhite_ = -1.0f, metadataPeak_ = -1.0f;  // last HDR10 metadata sent
    DXGI_FORMAT backBufferFormat_ = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID3D11Texture2D* sdr_ = nullptr;  // the game image (SDR, window size)
    ID3D11RenderTargetView* sdrView_ = nullptr;
    ID3D11ShaderResourceView* sdrResource_ = nullptr;
    ID3D11Texture2D* ui_ = nullptr;  // the F1 menu and FPS counter (premultiplied alpha)
    ID3D11RenderTargetView* uiView_ = nullptr;
    ID3D11ShaderResourceView* uiResource_ = nullptr;
    ID3D11PixelShader* hdrPixelShader_ = nullptr;
    ID3D11Buffer* hdrConstants_ = nullptr;
    ID3D11PixelShader* blitMaskedPixelShader_ = nullptr;  // the game image with the scene mask in alpha
    ID3D11PixelShader* blitScaledPixelShader_ = nullptr;  // SDR with a bicubic or box filter
    ID3D11Buffer* blitConstants_ = nullptr;
    ID3D11Texture1D* displayRampTexture_ = nullptr;  // the game's display ramp (gpu/display_ramp.h)
    ID3D11ShaderResourceView* displayRampView_ = nullptr;
    uint32_t displayRampGeneration_ = ~0u;
    bool displayRampActive_ = false;
    ID3D11ShaderResourceView* lastSceneOnly_ = nullptr;
    // Color grading ([color]): the game image graded where it still matches sceneOnly.
    ID3D11PixelShader* blitGradedPixelShader_ = nullptr;
    // FSR 1 ([display] upscale_filter = fsr): the scene before the HUD, enlarged to the window.
    bool ensureUpscaled();
    void releaseUpscaled();
    ID3D11PixelShader* easuPixelShader_ = nullptr;
    ID3D11RenderTargetView* upscaledTarget_ = nullptr;
    ID3D11ShaderResourceView* upscaledView_ = nullptr;
    UINT upscaledWidth_ = 0, upscaledHeight_ = 0;
    bool fsrScaling_ = false;  // chosen, and the window is larger than the game's picture
    SceneDepth lastDepth_;  // view held (AddRef) for presentAgain
    void resizeIfNeeded();
    uint32_t refreshRate() const;
    uint32_t syncInterval();
    uint32_t refresh_ = 0;
    bool lastCaptureSuspicious_ = false;
    // TENCHU_SCREENSHOTS=<dir>,<every N frames>[,latest] saves presented frames as BMP (the SDR
    // image), one file per frame or, with ",latest", only latest.bmp (overwritten);
    // a control-file shot also takes a repeated frame (the paused game under the menu, which is
    // drawn after the capture).
    void captureIfRequested(bool repeat, bool afterMenu = false);
    std::string menuShot_;  // shotui: captured after the menu is drawn
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGISwapChain1* swapChain_ = nullptr;
    ID3D11RenderTargetView* backBufferView_ = nullptr;
    ID3D11VertexShader* blitVertexShader_ = nullptr;
    ID3D11PixelShader* blitPixelShader_ = nullptr;
    ID3D11PixelShader* blitSwappedPixelShader_ = nullptr;
    ID3D11SamplerState* linearSampler_ = nullptr;
    HWND window_ = nullptr;
    UINT width_ = 0, height_ = 0;
    uint64_t frame_ = 0;
    ID3D11ShaderResourceView* lastSource_ = nullptr;
    bool lastSwapRedBlue_ = false;
    bool repeating_ = false;
    float fps_ = 0.0f;  // new game frames per second (F1 menu counter)
    void presentFrame(ID3D11ShaderResourceView* source, bool swapRedBlue, ID3D11ShaderResourceView* sceneOnly,
                      const SceneDepth* depth, bool repeat);
};

// The window the game renders into, created by the app's UI thread.
void setOutputWindow(HWND window);
HWND outputWindow();
// Called once on the command processor thread when the renderer cannot start (no usable GPU or
// driver). The app shows the reason and quits; without a handler the game runs on without a picture.
using RendererFailureHandler = void (*)();
void setRendererFailureHandler(RendererFailureHandler handler);
RendererFailureHandler rendererFailureHandler();

}  // namespace tz::gpu
