#include "xenos_backend.h"
#include "gpu/registers.h"
#include "gpu/d3d11/shader_cache.h"
#include "gpu/picture_fade.h"
#include "gpu/d3d11/night_sky.h"
#include "gpu/d3d11/ray_light.h"
#include "gpu/d3d11/round_outline.h"
#include "gpu/d3d11/weather_effects.h"
#include "gpu/stage_models.h"
#include "host/stage_ground.h"
#include "host/weather.h"
#include "gpu/d3d11/texture_cache.h"
#include "gpu/d3d11/blood_decals.h"
#include "gpu/d3d11/surface_maps.h"
#include "gpu/blade_blood.h"
#include "gpu/d3d11/post_effects.h"
#include "gpu/d3d11/lava_floor_log.h"
#include "gpu/d3d11/perf_log.h"
#include "kernel/kernel.h"
#include "kernel/control.h"
#include "host/overlay.h"
#include "host/settings.h"
#include "host/aspect.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <thread>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <filesystem>
#include <cmath>
#include <cstring>
#include <set>
#ifndef _WIN32
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tz::gpu {
namespace {

template <typename T> void release(T*& object) {
    if (object) object->Release();
    object = nullptr;
}

float asFloat(uint32_t bits) {
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}

uint32_t gpuSwap(uint32_t value, uint32_t endian) {
    switch (endian & 3) {
    case 1: return ((value << 8) & 0xFF00FF00) | ((value >> 8) & 0x00FF00FF);
    case 2: return _byteswap_ulong(value);
    case 3: return (value << 16) | (value >> 16);
    default: return value;
    }
}

// Layout of cbuffer SharedConstants in the translated shaders.
struct SharedConstants {
    uint32_t bools[8];
    uint32_t loops[32];
    uint32_t vertexEndian[16];
    uint32_t vertexBase[16];
    float textureSize[16][4];
    uint32_t textureSwizzle[16];
    float positionScale[4];
    float positionOffset[4];
    float alphaTest[4];
    float textureScale[16][2];
    uint32_t draw[4];
    float lighting[4];  // [color] light_sources (light maps, fetch constant 7): [0] gain - 1, [1] threshold
    float pictureFade[4];  // shader_cache blendPictures: the way to the next picture, how much of it
    float detail[4];       // shader_cache characterDetail: strength, 2 / the target's host size
    float blade[4][4];     // shader_cache bloodyBlade
    float surface[4];      // shader_cache remasteredSurface: strength
    float wet[4];          // the same, wet floors: strength, is there a last picture, 2 / the target's host size
    float wetWorld[3][4];    // a pixel's place in the world, as blade[0..2]
    float wetPicture[3][4];  // a place in the last picture: x, y, w
    float weather[4];        // the same, [weather]: how wet, how white, seconds, rain falling now
    float roofAt[4];         // where a place is in the map of roofs (weather_effects.h)
};

// Layout of cbuffer ClipConstants in the translated vertex shaders (user clip planes).
struct ClipConstants {
    float planes[6][4];
    uint32_t enabled[4];  // [0]: plane mask
};

// TENCHU_TRACE=flat: every pixel shader becomes flat magenta (geometry debugging).
const char* kFlatPixelShader = R"(
struct Interpolators { float4 position : SV_Position; float4 t[16] : TEXCOORD0; };
float4 main(Interpolators input) : SV_Target { return float4(1, 0, 1, 1); }
)";

// Resolve copy: reads source texels with an optional red/blue swap.
const char* kCopyShader = R"(
Texture2D<float4> source : register(t0);
cbuffer Copy : register(b0) { int2 sourceOrigin; int2 destOrigin; uint swap; uint3 unused; };
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps(float4 position : SV_Position) : SV_Target {
    float4 color = source.Load(int3(int2(position.xy) - destOrigin + sourceOrigin, 0));
    return swap ? color.bgra : color;
}
)";

// Depth resolve: the first sample's depth becomes an R32G32_FLOAT texel holding the two
// ways the GPU reads the 24 depth bits that a resolve copies out of EDRAM: x as a k_24_8
// fetch returns them (unorm), y as a k_24_8_FLOAT fetch returns them (a 20e4 float).
// bindTextures selects the channel by the fetch format. MULTISAMPLED selects the source
// type. Float depth buffers (D24FS8) hold 20e4 floats in EDRAM (`swap` carries that flag
// here), unorm ones (D24S8) 24-bit integers.
const char* kDepthCopyShader = R"(
#ifdef MULTISAMPLED
Texture2DMS<float> source : register(t0);
#else
Texture2D<float> source : register(t0);
#endif
cbuffer Copy : register(b0) { int2 sourceOrigin; int2 destOrigin; uint swap; uint3 unused; };
uint Float20e4Bits(float value) {
    uint bits = asuint(saturate(value));
    if (bits < 0x38800000u) {  // below the smallest normal 20e4 exponent
        uint shift = 113u - (bits >> 23);
        bits = shift < 24u ? (0x800000u | (bits & 0x7FFFFFu)) >> shift : 0u;
    } else {
        bits += 0xC8000000u;  // rebias the exponent from 127 to 15
    }
    return ((bits + 3u + ((bits >> 3) & 1u)) >> 3) & 0xFFFFFFu;
}
float Float20e4Value(uint bits) {
    uint exponent = bits >> 20, mantissa = bits & 0xFFFFFu;
    if (exponent == 0u) return float(mantissa) * exp2(-34.0);  // denormal: exact in float32
    return asfloat(((exponent + 112u) << 23) | (mantissa << 3));
}
float4 ps(float4 position : SV_Position) : SV_Target {
    int2 coord = int2(position.xy) - destOrigin + sourceOrigin;
#ifdef MULTISAMPLED
    float depth = source.Load(coord, 0);
#else
    float depth = source.Load(int3(coord, 0));
#endif
    uint bits = swap ? Float20e4Bits(depth) : uint(round(saturate(depth) * 16777215.0));
    float asUnorm = swap ? float(bits) / 16777215.0 : depth;
    return float4(asUnorm, Float20e4Value(bits), 0.0, 0.0);
}
)";

// Where the finer shadow map holds anything at all: 64 x 64 places of 16 original texels, each with the
// highest depth (nearest caster, 0 = none) found there, plus 1 (0 = not known). Receivers skip their filter by it (shader_cache).
const char* kShadowMaskShader = R"(
Texture2D<float2> map : register(t0);
cbuffer Copy : register(b0) { int scale; int3 unused; };
float ps(float4 position : SV_Position) : SV_Target {
    int width = 16 * scale;
    int2 first = int2(position.xy) * width;
    float most = 0.0;
    [loop] for (int y = 0; y < width; ++y)
        [loop] for (int x = 0; x < width; ++x) most = max(most, map.Load(int3(first + int2(x, y), 0)).y);
    return 1.0 + most;
}
)";
constexpr DXGI_FORMAT kResolvedDepthFormat = DXGI_FORMAT_R32G32_FLOAT;

// Expands Xenos rectangle lists: three corners in, the fourth extrapolated opposite
// the right-angle corner.
const char* kRectangleGeometryShader = R"(
struct Interpolators {
    float4 position : SV_Position;
    float4 t[16] : TEXCOORD0;
    float4 clip0 : SV_ClipDistance0;
    float2 clip1 : SV_ClipDistance1;
};
[maxvertexcount(4)]
void main(triangle Interpolators v[3], inout TriangleStream<Interpolators> stream) {
    float2 p0 = v[0].position.xy / v[0].position.w;
    float2 p1 = v[1].position.xy / v[1].position.w;
    float2 p2 = v[2].position.xy / v[2].position.w;
    // The corner whose edges are closest to perpendicular (normalized dot products).
    float c0 = abs(dot(normalize(p1 - p0), normalize(p2 - p0)));
    float c1 = abs(dot(normalize(p2 - p1), normalize(p0 - p1)));
    float c2 = abs(dot(normalize(p0 - p2), normalize(p1 - p2)));
    // Rotate (keeping the winding) so the right-angle corner comes first; ties keep v0.
    uint corner = c0 <= c1 + 1e-4 && c0 <= c2 + 1e-4 ? 0 : (c1 <= c2 ? 1 : 2);
    Interpolators a = v[corner], b = v[(corner + 1) % 3], c = v[(corner + 2) % 3];
    Interpolators fourth;
    fourth.position = b.position + c.position - a.position;
    [unroll] for (int i = 0; i < 16; ++i) fourth.t[i] = b.t[i] + c.t[i] - a.t[i];
    fourth.clip0 = b.clip0 + c.clip0 - a.clip0;
    fourth.clip1 = b.clip1 + c.clip1 - a.clip1;
    stream.Append(a);
    stream.Append(b);
    stream.Append(c);
    stream.Append(fourth);
}
)";

DXGI_FORMAT colorFormat(uint32_t format) {
    switch (format) {
    case 0: case 1: return DXGI_FORMAT_R8G8B8A8_UNORM;                // 8_8_8_8 (and gamma)
    case 2: case 10: return DXGI_FORMAT_R10G10B10A2_UNORM;            // 2_10_10_10
    case 3: case 12: return DXGI_FORMAT_R16G16B16A16_FLOAT;           // 2_10_10_10_FLOAT
    case 4: case 6: return DXGI_FORMAT_R16G16_FLOAT;                  // 16_16, 16_16_FLOAT
    case 5: case 7: return DXGI_FORMAT_R16G16B16A16_FLOAT;            // 16_16_16_16(_FLOAT)
    case 14: return DXGI_FORMAT_R32_FLOAT;
    case 15: return DXGI_FORMAT_R32G32_FLOAT;
    default: return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

D3D11_BLEND blendFactor(uint32_t factor) {
    switch (factor) {
    case 0: return D3D11_BLEND_ZERO;
    case 1: return D3D11_BLEND_ONE;
    case 4: return D3D11_BLEND_SRC_COLOR;
    case 5: return D3D11_BLEND_INV_SRC_COLOR;
    case 6: return D3D11_BLEND_SRC_ALPHA;
    case 7: return D3D11_BLEND_INV_SRC_ALPHA;
    case 8: return D3D11_BLEND_DEST_COLOR;
    case 9: return D3D11_BLEND_INV_DEST_COLOR;
    case 10: return D3D11_BLEND_DEST_ALPHA;
    case 11: return D3D11_BLEND_INV_DEST_ALPHA;
    case 12: case 14: return D3D11_BLEND_BLEND_FACTOR;
    case 13: case 15: return D3D11_BLEND_INV_BLEND_FACTOR;
    case 16: return D3D11_BLEND_SRC_ALPHA_SAT;
    default: return D3D11_BLEND_ONE;
    }
}

D3D11_BLEND alphaBlendFactor(uint32_t factor) {
    // Color factors are not valid for the alpha channel.
    switch (factor) {
    case 4: return D3D11_BLEND_SRC_ALPHA;
    case 5: return D3D11_BLEND_INV_SRC_ALPHA;
    case 8: return D3D11_BLEND_DEST_ALPHA;
    case 9: return D3D11_BLEND_INV_DEST_ALPHA;
    default: return blendFactor(factor);
    }
}

D3D11_BLEND_OP blendOperation(uint32_t operation) {
    switch (operation) {
    case 1: return D3D11_BLEND_OP_SUBTRACT;
    case 2: return D3D11_BLEND_OP_MIN;
    case 3: return D3D11_BLEND_OP_MAX;
    case 4: return D3D11_BLEND_OP_REV_SUBTRACT;
    default: return D3D11_BLEND_OP_ADD;
    }
}

D3D11_STENCIL_OP stencilOperation(uint32_t operation) {
    static const D3D11_STENCIL_OP operations[] = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_ZERO,
                                                  D3D11_STENCIL_OP_REPLACE, D3D11_STENCIL_OP_INCR_SAT,
                                                  D3D11_STENCIL_OP_DECR_SAT, D3D11_STENCIL_OP_INVERT,
                                                  D3D11_STENCIL_OP_INCR, D3D11_STENCIL_OP_DECR};
    return operations[operation & 7];
}

D3D11_COMPARISON_FUNC comparison(uint32_t function) {
    return D3D11_COMPARISON_FUNC(D3D11_COMPARISON_NEVER + (function & 7));
}

// The scene composite (DOF blur and bloom over the resolved scene, a full-screen rectangle
// into the 1280-pitch target): the last 3D draw of a gameplay frame; the HUD follows it
// in the same target, then the target is resolved to the front buffer.
constexpr uint64_t kSceneCompositeShader = shader_cache::kSceneComposite;
// The bloom chain's first step: 16 taps of the 1280x720 scene (fetch constant 1) into 320x180.
constexpr uint64_t kSkyShader = 0x24B4609EA06718B1ull;  // the sky's models, and other plain textured ones
constexpr uint64_t kBloomShrinkShader = 0x723D9B291D342106ull;
// Copies the finished 3D scene to the target the composite reads, one full-screen rectangle.
constexpr uint64_t kSceneCopyVertexShader = 0x327A2EFDD3DAD0BDull, kSceneCopyShader = 0xC148D5EC3D3F6D33ull;

}  // namespace

struct XenosBackend::Impl {
    D3D11Renderer& renderer;
    ID3D11Device* device;
    ID3D11DeviceContext* context;
    const std::atomic<uint32_t>* registers;
    ShaderSource shaderSource;

    uint32_t reg(uint32_t index) const { return registers[index].load(std::memory_order_relaxed); }

    // ---- Upload ring: vertex data and index lists, read as a raw buffer ----------
    static constexpr uint32_t kRingSize = 64 << 20;
    ID3D11Buffer* ring = nullptr;
    ID3D11ShaderResourceView* ringView = nullptr;
    uint32_t ringOffset = 0;
    uint64_t uploadedBytes = 0;  // per frame (trace 'hosttime')
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> vertexStats;  // trace 'vbstats
    uint8_t* ringMapped = nullptr;
    bool dynamicUploads = false;
    bool uploadErrorLogged = false;
    std::vector<uint8_t> uploadPadding;

    // ---- Guest memory mirror: physical memory on the GPU, uploaded per 4 KiB page ----
    // Vertex data is read from here in place: a page is uploaded once and write-watched
    // (Memory::watchPages), and re-uploaded only after the guest writes it. Pages the
    // title rewrites every frame (skinning, particles) would fault constantly, so those
    // are marked hot for a while and their streams are copied into the ring per draw
    // instead. TENCHU_TRACE=nomirror uses the ring for everything.
    ID3D11Buffer* mirror = nullptr;
    // Adreno 7xx reads at most 128 MB through one storage buffer (Turnip's maxStorageBufferRange,
    // a hardware limit there): a view of all 512 MB returned nothing and every picture stayed
    // black (issues #13, #20, #23). With mirrorWindowed the mirror is two 256 MB buffers (Windows'
    // D3D11 refuses partial views of a 512 MB one) and each draw binds one of six 128 MB windows,
    // 64 MB apart within a buffer; streams outside the draw's window go through the ring.
    // Used on Android; TENCHU_MIRROR_WINDOWS=1|0 overrides.
    static constexpr uint32_t kMirrorWindowSize = 128u << 20, kMirrorWindowStep = 64u << 20;
    static constexpr uint32_t kMirrorSplitSize = 256u << 20;
    static constexpr uint32_t kMirrorWindows = Memory::kPhysicalSize / kMirrorWindowStep;
    ID3D11Buffer* mirrorUpper = nullptr;  // windowed: physical memory from 256 MB; `mirror` holds the rest
    ID3D11ShaderResourceView* mirrorViews[kMirrorWindows] = {};  // by window start / step (3 and 7 unused)
    bool mirrorWindowed = false;
    uint32_t windowMisses = 0;  // streams and direct draws that did not fit one window
    void noteWindowMiss() {
        if (++windowMisses == 1 || windowMisses % 100000 == 0)
            logf("[d3d11] guest memory mirror: %u draws or streams outside one window, copied instead", windowMisses);
    }

    // The physical ranges one draw reads from the mirror, and the window that holds them.
    struct MirrorSpan {
        uint32_t low = ~0u, high = 0;
        uint32_t window() const {
            if (low == ~0u) return 0;
            const uint32_t step = low / kMirrorWindowStep;
            return step % 4 == 3 ? step - 1 : step;  // a buffer's last window starts 128 MB before its end
        }
        bool add(uint32_t physical, uint32_t size) {
            MirrorSpan grown{(std::min)(low, physical), (std::max)(high, physical + size)};
            if (grown.high - grown.window() * kMirrorWindowStep > kMirrorWindowSize) return false;
            *this = grown;
            return true;
        }
    };
    std::vector<uint8_t> pageUploads;      // re-uploads in the current window
    std::vector<uint8_t> pageSeen;         // uploaded at least once
    std::vector<uint64_t> pageHotUntil;    // frame number
    std::vector<uint64_t> hotBits;         // pages with pageHotUntil > frames, rebuilt per window
    uint64_t mirrorWindowStart = 0;
    uint64_t mirroredBytes = 0;            // per frame (trace 'hosttime')

    void createMirror() {
        if (traceEnabled("nomirror")) return;
        D3D11_BUFFER_DESC desc{};
        char value[8]{};
        if (GetEnvironmentVariableA("TENCHU_MIRROR_WINDOWS", value, sizeof(value))) mirrorWindowed = value[0] == '1';
#ifdef __ANDROID__
        else mirrorWindowed = true;
#endif
        desc.ByteWidth = mirrorWindowed ? kMirrorSplitSize : Memory::kPhysicalSize;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (FAILED(device->CreateBuffer(&desc, nullptr, &mirror)) ||
            (mirrorWindowed && FAILED(device->CreateBuffer(&desc, nullptr, &mirrorUpper)))) {
            release(mirror);
            logf("[d3d11] no guest memory mirror (512 MB buffer refused); vertex data goes through the ring");
            return;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R32_TYPELESS;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        view.BufferEx.NumElements = (mirrorWindowed ? kMirrorWindowSize : Memory::kPhysicalSize) / 4;
        view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        for (uint32_t i = 0; i < (mirrorWindowed ? kMirrorWindows : 1u); ++i) {
            if (i % 4 == 3) continue;
            view.BufferEx.FirstElement = i % 4 * (kMirrorWindowStep / 4);
            if (const HRESULT result = device->CreateShaderResourceView(i < 4 ? mirror : mirrorUpper, &view, &mirrorViews[i]);
                FAILED(result)) {
                logf("[d3d11] no view %u of the guest memory mirror (0x%08X); vertex data goes through the ring", i,
                     unsigned(result));
                for (auto*& created : mirrorViews) release(created);
                release(mirrorUpper);
                release(mirror);
                return;
            }
        }
        if (mirrorWindowed) logf("[d3d11] guest memory mirror: 128 MB windows");
        pageUploads.assign(Memory::kPhysicalPages, 0);
        pageSeen.assign(Memory::kPhysicalPages, 0);
        pageHotUntil.assign(Memory::kPhysicalPages, 0);
        hotBits.assign(Memory::kPhysicalPages / 64, 0);
    }

    bool rangeHot(uint32_t first, uint32_t last) const {
        for (uint32_t word = first >> 6; word <= last >> 6; ++word) {
            uint64_t bits = hotBits[word];
            if (word == first >> 6) bits &= ~0ull << (first & 63);
            if (word == last >> 6) bits &= ~0ull >> (63 - (last & 63));
            if (bits) return true;
        }
        return false;
    }

    // Makes [physical, physical + size) current in the mirror. False: the range has
    // hot pages (or there is no mirror) and should be copied into the ring.
    bool mirrorRange(uint32_t physical, uint32_t size) {
        if (!mirror || !size || uint64_t(physical) + size > Memory::kPhysicalSize) return false;
        const uint32_t first = physical >> 12, last = (physical + size - 1) >> 12;
        if (rangeHot(first, last)) return false;
        if (memory->rangeWatched(Memory::kWatchMirror, first, last)) return true;  // nothing written since the upload
        uint32_t run = 0;
        for (uint32_t page = first; page <= last + 1; ++page) {
            if (page <= last && !memory->pageWatched(Memory::kWatchMirror, page)) {
                ++run;
                continue;
            }
            if (!run) continue;
            const uint32_t runFirst = page - run;
            memory->watchPages(Memory::kWatchMirror, runFirst, run);  // before copying: later writes fault
            constexpr uint32_t kSplitPage = kMirrorSplitSize >> 12;
            for (uint32_t from = runFirst; from < page;) {
                const bool upper = mirrorWindowed && from >= kSplitPage;
                const uint32_t to = mirrorWindowed && !upper ? (std::min)(page, kSplitPage) : page;
                const uint32_t origin = upper ? kSplitPage : 0;
                const D3D11_BOX box{(from - origin) * 0x1000u, 0, 0, (to - origin) * 0x1000u, 1, 1};
                context->UpdateSubresource(upper ? mirrorUpper : mirror, 0, &box,
                                           memory->host(Memory::fromPhysical(from * 0x1000u)), 0, 0);
                from = to;
            }
            mirroredBytes += uint64_t(run) * 0x1000;
            for (uint32_t p = runFirst; p < page; ++p) {
                if (pageSeen[p] && pageUploads[p] < 255) ++pageUploads[p];
                pageSeen[p] = 1;
            }
            run = 0;
        }
        return true;
    }

    // Once per frame: pages re-uploaded in most frames of the last window turn hot.
    void updateHotPages() {
        if (!mirror || frames - mirrorWindowStart < 30) return;
        std::fill(hotBits.begin(), hotBits.end(), 0ull);
        for (uint32_t page = 0; page < Memory::kPhysicalPages; ++page) {
            if (pageUploads[page] >= 15) pageHotUntil[page] = frames + 1800;
            pageUploads[page] = 0;
            if (pageHotUntil[page] > frames) hotBits[page >> 6] |= 1ull << (page & 63);
        }
        mirrorWindowStart = frames;
    }

    bool beginUploads() {
        if (ringMapped) return true;
        if (!ring) return false;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const HRESULT result = context->Map(ring, 0,
            ringOffset == 0 ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped);
        if (FAILED(result) || !mapped.pData) {
            if (!uploadErrorLogged) {
                logf("[d3d11] GPU upload failed (0x%08X, device status 0x%08X); skipping affected draws",
                     unsigned(result), unsigned(device->GetDeviceRemovedReason()));
                uploadErrorLogged = true;
            }
            return false;
        }
        ringMapped = static_cast<uint8_t*>(mapped.pData);
        return true;
    }
    void endUploads() {
        if (!ringMapped) return;
        context->Unmap(ring, 0);
        ringMapped = nullptr;
    }
    // Starts a new ring generation now unless `total` bytes still fit, so that a
    // draw's uploads never straddle a wrap. Wrapping maps the ring with DISCARD,
    // which renames it: data copied before the wrap is not in the buffer the draw
    // then reads (one-frame garbage geometry in one tile).
    void reserveUploads(uint64_t total) {
        if (total <= kRingSize && ringOffset + total > kRingSize) {
            endUploads();
            ringOffset = 0;
        }
    }

    // Returns the byte offset of the copy, or ~0u if it does not fit.
    uint32_t upload(const void* data, uint32_t size) {
        const uint32_t dataSize = size;
        if (size > kRingSize || !ring || !ringView) return ~0u;
        size = (size + 15) & ~15u;
        if (ringOffset + size > kRingSize) {
            // Only reachable when a draw's uploads exceed the whole ring.
            logf("[d3d11] upload ring wrapped inside a draw");
            endUploads();
            ringOffset = 0;
        }
        const uint32_t offset = ringOffset;
        if (!size) return offset;
        if (dynamicUploads) {
            if (!beginUploads()) return ~0u;
            std::memcpy(ringMapped + offset, data, dataSize);
            std::memset(ringMapped + offset + dataSize, 0, size - dataSize);
        } else {
            // NO_OVERWRITE for shader-resource buffers is an optional D3D11.1
            // capability. DEFAULT + UpdateSubresource also works on 11.0 drivers.
            const void* source = data;
            if (size != dataSize) {
                uploadPadding.assign(size, 0);
                std::memcpy(uploadPadding.data(), data, dataSize);
                source = uploadPadding.data();
            }
            const D3D11_BOX box{offset, 0, 0, offset + size, 1, 1};
            context->UpdateSubresource(ring, 0, &box, source, 0, 0);
        }
        uploadedBytes += size;
        ringOffset += size;
        return offset;
    }

    // Diagnostic hashes (trace 'flickerlog').
    static uint64_t hashFloats(const float (&values)[256 * 4]) {
        uint64_t hash = 1469598103934665603ull;
        for (float value : values) {
            uint32_t bits;
            std::memcpy(&bits, &value, 4);
            hash = (hash ^ bits) * 1099511628211ull;
        }
        return hash;
    }

    static uint64_t sampleChecksum(const uint8_t* data, uint32_t size) {
        uint64_t hash = 1469598103934665603ull;
        const uint32_t words = size / 4;
        const uint32_t step = (std::max)(1u, words / 64);
        for (uint32_t i = 0; i < words; i += step) {
            uint32_t word;
            std::memcpy(&word, data + size_t(i) * 4, 4);
            hash = (hash ^ word) * 1099511628211ull;
        }
        return hash;
    }

    // ---- Constant buffers ------------------------------------------------------------
    ID3D11Buffer* vertexConstants = nullptr;
    // Last contents written to the constant buffers; filled with a NaN pattern at
    // start-up so the first draw always uploads.
    float lastVertexConstants[256 * 4], lastPixelConstants[256 * 4];
    std::vector<uint32_t> indexScratch, drawIndices;
    ID3D11Buffer* pixelConstants = nullptr;
    ID3D11Buffer* sharedConstants = nullptr;
    ID3D11Buffer* clipConstants = nullptr;

    ID3D11Buffer* createConstantBuffer(UINT size) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = size;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer* buffer = nullptr;
        device->CreateBuffer(&desc, nullptr, &buffer);
        return buffer;
    }
    uint32_t bufferWrites[3] = {};  // per frame (trace 'hosttime'): shared, vertex, pixel constants

    // Writes one of the three constant blocks (0 vertex, 1 pixel, 2 shared).
    void writeConstants(int slot, const void* data, UINT size) {
        bufferWrites[slot == 2 ? 0 : slot == 0 ? 1 : 2]++;
        writeBuffer(slot == 0 ? vertexConstants : slot == 1 ? pixelConstants : sharedConstants, data, size);
    }

    void writeBuffer(ID3D11Buffer* buffer, const void* data, size_t size) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
        std::memcpy(mapped.pData, data, size);
        context->Unmap(buffer, 0);
    }

    // ---- Shaders -------------------------------------------------------------------
    struct CompiledShader {
        ID3D11VertexShader* vertex = nullptr;
        ID3D11PixelShader* pixel = nullptr;
        ID3D11PixelShader* pixelAdjustable = nullptr;  // the scene composite with effect strengths
        ID3D11PixelShader* pixelCoverage = nullptr;    // the alpha test smoothed over the MSAA samples
        std::string coverageSource;                    // its HLSL until it is built
        ID3D11PixelShader* pixelBlend = nullptr;       // between two pictures of an animated texture
        std::string blendSource;                       // the same
        std::atomic<ID3D11PixelShader*> pixelDetail = nullptr;  // relief on characters, built by a worker
        std::atomic<ID3D11PixelShader*> pixelDetailCoverage = nullptr;  // with the smoothed alpha test
        std::string detailSource, detailCoverageSource;
        std::atomic<ID3D11PixelShader*> pixelBlade[2]{};  // blood on the sword; [1]: with the smoothed alpha test
        std::string bladeSource[2];
        std::atomic<ID3D11PixelShader*> pixelSurface[2]{};  // remastered surfaces, the same way
        std::string surfaceSource[2];
        bool skinned = false;                          // a vertex shader that moves its vertices with bones
        bool litCharacter = false;                     // a vertex shader with the lights the relief uses
        bool picksPicture = false;                     // a vertex shader that chooses the picture
        std::string roundSource;                       // a lit character's, for smooth_outlines (round_outline.h)
        std::atomic<ID3D11VertexShader*> vertexRound = nullptr;
        int vertexWords = 0;
        ID3D11GeometryShader* streamOut = nullptr;  // TENCHU_PROBE_VS: captures SV_Position + t0
        xenos::ShaderInfo info;
        bool failed = false;
        std::atomic<bool> done{false};  // set by the compiling thread after everything above
    };
    // Entries never move (workers fill them in); the map itself belongs to the
    // command processor thread.
    std::unordered_map<uint64_t, std::unique_ptr<CompiledShader>> shaderCache;

    // Shaders compile on worker threads; a draw whose shader is not ready yet is
    // skipped: a short pop-in the first time a scene appears instead of a freeze
    // (the largest shaders take seconds in FXC). TENCHU_SYNC_SHADERS=1 compiles inline.
    struct ShaderJob {
        uint64_t hash = 0;
        xenos::ShaderType type{};
        std::vector<uint32_t> words;
        CompiledShader* entry = nullptr;
        std::string variant;  // set: only this variant, for *target
        std::atomic<ID3D11PixelShader*>* target = nullptr;
        bool round = false;  // the vertex shader of smooth_outlines
    };
    std::mutex shaderJobMutex;
    std::condition_variable shaderJobReady;
    std::deque<ShaderJob> shaderJobs;
    std::vector<std::thread> shaderWorkers;

    void shaderWorker() {
        // Below the game's threads: on a 4-thread CPU two busy compilers otherwise take time from
        // the frame and command processor threads (stutter in new areas, issue #9). The draws
        // waiting for a shader are skipped until it is ready either way.
        nameHostThread("shader-compile");
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
        setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 5);  // nice applies per thread on Linux
#endif
        for (;;) {
            ShaderJob job;
            {
                std::unique_lock lock(shaderJobMutex);
                shaderJobReady.wait(lock, [&] { return !shaderJobs.empty(); });
                job = std::move(shaderJobs.front());
                shaderJobs.pop_front();
            }
            if (!job.variant.empty()) {
                if (job.round) buildRound(job.variant, *job.entry, job.hash);
                else *job.target = buildVariant(job.variant, job.hash);
                continue;
            }
            build(job.hash, job.type, job.words, *job.entry);
            job.entry->done.store(true, std::memory_order_release);
        }
    }
    ID3D11GeometryShader* rectangleShader = nullptr;
    ID3D11PixelShader* flatShader = nullptr;
    ID3D11VertexShader* copyVertexShader = nullptr;
    ID3D11PixelShader* copyPixelShader = nullptr;
    ID3D11PixelShader* depthCopyShaders[2] = {};  // single-sample, multisampled source
    ID3D11Buffer* copyConstants = nullptr;
    ID3D11PixelShader* shadowMaskShader = nullptr;
    ID3D11RenderTargetView* shadowMaskTarget = nullptr;
    ID3D11ShaderResourceView* shadowMask = nullptr;  // null: receivers read 0, "not known"

    CompiledShader* shader(uint64_t hash, xenos::ShaderType type) {
        auto& slot = shaderCache[hash];
        if (!slot) {
            slot = std::make_unique<CompiledShader>();
            const auto* words = shaderSource(hash);
            if (!words) {
                slot->failed = true;
                slot->done = true;
                return nullptr;
            }
            static const bool synchronous = [] {
                char value[8]{};
                return GetEnvironmentVariableA("TENCHU_SYNC_SHADERS", value, sizeof(value)) && value[0] == '1';
            }();
            if (synchronous) {
                build(hash, type, *words, *slot);
                slot->done = true;
            } else {
                if (shaderWorkers.empty()) {
                    const unsigned count = std::clamp(std::thread::hardware_concurrency() / 2, 2u, 6u);
                    for (unsigned i = 0; i < count; ++i) shaderWorkers.emplace_back([this] { shaderWorker(); });
                    for (auto& worker : shaderWorkers) worker.detach();
                }
                {
                    std::lock_guard lock(shaderJobMutex);
                    shaderJobs.push_back({hash, type, *words, slot.get()});
                }
                shaderJobReady.notify_one();
            }
        }
        CompiledShader& entry = *slot;
        if (!entry.done.load(std::memory_order_acquire) || entry.failed) return nullptr;
        return &entry;
    }

    // Compiles HLSL, or loads its bytecode from the disk cache (shader_cache.h).
    ID3DBlob* compileCached(const std::string& hlsl, const char* profile, uint64_t hash, ID3DBlob** errors) {
        const auto start = std::chrono::steady_clock::now();
        bool loaded = false;
        ID3DBlob* code = shader_cache::compile(hlsl, profile, errors, &loaded);
        TZ_TRACE("compile", "[d3d11] %s %s shader %016llX in %.0f ms", loaded ? "loaded" : "compiled", profile,
                 (unsigned long long)hash,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        return code;
    }

    // Translates and compiles one shader into entry (any thread: the D3D11 device
    // is thread-safe for resource creation).
    void build(uint64_t hash, xenos::ShaderType type, const std::vector<uint32_t>& words, CompiledShader& entry) {
        auto translated = xenos::translate(xenos::decode(type, words));
        entry.info = translated.info;
        // TENCHU_PS_OVERRIDE=<hash>=<hlsl> replaces that pixel shader's color output, e.g. r[6].
        static const std::string override = [] {
            char value[256]{};
            return GetEnvironmentVariableA("TENCHU_PS_OVERRIDE", value, sizeof(value)) ? std::string(value) : std::string();
        }();
        if (type == xenos::ShaderType::Pixel && !override.empty()) {
            char prefix[20];
            snprintf(prefix, sizeof(prefix), "%016llX=", (unsigned long long)hash);
            const size_t at = translated.hlsl.find("    // Fixed-function alpha test");
            if (override.rfind(prefix, 0) == 0 && at != std::string::npos)
                // A leading '!' assigns all four components (alpha included).
                translated.hlsl.insert(at, override[17] == '!'
                                               ? "    oC[0] = " + override.substr(18) + ";\n"
                                               : "    oC[0] = float4((" + override.substr(17) + ").xyz, 1.0);\n");
        }
        if (!translated.error.empty())
            logf("[d3d11] shader %016llX: %s (translated anyway)", (unsigned long long)hash, translated.error.c_str());
        // TENCHU_DUMP_SHADERS=<dir>: writes each translated shader as <dir>/<hash>.vs/.ps.hlsl.
        static const std::wstring dumpDirectory = [] {
            wchar_t value[MAX_PATH]{};
            return GetEnvironmentVariableW(L"TENCHU_DUMP_SHADERS", value, MAX_PATH) ? std::wstring(value) : std::wstring();
        }();
        if (!dumpDirectory.empty()) {
            wchar_t name[40];
            swprintf(name, 40, L"\\%016llX.%ls.hlsl", (unsigned long long)hash, type == xenos::ShaderType::Pixel ? L"ps" : L"vs");
            if (std::FILE* file = _wfopen((dumpDirectory + name).c_str(), L"wb")) {
                std::fwrite(translated.hlsl.data(), 1, translated.hlsl.size(), file);
                std::fclose(file);
            }
        }
        ID3DBlob* code = nullptr;
        ID3DBlob* errors = nullptr;
        const bool pixel = type == xenos::ShaderType::Pixel;
        if (pixel && shadowScale)
            if (std::string source = shader_cache::fineShadows(translated.hlsl, translated.info); !source.empty())
                translated.hlsl = std::move(source);  // its variants below are made from it
        const char* profile = pixel ? "ps_5_0" : "vs_5_0";
        code = compileCached(translated.hlsl, profile, hash, &errors);
        if (!code) {
            logf("[d3d11] shader %016llX failed to compile: %s", (unsigned long long)hash,
                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            entry.failed = true;
        } else if (pixel) {
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &entry.pixel);
        } else {
            device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &entry.vertex);
            char probe[32]{};
            if (GetEnvironmentVariableA("TENCHU_PROBE_VS", probe, sizeof(probe)) && strtoull(probe, nullptr, 16) == hash) {
                const D3D11_SO_DECLARATION_ENTRY declaration[] = {{0, "SV_Position", 0, 0, 4, 0}, {0, "TEXCOORD", 0, 0, 4, 0}};
                const UINT stride = 32;
                device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(), declaration, 2,
                                                             &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr,
                                                             &entry.streamOut);
            }
        }
        release(code);
        release(errors);
        if (!pixel) {
            entry.picksPicture = shader_cache::picksPicture(translated.hlsl);
            entry.litCharacter = shader_cache::litCharacter(translated.hlsl);
            if (entry.litCharacter) entry.roundSource = RoundOutline::vertex(translated.hlsl), entry.vertexWords = RoundOutline::vertexWords(translated.hlsl);
            entry.skinned = translated.hlsl.find(") + a0, 0, 255)]") != std::string::npos;
        }
        if (!pixel || !entry.pixel) return;
        if (hash == kSceneCompositeShader) {
            // The scene composite with strengths for its bloom, blur and depth of field ([graphics]).
            const std::string source = shader_cache::adjustableComposite(translated.hlsl);
            if (source.empty()) logf("[d3d11] scene composite not recognized: its effect strengths have no effect");
            else entry.pixelAdjustable = buildVariant(source, hash);
        } else {
            entry.blendSource = shader_cache::blendPictures(translated.hlsl);
            entry.coverageSource = shader_cache::withCoverage(translated.hlsl);
            entry.detailSource = shader_cache::characterDetail(translated.hlsl, translated.info);
            if (!entry.detailSource.empty()) entry.detailCoverageSource = shader_cache::withCoverage(entry.detailSource);
            entry.bladeSource[0] = shader_cache::bloodyBlade(translated.hlsl);
            if (!entry.bladeSource[0].empty()) entry.bladeSource[1] = shader_cache::withCoverage(entry.bladeSource[0]);
            entry.surfaceSource[0] = shader_cache::remasteredSurface(translated.hlsl, translated.info);
            if (!entry.surfaceSource[0].empty()) entry.surfaceSource[1] = shader_cache::withCoverage(entry.surfaceSource[0]);
            if (host::settings().smoothCutouts) coverageShader(entry, hash);
        }
    }

    ID3D11PixelShader* buildVariant(const std::string& source, uint64_t hash) {
        ID3D11PixelShader* shader = nullptr;
        ID3DBlob* errors = nullptr;
        ID3DBlob* code = compileCached(source, "ps_5_0", hash, &errors);
        if (code) device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
        else
            logf("[d3d11] variant of shader %016llX failed to compile: %s", (unsigned long long)hash,
                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        release(code);
        release(errors);
        return shader;
    }

    // Smoother character outlines ([graphics] smooth_outlines, round_outline.h): a vertex shader for each of
    // the characters' ones, and one pair of shaders that splits and bends the triangles.
    RoundOutline roundOutline;
    std::mutex roundMutex;
    std::atomic<ID3D11HullShader*> hullShader = nullptr;
    std::atomic<ID3D11DomainShader*> domainShader = nullptr;
    void buildRound(const std::string& source, CompiledShader& entry, uint64_t hash) {
        const auto code = [&](const std::string& hlsl, const char* profile, auto create) {
            ID3DBlob* errors = nullptr;
            if (ID3DBlob* made = compileCached(hlsl, profile, hash, &errors)) create(made->GetBufferPointer(), made->GetBufferSize()), made->Release();
            else logf("[d3d11] %s for smooth outlines failed to compile: %s", profile, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            release(errors);
        };
        {
            std::lock_guard lock(roundMutex);
            if (!hullShader) code(RoundOutline::hull(), "hs_5_0", [&](const void* data, size_t size) {
                ID3D11HullShader* made = nullptr;
                device->CreateHullShader(data, size, nullptr, &made);
                hullShader = made;
            });
            if (!domainShader) code(RoundOutline::domain(), "ds_5_0", [&](const void* data, size_t size) {
                ID3D11DomainShader* made = nullptr;
                device->CreateDomainShader(data, size, nullptr, &made);
                domainShader = made;
            });
        }
        code(source, "vs_5_0", [&](const void* data, size_t size) {
            ID3D11VertexShader* made = nullptr;
            device->CreateVertexShader(data, size, nullptr, &made);
            entry.vertexRound = made;
        });
    }
    // The seams of this draw's mesh when all is ready for it, else null. Nothing here waits.
    ID3D11ShaderResourceView* roundSeams(CompiledShader& vs, uint64_t hash, const DrawRequest& request, uint32_t primitive, uint32_t count) {
        if (!vs.roundSource.empty() && !shaderWorkers.empty()) {
            ShaderJob job;
            job.hash = hash, job.entry = &vs, job.variant = std::move(vs.roundSource), job.round = true;
            vs.roundSource = {};
            {
                std::lock_guard lock(shaderJobMutex);
                shaderJobs.push_front(std::move(job));
            }
            shaderJobReady.notify_one();
        }
        if (!vs.vertexRound || !hullShader || !domainShader || vs.info.vertexFetchConstants.empty() || vs.vertexWords < 9) return nullptr;
        const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + vs.info.vertexFetchConstants[0] * 2;
        const uint32_t address = reg(base) & 0x1FFFFFFC, size = ((reg(base + 1) >> 2) & 0xFFFFFF) * 4, offset = reg(reg::VGT_INDX_OFFSET);
        const uint8_t* vertices = memory->host(Memory::fromPhysical(address));
        uint64_t key = sampleChecksum(vertices, (std::min)(size, 0x100000u));
        for (const uint64_t part : {uint64_t(address), uint64_t(size), uint64_t(request.indexBase), uint64_t(count), uint64_t(offset), uint64_t(primitive)})
            key = (key ^ part) * 1099511628211ull;
        if (roundOutline.asked(key)) return roundOutline.known(key);
        std::vector<uint32_t> list;
        D3D11_PRIMITIVE_TOPOLOGY kind{};
        bool rectangles = false;
        if (!buildIndices(request, primitive, count, list, kind, rectangles) || list.empty()) return nullptr;
        uint32_t last = 0;
        for (uint32_t& i : list) i += offset, last = (std::max)(last, i);
        const uint64_t bytes = (uint64_t(last) + 1) * uint64_t(vs.vertexWords) * 4;
        if (bytes > size) return nullptr;
        return roundOutline.seams(device, {key, vertices, uint32_t(bytes), reg(base + 1) & 3, vs.vertexWords}, list);
    }

    // The shader with a smoothed alpha test ([graphics] smooth_cutouts), built when first needed; null
    // when it has none.
    ID3D11PixelShader* coverageShader(CompiledShader& entry, uint64_t hash) {
        if (!entry.coverageSource.empty()) {
            entry.pixelCoverage = buildVariant(entry.coverageSource, hash);
            entry.coverageSource = {};
        }
        return entry.pixelCoverage;
    }

    // Relief on characters ([graphics] character_detail). Built by a worker, null until then: three of them
    // in one draw were a frame of 0.6 s.
    ID3D11PixelShader* detailShader(CompiledShader& entry, uint64_t hash, bool smoothedTest) {
        return smoothedTest ? workerVariant(entry, hash, entry.detailCoverageSource, entry.pixelDetailCoverage)
                            : workerVariant(entry, hash, entry.detailSource, entry.pixelDetail);
    }

    // Blood on the player's sword ([extras] bloody_sword). Built by a worker, null until then: it is first
    // needed as a kill strikes, and after a long frame the title skips what its animation does at that
    // moment (the kill then had no blood at all).
    ID3D11PixelShader* bladeShader(CompiledShader& entry, uint64_t hash, bool smoothedTest) {
        return workerVariant(entry, hash, entry.bladeSource[smoothedTest], entry.pixelBlade[smoothedTest]);
    }
    ID3D11PixelShader* workerVariant(CompiledShader& entry, uint64_t hash, std::string& source, std::atomic<ID3D11PixelShader*>& target) {
        if (!source.empty()) {
            if (shaderWorkers.empty()) {
                target = buildVariant(source, hash);
            } else {
                ShaderJob job;
                job.hash = hash, job.entry = &entry, job.variant = std::move(source), job.target = &target;
                {
                    std::lock_guard lock(shaderJobMutex);
                    shaderJobs.push_front(std::move(job));
                }
                shaderJobReady.notify_one();
            }
            source = {};
        }
        return target;
    }
    // Is this draw the sword in the player's hand, with blood on it? Fills in what the shader needs.
    bool stainBlade(const CompiledShader& vs, SharedConstants& shared, uint32_t width, uint32_t height) {
        const float* c = reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X;
        BladeStain stain;
        if (vs.info.vertexFetchConstants.empty() || !BladeBlood::find(c + 8 * 4, stain)) return false;
        // How long it is: the farthest vertex along -z (position first in each vertex of eight words).
        const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + vs.info.vertexFetchConstants[0] * 2;
        const uint32_t address = reg(base) & ~3u, endian = reg(base + 1) & 3, size = ((reg(base + 1) >> 2) & 0xFFFFFF) * 4;
        if (address != bladeAddress[stain.hand]) {
            float tip = 0.0f;
            const uint8_t* data = memory->host(Memory::fromPhysical(address));
            for (uint32_t at = 0; at + 32 <= (std::min)(size, 64u * 1024u); at += 32) {
                uint32_t raw;
                std::memcpy(&raw, data + at + 8, 4);
                tip = (std::max)(tip, -asFloat(gpuSwap(raw, endian)));
            }
            bladeAddress[stain.hand] = address, bladeLength[stain.hand] = tip;
        }
        const float length = bladeLength[stain.hand];
        if (!(length > 25.0f && length < 250.0f)) return false;  // something else in the hand
        BladeBlood::length[stain.hand] = length, BladeBlood::seen[stain.hand] = true;
        if (!unproject(c, shared, shared.blade)) return false;
        shared.blade[3][0] = stain.amount, shared.blade[3][1] = length;
        shared.blade[3][2] = 2.0f / float(scaledX(width)), shared.blade[3][3] = 2.0f / float(scaledY(height));
        return true;
    }
    // clip = x * c0 + y * c1 + z * c2 + c3, then the viewport: solved for x, y, z from its x, y and w.
    static bool unproject(const float* c, const SharedConstants& shared, float (*out)[4]) {
        double m[3][3], from[3];
        for (int k = 0; k < 4; ++k) {
            const double w = c[k * 4 + 3];
            const double row[3] = {c[k * 4] * double(shared.positionScale[0]) + shared.positionOffset[0] * w,
                                   c[k * 4 + 1] * double(shared.positionScale[1]) + shared.positionOffset[1] * w, w};
            for (int i = 0; i < 3; ++i) (k < 3 ? m[i][k] : from[i]) = row[i];
        }
        const auto minor = [&](int r, int k) {
            const int a = (r + 1) % 3, b = (r + 2) % 3, d = (k + 1) % 3, e = (k + 2) % 3;
            return m[a][d] * m[b][e] - m[a][e] * m[b][d];
        };
        const double whole = m[0][0] * minor(0, 0) + m[0][1] * minor(0, 1) + m[0][2] * minor(0, 2);
        if (std::fabs(whole) < 1e-9) return false;
        for (int k = 0; k < 3; ++k) {
            double rest = 0.0;
            for (int i = 0; i < 3; ++i) {
                const double value = minor(i, k) / whole;
                out[k][i] = float(value), rest -= value * from[i];
            }
            out[k][3] = float(rest);
        }
        return true;
    }
    uint32_t bladeAddress[2]{};
    float bladeLength[2]{};

    // The shader that blends two pictures of an animated texture ([graphics] smooth_caustics), the same way.
    ID3D11PixelShader* blendShader(CompiledShader& entry, uint64_t hash) {
        if (!entry.blendSource.empty()) {
            entry.pixelBlend = buildVariant(entry.blendSource, hash);
            entry.blendSource = {};
        }
        return entry.pixelBlend;
    }

    // ---- Resolution scaling ----------------------------------------------------------
    // Host render targets and resolved textures are renderScale times the guest
    // size; guest coordinates are scaled only where they meet host resources.
    // Below 1 (0.75 = 540p, 0.5 = 360p) for weak GPUs, upscaled at present.
    // Fractional at 1.5 (1080p): guest coordinates round to host pixels the same way
    // everywhere, so neighboring rectangles (tiles, resolves) still meet exactly.
    // Ultrawide (host/aspect.h): horizontally everything is wideFactor times wider still, so the
    // game's wider camera aspect lands on square host pixels (HUD and menus: squeezeX below).
    const float renderScale = std::clamp(host::settings().resolutionScale, 0.5f, 4.0f);
    const float wideFactor = host::wideFactor();
    const float renderScaleX = renderScale * wideFactor;
    LONG scaledX(LONG value) const { return LONG(std::lround(double(value) * renderScaleX)); }
    UINT scaledX(UINT value) const { return UINT(std::lround(double(value) * renderScaleX)); }
    LONG scaledY(LONG value) const { return LONG(std::lround(double(value) * renderScale)); }
    UINT scaledY(UINT value) const { return UINT(std::lround(double(value) * renderScale)); }
    D3D11_RECT scaled(const D3D11_RECT& rect) const {
        return {scaledX(rect.left), scaledY(rect.top), scaledX(rect.right), scaledY(rect.bottom)};
    }

    // [graphics] shadow_quality (applied at start): the shadow map's own scale, as fine as the
    // picture (high) or 4; 0 = the original look, the same scale as every target. The map is the
    // depth-only passes into a 560-pitch float surface, which color passes of that pitch use too: it
    // gets a target of its own, and its receivers a filter for the finer map (shader_cache fineShadows).
    const uint32_t shadowScale = shadowScaleFor(host::settings().shadowQuality);
    static constexpr uint32_t kShadowPitch = 560, kShadowSize = 1024;
    bool finerShadow(uint32_t pitch, uint32_t depthInfo) const { return shadowScale && pitch == kShadowPitch && ((depthInfo >> 16) & 1); }
    uint32_t shadowScaleFor(int quality) const {
        if (quality <= 0) return 0;
        return quality > 1 ? 4 : std::clamp(uint32_t(std::ceil(renderScale)), 1u, 4u);
    }
    // Where a caster lands in the shadow map, in its original pixels. The title reads the map one
    // pixel beside the place it draws to, and characters stand a little above the ground that is seen
    // (on the collision surface): their shadows began beside the feet. Characters, the skinned casters,
    // are moved by what lowering them would do, and keep their distance to the light.
    void createShadowMask() {
        ID3DBlob *code = nullptr, *errors = nullptr;
        if (SUCCEEDED(D3DCompile(kShadowMaskShader, strlen(kShadowMaskShader), "shadowmask", nullptr, nullptr, "ps", "ps_5_0", 0, 0,
                                 &code, &errors)))
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shadowMaskShader);
        else
            logf("[d3d11] shadow mask shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        release(code);
        release(errors);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = kShadowSize / 16;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* texture = nullptr;
        if (!shadowMaskShader || FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) return;
        if (SUCCEEDED(device->CreateRenderTargetView(texture, nullptr, &shadowMaskTarget)))
            device->CreateShaderResourceView(texture, nullptr, &shadowMask);
        release(texture);
    }
    // After each resolve of the finer map, with the resolve's own pipeline state still set.
    void drawShadowMask(ID3D11ShaderResourceView* map, const D3D11_VIEWPORT& drawn) {
        if (!shadowMask) return;
        ID3D11ShaderResourceView* none = nullptr;
        context->PSSetShaderResources(24, 1, &none);
        const int32_t constants[8] = {int32_t(shadowScale)};
        writeBuffer(copyConstants, constants, sizeof(constants));
        context->OMSetRenderTargets(1, &shadowMaskTarget, nullptr);
        const float cell = float(16 * shadowScale);  // the title fills the map in two halves
        const float left = std::floor(drawn.TopLeftX / cell), top = std::floor(drawn.TopLeftY / cell);
        const D3D11_VIEWPORT viewport{left, top, std::ceil((drawn.TopLeftX + drawn.Width) / cell) - left,
                                      std::ceil((drawn.TopLeftY + drawn.Height) / cell) - top, 0, 1};
        context->RSSetViewports(1, &viewport);
        context->PSSetShader(shadowMaskShader, nullptr, 0);
        context->PSSetShaderResources(0, 1, &map);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);  // or it could not be read
    }
    float shadowDepthUnit = 0.0f;  // what a game unit along the light changes in the receivers' comparison
    void alignShadow(bool character, const float (&scale)[3], float (&offset)[3]) {
        constexpr float kAboveGround = 4.0f;  // game units
        offset[0] += 1.0f;
        offset[1] += 1.0f;
        if (!character) return;
        const float* c = reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X;  // c0-c3: world to map
        float at[3] = {0.0f, 0.0f, 0.0f};
        if (host::g_playerKnown.load(std::memory_order_relaxed))
            for (int i = 0; i < 3; ++i) at[i] = host::g_playerPosition[i].load(std::memory_order_relaxed);
        const auto clip = [&](int i) { return at[0] * c[i] + at[1] * c[4 + i] + at[2] * c[8 + i] + c[12 + i]; };
        const float w = clip(3);
        if (!(w > 1.0f)) return;
        // The light's way through this place: where neither x nor y of the map change.
        float slope[3][3], way[3], length = 0.0f, change = 0.0f;
        for (int axis = 0; axis < 3; ++axis)
            for (int i = 0; i < 3; ++i) slope[axis][i] = c[i * 4 + axis] - clip(axis) / w * c[i * 4 + 3];
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            way[i] = slope[0][j] * slope[1][k] - slope[0][k] * slope[1][j];
            length += way[i] * way[i];
            change += way[i] * slope[2][i];
        }
        if (length > 0.0f) shadowDepthUnit = std::abs(change) / std::sqrt(length);
        for (int axis = 0; axis < 2; ++axis)
            offset[axis] -= std::clamp(kAboveGround * (c[4 + axis] - clip(axis) / w * c[7]) / w * scale[axis], -4.0f, 4.0f);
    }
    UINT hostX(UINT value, bool fine) const { return fine ? value * shadowScale : scaledX(value); }
    UINT hostY(UINT value, bool fine) const { return fine ? value * shadowScale : scaledY(value); }

    // ---- MSAA override -----------------------------------------------------------------
    // [graphics] msaa (applied at start): the host sample count of the title's 2x targets.
    // Target keys and guest sizes keep the title's count (the 640x1024 tile layout depends
    // on it). Every format a target can have must support the count, else it halves.
    const uint32_t msaaSamples = validatedMsaa();
    uint32_t validatedMsaa() const {
        uint32_t samples = uint32_t(host::settings().msaa);
        // The 640-pitch tiles are 640x1024 times the scale squared: at scale 3, 8x D32S8X24
        // depth alone takes about 380 MB.
        if (renderScale >= 3) samples = (std::min)(samples, 4u);
        static const DXGI_FORMAT formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
                                              DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                              DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
                                              DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D32_FLOAT_S8X24_UINT};
        auto supported = [&](uint32_t count) {
            for (const DXGI_FORMAT format : formats) {
                UINT levels = 0;
                if (FAILED(device->CheckMultisampleQualityLevels(format, count, &levels)) || !levels) return false;
            }
            return true;
        };
        for (; samples > 2; samples /= 2) {
            if (supported(samples)) break;
            logf("[d3d11] %ux MSAA is not supported for every target format", samples);
        }
        // 2x is optional in Vulkan (DXVK on lavapipe has 1x and 4x only): 4x, else none.
        if (samples == 2 && !supported(2)) {
            samples = supported(4) ? 4 : 1;
            logf("[d3d11] 2x MSAA is not supported for every target format");
        }
        if (samples != 2) logf("[d3d11] %ux MSAA for the title's 2x targets%s", samples, samples == 1 ? " (off)" : "");
        return samples;
    }

    // ---- Render targets (EDRAM) --------------------------------------------------
    // Each distinct EDRAM base/pitch/format/samples is a host render target.
    struct RenderTarget {
        ID3D11Texture2D* texture = nullptr;
        ID3D11RenderTargetView* color = nullptr;
        ID3D11DepthStencilView* depth = nullptr;
        // Single-sample copy used by resolves of multisampled targets.
        ID3D11Texture2D* resolveScratch = nullptr;
        ID3D11ShaderResourceView* resolveScratchView = nullptr;
        ID3D11ShaderResourceView* view = nullptr;  // single-sample targets only
        ID3D11ShaderResourceView* depthView = nullptr;  // depth targets (multisampled or not)
        UINT width = 0, height = 0, samples = 1;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool fine = false;  // the shadow map at shadowScale
    };
    std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, RenderTarget> renderTargets;

    RenderTarget* renderTarget(uint32_t base, uint32_t pitch, uint32_t format, uint32_t samples, bool isDepth, bool fine = false) {
        if (!pitch) return nullptr;
        if (fine) samples = 1;  // the title draws its map with 2x MSAA and keeps one sample; finer texels do more
        auto& target = renderTargets[{base, pitch, format, samples, fine ? 2u : uint32_t(isDepth)}];
        if (target.texture) return &target;
        target.fine = fine;
        // EDRAM is 2048 tiles of 80x16 samples. Size every target of a given pitch
        // and sample count alike: D3D11 needs color and depth bindings to match.
        const uint32_t tilesPerRow = (pitch + 79) / 80;
        const uint32_t height = (std::min)(2048u, 2048 / tilesPerRow * 16);
        D3D11_TEXTURE2D_DESC desc{};
        const uint32_t guestHeight = fine ? kShadowSize : (std::max)(16u, height / (samples >= 2 ? 2 : 1));
        const uint32_t hostSamples = samples == 2 ? msaaSamples : samples;
        desc.Width = hostX(UINT(pitch), fine);
        desc.Height = hostY(UINT(guestHeight), fine);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.SampleDesc.Count = hostSamples;
        desc.Usage = D3D11_USAGE_DEFAULT;
        if (isDepth) {
            // Typeless so depth resolves can read it.
            desc.Format = format ? DXGI_FORMAT_R32G8X24_TYPELESS : DXGI_FORMAT_R24G8_TYPELESS;
            desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        } else {
            desc.Format = colorFormat(format);
            desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        }
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &target.texture))) {
            logf("[d3d11] cannot create %ux%u render target", desc.Width, desc.Height);
            return nullptr;
        }
        if (isDepth) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
            dsv.Format = format ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D24_UNORM_S8_UINT;
            dsv.ViewDimension = hostSamples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
            if (FAILED(device->CreateDepthStencilView(target.texture, &dsv, &target.depth)))
                logf("[d3d11] cannot create depth view (format %u, %u samples)", format, samples);
            D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = format ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            srv.ViewDimension = hostSamples > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D.MipLevels = 1;
            if (FAILED(device->CreateShaderResourceView(target.texture, &srv, &target.depthView)))
                logf("[d3d11] cannot create depth shader view (format %u, %u samples)", format, samples);
            // New GPU memory is undefined: some drivers (AMD) hand back a freed texture's
            // contents. Start every target from zero, as other GPUs happen to (issue #3).
            if (target.depth) context->ClearDepthStencilView(target.depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);
        } else {
            device->CreateRenderTargetView(target.texture, nullptr, &target.color);
            if (target.color) {
                const float zero[4] = {0, 0, 0, 0};
                context->ClearRenderTargetView(target.color, zero);  // undefined otherwise (see above)
            }
            if (hostSamples > 1) {
                desc.SampleDesc.Count = 1;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                device->CreateTexture2D(&desc, nullptr, &target.resolveScratch);
                if (target.resolveScratch)
                    device->CreateShaderResourceView(target.resolveScratch, nullptr, &target.resolveScratchView);
            } else {
                device->CreateShaderResourceView(target.texture, nullptr, &target.view);
            }
        }
        target.width = pitch;
        target.height = guestHeight;
        target.samples = hostSamples;
        target.format = desc.Format;
        TZ_TRACE("rt", "[d3d11] %s target base %u pitch %u format %u samples %u (host %u) -> %ux%u",
                 isDepth ? "depth" : "color", base, pitch, format, samples, hostSamples, desc.Width, desc.Height);
        return &target;
    }

    // ---- Resolved textures (guest memory written by EDRAM copies) ------------------
    // A resolve destination is a whole tiled texture (RB_COPY_DEST_PITCH gives its
    // pitch and height); tiled resolves land at offsets inside it.
    struct ResolvedTexture {
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        UINT width = 0, height = 0;
        bool fine = false;  // the shadow map at shadowScale
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        uint32_t guestSize = 0;  // bytes covered in guest memory (tiled, 4 bytes per pixel)
        ID3D11RenderTargetView* target = nullptr;
        bool swapped = false;    // red and blue exchanged (RB_COPY_DEST_INFO bit 24)
        bool depth = false;      // a depth resolve (kResolvedDepthFormat: x k_24_8, y k_24_8_FLOAT)
    };

    // The swizzle a fetch applies to a depth resolve. The texture's x is the k_24_8 reading and
    // y the k_24_8_FLOAT one; the GPU returns one depth value, so selector X picks the fetch
    // format's channel and Y reads 0, as it did from the single-channel copy before.
    static uint32_t depthResolveSwizzle(uint32_t swizzle, uint32_t fetchFormat) {
        constexpr uint32_t kFloat24 = 23;  // k_24_8_FLOAT (k_24_8 is 22)
        uint32_t result = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            uint32_t select = (swizzle >> (i * 3)) & 7;
            if (select == 1) select = 4;  // constant 0
            else if (select == 0 && fetchFormat == kFloat24) select = 1;
            result |= select << (i * 3);
        }
        return result;
    }
    std::map<uint32_t, ResolvedTexture> resolved;  // by physical base address

    void discardResolved(std::map<uint32_t, ResolvedTexture>::iterator it) {
        release(it->second.target);
        release(it->second.view);
        release(it->second.texture);
        resolved.erase(it);
    }

    // Resolve copies live only on the host GPU. Once the CPU writes their guest
    // allocation (for example, loading UI artwork into a freed mission buffer),
    // the guest bytes take precedence over the old rendered image.
    bool validResolved(std::map<uint32_t, ResolvedTexture>::iterator it) {
        if (it == resolved.end() || !it->second.view) return false;
        if (memory->rangeWatched(Memory::kWatchResolves, it->first >> 12,
                                (it->first + it->second.guestSize - 1) >> 12)) return true;
        TZ_TRACE("texture", "[texture] discard overwritten resolve %08X", it->first);
        discardResolved(it);
        return false;
    }

    void watchResolved(uint32_t address, const ResolvedTexture& target) {
        const uint32_t first = address >> 12, last = (address + target.guestSize - 1) >> 12;
        // Rearming shared page bits must not make an older overlapping image
        // appear valid again. Partial tiled copies use the containing entry.
        for (auto it = resolved.begin(); it != resolved.end();) {
            auto old = it++;
            if (old->first != address && (old->first >> 12) <= last &&
                ((old->first + old->second.guestSize - 1) >> 12) >= first) discardResolved(old);
        }
        if (!memory->rangeWatched(Memory::kWatchResolves, first, last))
            memory->watchPages(Memory::kWatchResolves, first, last - first + 1);
    }

    // The resolved texture covering an address, and the pixel offset of that address.
    ResolvedTexture* containingResolved(uint32_t address, uint32_t& baseAddress, UINT& x, UINT& y) {
        auto it = resolved.upper_bound(address);
        if (it == resolved.begin()) return nullptr;
        --it;
        if (!validResolved(it)) return nullptr;
        if (!it->second.texture || address >= it->first + it->second.guestSize) return nullptr;
        // 32x32 macro tiles of 4 KiB, row-major across the 32-aligned width.
        const uint32_t macroTile = (address - it->first) / 4096;
        const uint32_t macroPerRow = (it->second.width + 31) / 32;
        x = (macroTile % macroPerRow) * 32;
        y = (macroTile / macroPerRow) * 32;
        baseAddress = it->first;
        return &it->second;
    }

    ResolvedTexture* resolvedTexture(uint32_t address, UINT width, UINT height, DXGI_FORMAT format, bool fine) {
        auto& entry = resolved[address];
        entry.guestSize = ((width + 31) & ~31u) * ((height + 31) & ~31u) * 4;
        if (entry.texture && (entry.width != width || entry.height != height || entry.format != format || entry.fine != fine)) {
            release(entry.target);
            release(entry.view);
            release(entry.texture);
        }
        if (!entry.texture) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = hostX(UINT(width), fine);
            desc.Height = hostY(UINT(height), fine);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &entry.texture))) return nullptr;
            device->CreateShaderResourceView(entry.texture, nullptr, &entry.view);
            device->CreateRenderTargetView(entry.texture, nullptr, &entry.target);
            if (entry.target) {
                // Parts a resolve never wrote read as zero on every GPU, not a freed texture's
                // leftovers (AMD; issue #3).
                const float zero[4] = {0, 0, 0, 0};
                context->ClearRenderTargetView(entry.target, zero);
            }
            entry.width = width;
            entry.height = height;
            entry.fine = fine;
            entry.format = format;
        }
        return &entry;
    }

    // ---- State objects ---------------------------------------------------------------
    std::map<std::array<uint32_t, 5>, ID3D11BlendState*> blendStates;
    std::map<std::pair<uint32_t, uint32_t>, ID3D11DepthStencilState*> depthStates;
    std::map<uint32_t, ID3D11RasterizerState*> rasterStates;
    std::map<uint32_t, ID3D11SamplerState*> samplers;
    TextureCache textures;
    // Remastered surfaces ([graphics] remastered_surfaces).
    SurfaceMaps surfaceMaps;
    ID3D11SamplerState* surfaceSampler = nullptr;
    // The material map of a world draw's color texture (fetch constant 2); null = draw it as the title does.
    ID3D11ShaderResourceView* surfaceMaterial() {
        if (!surfaceMaps.detail()) return nullptr;
        TextureFetch fetch;
        for (int i = 0; i < 6; ++i) fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + 2 * 6 + i);
        if (fetch.format() < 18 || fetch.format() > 20 || !textures.view(fetch)) return nullptr;
        const uint64_t hash = textures.lastHash();
        bool known = false;
        auto* view = surfaceMaps.material(hash, known);
        if (!known) surfaceMaps.request(hash, fetch.format(), fetch.width(), fetch.height(), textures.linearBlocks(fetch));
        return view;
    }
    // Wet floors ([graphics] wet_floors) mirror the last picture: its camera (x, y and w of a place in the
    // world) and the camera of this one, both taken from the floors' own draws.
    float wetCamera[3][4]{}, wetCameraBefore[3][4]{};
    // Rain and snow ([weather]), falling and on the ground.
    RayLight rayLight;
    WeatherEffects weatherEffects;
    ID3D11ShaderResourceView* roofMap = nullptr;
    float weatherNow[2][4]{};
    uint64_t weatherFrame = ~0ull;
    static bool weathered() {  // the ground is wet or white
        const host::weather::State& w = host::weather::g_state;
        return w.stage && (w.soaked > 0.0f || w.cover > 0.0f);
    }
    static bool keepsPicture() { return host::settings().wetFloors > 0 || (weathered() && host::weather::g_state.soaked > 0.0f); }
    uint64_t wetCameraFrame = ~0ull, wetSceneFrame = ~0ull;
    bool wetFloor(SharedConstants& shared, uint32_t width, uint32_t height) {
        const float* c = reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X;  // c0: to the picture, c8: to the world
        // Not the scene drawn upside down for the water's reflections.
        const float turn = c[0] * (c[5] * c[11] - c[7] * c[9]) - c[1] * (c[4] * c[11] - c[7] * c[8]) + c[3] * (c[4] * c[9] - c[5] * c[8]);
        if (!(turn > 0.0f) || !unproject(c, shared, shared.wetWorld)) return false;
        for (int lane = 0; lane < 4; ++lane) {
            const float at[3] = {shared.wetWorld[0][lane], shared.wetWorld[1][lane], shared.wetWorld[2][lane]};
            for (int i = 0; i < 3; ++i)
                shared.wetWorld[i][lane] = at[0] * c[32 + i] + at[1] * c[36 + i] + at[2] * c[40 + i] + (lane == 3 ? c[44 + i] : 0.0f);
        }
        // Most of a stage stands where it was made: its matrix is the camera's alone.
        static const float still[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        if (std::memcmp(c + 32, still, sizeof(still)) == 0) {
            for (int lane = 0; lane < 4; ++lane)
                wetCamera[0][lane] = c[lane * 4], wetCamera[1][lane] = c[lane * 4 + 1], wetCamera[2][lane] = c[lane * 4 + 3];
            wetCameraFrame = frames;
        }
        shared.wet[2] = 2.0f / float(scaledX(width)), shared.wet[3] = 2.0f / float(scaledY(height));
        if (weathered()) {
            const host::weather::State& w = host::weather::g_state;
            if (weatherFrame != frames) {  // once a frame: both tiles must match
                weatherFrame = frames;
                roofMap = weatherEffects.roofs(weatherNow[1]);
                weatherNow[0][0] = w.soaked, weatherNow[0][1] = w.cover, weatherNow[0][2] = std::fmod(float(w.seconds), 600.0f);
                weatherNow[0][3] = w.kind == host::weather::kSnow ? 0.0f : w.strength * float(host::settings().weatherAmount) / 100.0f;
            }
            std::memcpy(shared.weather, weatherNow, sizeof(weatherNow));
        }
        if (wetSceneFrame + 1 != frames || !keepsPicture()) return true;  // no last picture
        shared.wet[1] = 1.0f;
        std::memcpy(shared.wetPicture, wetCameraBefore, sizeof(wetCameraBefore));
        shared.wet[0] = float(host::settings().wetFloors) / 100.0f;
        return true;
    }
    // The scene composite: what the next frame's floors mirror.
    void keepWetScene(const xenos::ShaderInfo& info, UINT count) {
        if (wetCameraFrame != frames || wetSceneFrame == frames) return;
        ResolvedTexture *scene = nullptr, *depth = nullptr;
        for (UINT slot = 0; slot < count; ++slot) {
            if (info.textures[slot].fetchConstant == 2) scene = resolvedBinding(info, slot);
            if (info.textures[slot].fetchConstant == 3) depth = resolvedBinding(info, slot);
        }
        if (!scene || !depth || !depth->depth) return;
        TextureFetch fetch;
        for (int i = 0; i < 6; ++i) fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + 2 * 6 + i);
        if (postEffects.keepScene(scene->view, depth->texture, depth->view, (fetch.swizzle() & 7) == 2)) {
            std::memcpy(wetCameraBefore, wetCamera, sizeof(wetCamera));
            wetSceneFrame = frames;
        }
        forgetBoundState();  // the passes bound their own pipeline
    }
    // New skies ([weather] sky): the title's dome drawn with the shader of night_sky.h, its clouds left out.
    std::atomic<ID3D11PixelShader*> skyShader{nullptr};
    std::atomic<ID3D11ShaderResourceView*> skyNoise{nullptr};
    bool skyAsked = false;
    ID3D11Buffer* skyConstants = nullptr;
    float airColor[3] = {39 / 255.0f, 47 / 255.0f, 64 / 255.0f};  // what the title clears the scene to
    NightSky::Constants skyNow{};
    uint64_t skyFrame = ~0ull;
    bool skyReady() {
        if (!skyAsked) {
            skyAsked = true;
            D3D11_BUFFER_DESC desc{sizeof(NightSky::Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
            device->CreateBuffer(&desc, nullptr, &skyConstants);
            std::thread([this] {
                skyNoise = NightSky::createNoise(device);
                skyShader = NightSky::createShader(device);
            }).detach();
        }
        return skyConstants && skyNoise.load() && skyShader.load();
    }
    gpu::SkyPart skyPart(uint64_t psHash, const CompiledShader& vs) {
        if (!host::settings().sky || psHash != kSkyShader || vs.info.vertexFetchConstants.empty()) return gpu::SkyPart::None;
        const uint32_t address = reg(reg::SHADER_CONSTANT_FETCH_00_0 + vs.info.vertexFetchConstants[0] * 2) & 0x1FFFFFFC;
        const gpu::SkyPart part = gpu::skyPart(address);
        return part != gpu::SkyPart::None && skyReady() ? part : gpu::SkyPart::None;
    }
    // What the sky's shader needs for this draw. The weather is read once a frame: both tiles must match.
    bool skyView(const SharedConstants& shared, uint32_t width, uint32_t height) {
        const float* c = reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X;
        if (!unproject(c, shared, skyNow.world)) return false;
        if (skyFrame != frames) {
            skyFrame = frames;
            const host::weather::State& w = host::weather::g_state;
            skyNow.pixel[3] = w.seconds;
            const float x = gpu::g_stageSky.light[0], z = gpu::g_stageSky.light[2], level = std::sqrt(x * x + z * z);
            // The full moon stands where the stage's light comes from, low enough to be seen while playing.
            const float rise = 31.0f / 57.29578f;
            skyNow.moon[0] = (level > 0.01f ? x / level : 0.5f) * std::cos(rise);
            skyNow.moon[1] = std::sin(rise);
            skyNow.moon[2] = (level > 0.01f ? z / level : 0.866f) * std::cos(rise);
            skyNow.moon[3] = 0.024f;
            skyNow.flash[0] = w.flashX, skyNow.flash[1] = 0.0f, skyNow.flash[2] = w.flashZ, skyNow.flash[3] = w.flash;
            skyNow.bolt[0] = w.bolt, skyNow.bolt[1] = w.boltSeed, skyNow.bolt[2] = 1.0f;
            skyNow.bolt[3] = w.seconds * 0.0011f;
            for (int i = 0; i < 3; ++i) skyNow.air[i] = std::pow(airColor[i], 2.2f);
        }
        skyNow.pixel[0] = 2.0f / float(scaledX(width)), skyNow.pixel[1] = 2.0f / float(scaledY(height));
        skyNow.pixel[2] = float(host::settings().sky);
        context->UpdateSubresource(skyConstants, 0, nullptr, &skyNow, 0, 0);
        return true;
    }
    PostEffects postEffects;
    lavalog::Recorder lavaLog{device, context};  // lava_Floor_Log.txt (issue #3)
    ID3D11Texture2D* whiteTexture = nullptr;
    ID3D11ShaderResourceView* whiteView = nullptr;
    // Fallbacks of the type a shader declares (translator: Texture1D/3D/Cube) for textures we do not
    // upload (cube maps, volumes, 1D). A 2D view in another slot type is undefined in D3D11: NVIDIA and
    // DXVK read zero, AMD's Windows driver read the white texel (issue #3: the training floor's
    // reflection cube turned white). Black matches what the other GPUs always showed.
    ID3D11ShaderResourceView* blackView1D = nullptr;
    ID3D11ShaderResourceView* blackView3D = nullptr;
    ID3D11ShaderResourceView* blackViewCube = nullptr;

    ID3D11BlendState* blendState(const uint32_t control[4], uint32_t colorMask) {
        const std::array<uint32_t, 5> key{control[0], control[1], control[2], control[3], colorMask};
        auto& state = blendStates[key];
        if (state) return state;
        D3D11_BLEND_DESC desc{};
        desc.IndependentBlendEnable = TRUE;
        for (int i = 0; i < 4; ++i) {
            const uint32_t c = control[i];
            auto& target = desc.RenderTarget[i];
            target.SrcBlend = blendFactor(c & 0x1F);
            target.BlendOp = blendOperation((c >> 5) & 7);
            target.DestBlend = blendFactor((c >> 8) & 0x1F);
            target.SrcBlendAlpha = alphaBlendFactor((c >> 16) & 0x1F);
            target.BlendOpAlpha = blendOperation((c >> 21) & 7);
            target.DestBlendAlpha = alphaBlendFactor((c >> 24) & 0x1F);
            const bool opaque = (c & 0x1FFF) == 0x0001 && ((c >> 16) & 0x1FFF) == 0x0001;
            target.BlendEnable = !opaque;
            target.RenderTargetWriteMask = UINT8((colorMask >> (i * 4)) & 0xF);
        }
        device->CreateBlendState(&desc, &state);
        return state;
    }

    ID3D11DepthStencilState* depthState(uint32_t control, uint32_t refMask) {
        auto& state = depthStates[{control, refMask & 0xFFFF00}];
        if (state) return state;
        D3D11_DEPTH_STENCIL_DESC desc{};
        desc.DepthEnable = (control >> 1) & 1;
        desc.DepthWriteMask = (control >> 2) & 1 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = comparison(control >> 4);
        desc.StencilEnable = control & 1;
        desc.StencilReadMask = UINT8(refMask >> 8);
        desc.StencilWriteMask = UINT8(refMask >> 16);
        desc.FrontFace.StencilFunc = comparison(control >> 8);
        desc.FrontFace.StencilFailOp = stencilOperation(control >> 11);
        desc.FrontFace.StencilPassOp = stencilOperation(control >> 14);
        desc.FrontFace.StencilDepthFailOp = stencilOperation(control >> 17);
        if ((control >> 7) & 1) {
            desc.BackFace.StencilFunc = comparison(control >> 20);
            desc.BackFace.StencilFailOp = stencilOperation(control >> 23);
            desc.BackFace.StencilPassOp = stencilOperation(control >> 26);
            desc.BackFace.StencilDepthFailOp = stencilOperation(control >> 29);
        } else {
            desc.BackFace = desc.FrontFace;
        }
        device->CreateDepthStencilState(&desc, &state);
        return state;
    }

    ID3D11RasterizerState* rasterState(uint32_t modeControl, bool clipDisabled) {
        // Culling, winding and clipping.
        const uint32_t key = (modeControl & 7) | (clipDisabled ? 8 : 0);
        auto& state = rasterStates[key];
        if (state) return state;
        D3D11_RASTERIZER_DESC desc{};
        desc.FillMode = D3D11_FILL_SOLID;
        static const bool noCull = traceEnabled("nocull");
        const bool cullFront = !noCull && (key & 1), cullBack = !noCull && (key & 2);
        desc.CullMode = cullFront && !cullBack ? D3D11_CULL_FRONT : cullBack && !cullFront ? D3D11_CULL_BACK
                                                                                           : D3D11_CULL_NONE;
        // Face bit 2: 0 = counter-clockwise front faces. The host y flip keeps winding.
        desc.FrontCounterClockwise = (key & 4) == 0;
        static const bool noClip = traceEnabled("nozclip"), noScissor = traceEnabled("noscissor");
        desc.DepthClipEnable = !clipDisabled && !noClip;
        desc.ScissorEnable = !noScissor;
        device->CreateRasterizerState(&desc, &state);
        return state;
    }

    ID3D11SamplerState* defaultSampler() {
        auto& state = samplers[0];
        if (state) return state;
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&desc, &state);
        return state;
    }

    // ---- Setup ---------------------------------------------------------------------
    Impl(D3D11Renderer& r, const std::atomic<uint32_t>* regs, ShaderSource source)
        : renderer(r), device(r.device()), context(r.context()), registers(regs), shaderSource(std::move(source)) {
        D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
        dynamicUploads = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) &&
                         options.MapNoOverwriteOnDynamicBufferSRV && !traceEnabled("defaultuploads");
        if (!dynamicUploads) logf("[d3d11] using compatible GPU uploads (DEFAULT buffers)");
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = kRingSize;
        desc.Usage = dynamicUploads ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = dynamicUploads ? D3D11_CPU_ACCESS_WRITE : 0;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        device->CreateBuffer(&desc, nullptr, &ring);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R32_TYPELESS;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        view.BufferEx.NumElements = kRingSize / 4;
        view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (ring) device->CreateShaderResourceView(ring, &view, &ringView);
        if (!ring || !ringView) logf("[d3d11] cannot allocate GPU upload buffer");
        createMirror();
        vertexConstants = createConstantBuffer(256 * 16);
        pixelConstants = createConstantBuffer(256 * 16);
        sharedConstants = createConstantBuffer((sizeof(SharedConstants) + 15) & ~15u);
        clipConstants = createConstantBuffer(sizeof(ClipConstants));

        ID3DBlob* code = nullptr;
        ID3DBlob* errors = nullptr;
        if (SUCCEEDED(D3DCompile(kRectangleGeometryShader, strlen(kRectangleGeometryShader), "rect", nullptr, nullptr,
                                 "main", "gs_5_0", 0, 0, &code, &errors)))
            device->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &rectangleShader);
        release(code);
        release(errors);
        if (SUCCEEDED(D3DCompile(kFlatPixelShader, strlen(kFlatPixelShader), "flat", nullptr, nullptr, "main", "ps_5_0",
                                 0, 0, &code, &errors)))
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &flatShader);
        release(code);
        release(errors);
        if (SUCCEEDED(D3DCompile(kCopyShader, strlen(kCopyShader), "copy", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &code,
                                 &errors)))
            device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &copyVertexShader);
        release(code);
        release(errors);
        if (SUCCEEDED(D3DCompile(kCopyShader, strlen(kCopyShader), "copy", nullptr, nullptr, "ps", "ps_5_0", 0, 0, &code,
                                 &errors)))
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &copyPixelShader);
        release(code);
        release(errors);
        for (int multisampled = 0; multisampled < 2; ++multisampled) {
            const D3D_SHADER_MACRO defines[] = {{"MULTISAMPLED", "1"}, {nullptr, nullptr}};
            if (SUCCEEDED(D3DCompile(kDepthCopyShader, strlen(kDepthCopyShader), "depthcopy",
                                     multisampled ? defines : nullptr, nullptr, "ps", "ps_5_0", 0, 0, &code, &errors)))
                device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                          &depthCopyShaders[multisampled]);
            else
                logf("[d3d11] depth copy shader: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
            release(code);
            release(errors);
        }
        copyConstants = createConstantBuffer(32);
        if (shadowScale) createShadowMask();
        std::memset(lastVertexConstants, 0xFF, sizeof(lastVertexConstants));
        std::memset(lastPixelConstants, 0xFF, sizeof(lastPixelConstants));

        const uint32_t white = 0xFFFFFFFF;
        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = texture.Height = 1;
        texture.MipLevels = texture.ArraySize = 1;
        texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        texture.SampleDesc.Count = 1;
        texture.Usage = D3D11_USAGE_IMMUTABLE;
        texture.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{&white, 4, 4};
        device->CreateTexture2D(&texture, &data, &whiteTexture);
        device->CreateShaderResourceView(whiteTexture, nullptr, &whiteView);
        {
            const uint32_t black[6] = {};
            D3D11_SUBRESOURCE_DATA faces[6];
            for (auto& face : faces) face = {black, 4, 4};
            D3D11_TEXTURE1D_DESC line{1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_IMMUTABLE,
                                      D3D11_BIND_SHADER_RESOURCE, 0, 0};
            ID3D11Texture1D* lineTexture = nullptr;
            if (SUCCEEDED(device->CreateTexture1D(&line, faces, &lineTexture))) {
                device->CreateShaderResourceView(lineTexture, nullptr, &blackView1D);
                lineTexture->Release();
            }
            D3D11_TEXTURE3D_DESC volume{1, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_IMMUTABLE,
                                        D3D11_BIND_SHADER_RESOURCE, 0, 0};
            ID3D11Texture3D* volumeTexture = nullptr;
            if (SUCCEEDED(device->CreateTexture3D(&volume, faces, &volumeTexture))) {
                device->CreateShaderResourceView(volumeTexture, nullptr, &blackView3D);
                volumeTexture->Release();
            }
            D3D11_TEXTURE2D_DESC cube = texture;
            cube.ArraySize = 6;
            cube.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            ID3D11Texture2D* cubeTexture = nullptr;
            if (SUCCEEDED(device->CreateTexture2D(&cube, faces, &cubeTexture))) {
                device->CreateShaderResourceView(cubeTexture, nullptr, &blackViewCube);
                cubeTexture->Release();
            }
        }
        textures.initialize(device, context);
        surfaceMaps.initialize(device);
        {
            D3D11_SAMPLER_DESC wrap{};
            wrap.Filter = D3D11_FILTER_ANISOTROPIC, wrap.MaxAnisotropy = 8, wrap.MaxLOD = D3D11_FLOAT32_MAX;
            wrap.AddressU = wrap.AddressV = wrap.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            device->CreateSamplerState(&wrap, &surfaceSampler);
        }
        postEffects.initialize(device, context);
        bloodDecals.initialize(device, context);
    }

    // ---- Indices -------------------------------------------------------------------
    // Builds a host list of guest vertex indices for a D3D11 topology.
    bool buildIndices(const DrawRequest& request, uint32_t primitive, uint32_t count, std::vector<uint32_t>& out,
                      D3D11_PRIMITIVE_TOPOLOGY& topology, bool& rectangles) {
        const uint32_t source = (request.initiator >> 6) & 3;
        const bool wide = (request.initiator >> 11) & 1;
        std::vector<uint32_t>& indices = indexScratch;  // reused across draws
        indices.resize(count);
        if (source == 2) {
            for (uint32_t i = 0; i < count; ++i) indices[i] = i;
        } else {
            const uint8_t* data = nullptr;
            std::vector<uint32_t> immediate;
            uint32_t endian = request.indexEndian;
            if (source == 0) {
                data = memory->host(Memory::fromPhysical(request.indexBase));
            } else {
                data = reinterpret_cast<const uint8_t*>(request.inlineIndices.data());
                endian = 2;  // immediate data is in big-endian packet dwords
            }
            for (uint32_t i = 0; i < count; ++i) {
                if (wide) {
                    uint32_t raw;
                    std::memcpy(&raw, data + i * 4, 4);
                    indices[i] = gpuSwap(raw, endian);
                } else {
                    uint32_t raw;
                    std::memcpy(&raw, data + (i & ~1u) * 2, 4);
                    const uint32_t swapped = gpuSwap(raw, endian);
                    indices[i] = (i & 1) ? swapped >> 16 : swapped & 0xFFFF;
                }
            }
        }
        const uint32_t reset = reg(reg::VGT_MULTI_PRIM_IB_RESET_INDX) & (wide ? 0xFFFFFFFFu : 0xFFFFu);
        rectangles = false;
        out.clear();
        switch (primitive) {
        case 1: topology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; out = indices; break;
        case 2: topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; out = indices; break;
        case 3: topology = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; out = indices; break;
        case 4: topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; out = indices; break;
        case 5:  // triangle fan
            topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 1; i + 1 < count; ++i) out.insert(out.end(), {indices[0], indices[i], indices[i + 1]});
            break;
        case 6: {  // triangle strip, with primitive reset
            topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            uint32_t start = 0;
            for (uint32_t i = 0; i <= count; ++i) {
                if (i < count && indices[i] != reset) continue;
                for (uint32_t k = start; k + 2 < i; ++k) {
                    if ((k - start) & 1) out.insert(out.end(), {indices[k + 1], indices[k], indices[k + 2]});
                    else out.insert(out.end(), {indices[k], indices[k + 1], indices[k + 2]});
                }
                start = i + 1;
            }
            break;
        }
        case 8:  // rectangle list: expanded by the geometry shader
            topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            out = indices;
            rectangles = true;
            break;
        case 13:  // quad list
            topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            for (uint32_t i = 0; i + 3 < count; i += 4)
                out.insert(out.end(), {indices[i], indices[i + 1], indices[i + 2], indices[i], indices[i + 2], indices[i + 3]});
            break;
        default:
            return false;
        }
        return true;
    }

    ID3D11ShaderResourceView* fallbackView(uint32_t dimension) const {
        ID3D11ShaderResourceView* view = dimension == 1 ? blackView1D : dimension == 3 ? blackView3D
                                       : dimension == 4 ? blackViewCube : whiteView;
        return view ? view : whiteView;
    }

    // Views, samplers, sizes and swizzles for a shader's texture bindings.
    // Returns the number of bindings written to views/states (at most 16).
    UINT bindTextures(const xenos::ShaderInfo& info, SharedConstants& shared, ID3D11ShaderResourceView** views,
                      ID3D11SamplerState** states) {
        const UINT count = UINT((std::min)(info.textures.size(), size_t(16)));
        for (UINT slot = 0; slot < count; ++slot) {
            views[slot] = fallbackView(info.textures[slot].dimension);
            states[slot] = defaultSampler();
        }
        for (size_t slot = 0; slot < count; ++slot) {
            TextureFetch fetch;
            for (int i = 0; i < 6; ++i)
                fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + info.textures[slot].fetchConstant * 6 + i);
            shared.textureSwizzle[slot] = fetch.swizzle();
            shared.textureSize[slot][0] = float(fetch.width());
            shared.textureSize[slot][1] = float(fetch.height());
            states[slot] = textures.sampler(fetch, info.textures[slot].filters);
            // A view must match the slot's declared type (Texture2D: 2D views; TextureCube: the cache's
            // cube maps). Anything else keeps the typed fallback.
            const uint32_t shaderDimension = info.textures[slot].dimension;
            if (shaderDimension == 4 && fetch.dimension() == 3 && !traceEnabled("nocube")) {  // nocube: black
                if (auto* view = textures.view(fetch)) views[slot] = view;
                else if (traceFrame())
                    logf("[draw]   texture %u cube map UNSUPPORTED: format %u %ux%u", uint32_t(slot), fetch.format(),
                         fetch.width(), fetch.height());
                continue;
            }
            if (shaderDimension != 2 || fetch.dimension() == 3) {
                if (traceFrame())
                    logf("[draw]   texture %u UNSUPPORTED: shader dimension %u (fetch dimension %u format %u %ux%u)",
                         uint32_t(slot), shaderDimension, fetch.dimension(), fetch.format(), fetch.width(), fetch.height());
                continue;
            }
            auto it = resolved.find(fetch.baseAddress() & 0x1FFFFFFF);
            if (validResolved(it)) {
                if (traceFrame())
                    logf("[draw]   texture %u uses resolved %08X (%ux%u; fetch %ux%u format %u swizzle %03X)",
                         uint32_t(slot), it->first, it->second.width, it->second.height, fetch.width(), fetch.height(),
                         fetch.format(), fetch.swizzle());
                views[slot] = it->second.view;
                if (it->second.depth) shared.textureSwizzle[slot] = depthResolveSwizzle(fetch.swizzle(), fetch.format());
                shared.textureScale[slot][0] = float(fetch.width()) / float((std::max)(1u, it->second.width));
                shared.textureScale[slot][1] = float(fetch.height()) / float((std::max)(1u, it->second.height));
                continue;
            }
            if (traceFrame())
                logf("[draw]   texture %u at %08X format %u %ux%u", uint32_t(slot), fetch.baseAddress(), fetch.format(),
                     fetch.width(), fetch.height());
            const auto textureStart = stamp();
            if (auto* view = textures.view(fetch)) views[slot] = view;
            if (info.textures[slot].fetchConstant == 7) lightThreshold = textures.lastLightThreshold();
            else if (traceFrame())
                logf("[draw]   texture %u UNSUPPORTED: type %u dimension %u format %u (shader dim %u)", uint32_t(slot),
                     fetch.type(), fetch.dimension(), fetch.format(), info.textures[slot].dimension);
            addTime(hostTime[0], textureStart);
        }
        return count;
    }

    // A pixel shader that samples the game's shadow map: fetch constant 8 in k_24_8_FLOAT.
    bool readsShadowMap(const xenos::ShaderInfo& info) const {
        for (const auto& texture : info.textures) {
            if (texture.fetchConstant != 8) continue;
            TextureFetch fetch;
            for (int i = 0; i < 6; ++i) fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + 8 * 6 + i);
            if (fetch.format() == 23) return true;
        }
        return false;
    }

    // The resolved texture a shader's texture binding reads (as bindTextures found it), if any.
    ResolvedTexture* resolvedBinding(const xenos::ShaderInfo& info, UINT slot) {
        TextureFetch fetch;
        for (int i = 0; i < 6; ++i)
            fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + info.textures[slot].fetchConstant * 6 + i);
        auto it = resolved.find(fetch.baseAddress() & 0x1FFFFFFF);
        return validResolved(it) ? &it->second : nullptr;
    }

    // Enhanced lighting: the scene composite reads its scene (fetch constant 2) with
    // ambient occlusion and sharpening applied (post_effects.h), computed from the depth
    // resolve it reads through fetch constant 3. The substitute has the resolve's size and
    // format, so the binding's texture scale stays right.
    void substituteCompositeScene(const xenos::ShaderInfo& info, ID3D11ShaderResourceView** views, UINT count) {
        int sceneSlot = -1, depthSlot = -1;
        for (UINT slot = 0; slot < count; ++slot) {
            if (info.textures[slot].fetchConstant == 2) sceneSlot = int(slot);
            else if (info.textures[slot].fetchConstant == 3) depthSlot = int(slot);
        }
        ResolvedTexture* scene = sceneSlot >= 0 ? resolvedBinding(info, UINT(sceneSlot)) : nullptr;
        ResolvedTexture* depth = depthSlot >= 0 ? resolvedBinding(info, UINT(depthSlot)) : nullptr;
        if (!scene || !depth || !depth->depth || views[sceneSlot] != scene->view) {
            postEffects.skipped("the composite does not read a resolved scene and depth");
            return;
        }
        auto* view = postEffects.processScene(scene->texture, scene->view, depth->texture, depth->view, resolveGeneration);
        if (!view) return;
        views[sceneSlot] = view;
        forgetBoundState();  // the passes bound their own pipeline (like resolve())
        if (dumpFrame()) {
            CreateDirectoryA("build/resolved", nullptr);
            saveTexture(postEffects.output(), "build/resolved/postfx_scene.bmp");
        }
    }

    // SMAA ([graphics] post_antialiasing): the copy of the finished scene reads it smoothed.
    void substituteCopiedScene(const xenos::ShaderInfo& info, ID3D11ShaderResourceView** views, UINT count,
                               const RenderTarget& target) {
        ResolvedTexture* scene = count ? resolvedBinding(info, 0) : nullptr;
        if (!scene || scene->depth || views[0] != scene->view || target.samples != 1 || scene->width != 1280 ||
            scene->height != 720)
            return;
        if (auto* view = postEffects.smoothScene(scene->texture, scene->view)) {
            views[0] = view;
            forgetBoundState();  // the passes bound their own pipeline
        }
        // The real-time light, then the weather that falls through it, before the title's bloom.
        const host::weather::State& w = host::weather::g_state;
        const bool weather = w.strength > 0.0f || w.flash > 0.0f, light = host::settings().realTimeLight != 0;
        if (!w.stage || (!weather && !light)) return;
        const Projection* camera = postEffects.cameraProjection();
        const Orientation* view = postEffects.cameraOrientation();
        const auto depth = resolved.find(sceneDepthAddress);
        if (!camera || !view || !sceneDepthAddress || !validResolved(depth) || !depth->second.depth ||
            depth->second.width != scene->width || depth->second.height != scene->height)
            return;
        TextureFetch fetch;
        for (int i = 0; i < 6; ++i) fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + info.textures[0].fetchConstant * 6 + i);
        const bool swapped = (fetch.swizzle() & 7) == 2;
        if (light && rayLight.ready(device, context))
            if (auto* lit = rayLight.draw(views[0], depth->second.texture, depth->second.view, *camera, *view, frames + 1, swapped)) views[0] = lit;
        if (weather && weatherEffects.ready(device, context))
            if (auto* wet = weatherEffects.draw(views[0], depth->second.texture, depth->second.view, *camera, *view, airColor, swapped)) views[0] = wet;
        forgetBoundState();
    }
    uint32_t sceneDepthAddress = 0;  // where the scene composite read the scene's depth

    // Stable bloom ([graphics] stable_bloom): at resolution scales above 1 the bloom shrink
    // reads the scene box-filtered back to its guest size, the footprint its taps were made
    // for (post_effects.h). Normalized UVs, so the binding's texture scale stays right.
    void substituteBloomSource(const xenos::ShaderInfo& info, ID3D11ShaderResourceView** views, UINT count) {
        ResolvedTexture* scene = count ? resolvedBinding(info, 0) : nullptr;
        if (!scene || views[0] != scene->view) return;
        auto* view = postEffects.bloomSource(scene->view, scene->width, scene->height, uint32_t(renderScale), resolveGeneration);
        if (view) {
            views[0] = view;
            forgetBoundState();  // the pass bound its own pipeline
        }
    }

    // TENCHU_TRACE=postfx: names other shaders that look like a scene composite (a
    // rectangle into a single-sample target, reading a resolved R32 depth and a resolved
    // RGBA8 image of the same size), e.g. cutscene or underwater variants not hooked yet.
    std::set<uint64_t> compositeCandidates;
    void noteCompositeCandidate(uint64_t psHash, const xenos::ShaderInfo& info, UINT count) {
        if (compositeCandidates.count(psHash)) return;
        bool depth = false, color = false;
        UINT width = 0, height = 0;
        for (UINT slot = 0; slot < count; ++slot)
            if (ResolvedTexture* texture = resolvedBinding(info, slot)) {
                if (texture->depth) depth = true;
                else if (texture->format == DXGI_FORMAT_R8G8B8A8_UNORM) color = true;
                else continue;
                if (width && (texture->width != width || texture->height != height)) return;
                width = texture->width;
                height = texture->height;
            }
        if (!depth || !color) return;
        compositeCandidates.insert(psHash);
        logf("[postfx] pixel shader %016llX looks like a scene composite (%ux%u), not hooked",
             (unsigned long long)psHash, width, height);
    }

    // ---- Draw ----------------------------------------------------------------------
    // Host time per frame (trace 'hosttime'): texture uploads, draws, resolves, present.
    std::chrono::steady_clock::duration hostTime[6]{};  // + constants, D3D11 draw call
    // Clock reads cost on every draw: only taken with the trace on.
    static bool hostTiming() {
        static const bool on = traceEnabled("hosttime");
        return on;
    }
    static std::chrono::steady_clock::time_point stamp() {
        return hostTiming() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    }
    static void addTime(std::chrono::steady_clock::duration& total, std::chrono::steady_clock::time_point start) {
        if (hostTiming()) total += std::chrono::steady_clock::now() - start;
    }
    // Pipeline state last set on the context: draws only call D3D for changes.
    // Everything else that binds state (resolves, present, mip generation) makes
    // the next draw set all of it again (forgetBoundState).
    struct BoundState {
        bool valid = false;
        ID3D11RenderTargetView* colors[4]{};
        ID3D11DepthStencilView* depth = nullptr;
        D3D11_VIEWPORT viewport{};
        D3D11_RECT scissor{};
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        float blendColor[4]{};
        ID3D11DepthStencilState* depthStencil = nullptr;
        UINT stencilRef = 0;
        D3D11_PRIMITIVE_TOPOLOGY topology{};
        ID3D11VertexShader* vertex = nullptr;
        ID3D11GeometryShader* geometry = nullptr;
        ID3D11PixelShader* pixel = nullptr;
        bool texturesValid = false;  // D3D unbinds views that alias new render targets
        uint32_t mirrorWindow = 0;   // the mirror view in the vertex shader's t1
        ID3D11ShaderResourceView* vertexViews[16]{};
        ID3D11SamplerState* vertexSamplers[16]{};
        ID3D11ShaderResourceView* pixelViews[16]{};
        ID3D11SamplerState* pixelSamplers[16]{};
        ID3D11ShaderResourceView* surfaceMaterial = nullptr;
        bool surfaceDetail = false;
        bool sky = false;
        bool shadowMask = false;
        bool wetPicture = false;
        SharedConstants shared{};
        bool sharedValid = false;
        ClipConstants clip{};
        bool clipValid = false;
    } bound;
    uint64_t texturePipelineChanges = 0;
    float lightThreshold = -1.0f;  // TextureCache::lastLightThreshold of the draw's fetch constant 7
    void forgetTextureBindings() {
        bound.texturesValid = false;
        std::memset(bound.vertexViews, 0, sizeof(bound.vertexViews));
        std::memset(bound.vertexSamplers, 0, sizeof(bound.vertexSamplers));
        std::memset(bound.pixelViews, 0, sizeof(bound.pixelViews));
        std::memset(bound.pixelSamplers, 0, sizeof(bound.pixelSamplers));
    }
    void forgetBoundState() {
        bound.valid = false;
        bound.surfaceMaterial = nullptr;
        bound.surfaceDetail = false;
        bound.sky = false;
        bound.shadowMask = false;
        bound.wetPicture = false;
        forgetTextureBindings();
    }
    struct ScopedTime {
        std::chrono::steady_clock::duration& total;
        std::chrono::steady_clock::time_point start = stamp();
        ~ScopedTime() { addTime(total, start); }
    };
    // The title's pools of blood and our splats (blood_decals.h), with the state of the draw already set.
    BloodDecals bloodDecals;
    template <class Bindings>
    bool drawBlood(uint64_t vsHash, uint64_t psHash, const Bindings& bindings, uint32_t primitive, uint32_t count,
                   uint32_t indexSource, const SharedConstants& shared, ID3D11RenderTargetView* const (&colorViews)[4],
                   const RenderTarget* depthTarget, const D3D11_VIEWPORT& viewport, ID3D11ShaderResourceView* picture) {
        // The effects' plain shaders; a square's vertices are position (4), color, uv (2) and one unused.
        static const bool flat = traceEnabled("oldblood");  // as the title draws them (comparisons)
        if (flat || vsHash != 0x26CD7EF7E3F9015Bull || psHash != 0xC148D5EC3D3F6D33ull || primitive != 13 || indexSource != 2 ||
            !depthTarget || !depthTarget->depthView || !picture || bindings.empty() || !bloodDecals.ready(depthTarget->samples > 1))
            return false;
        const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[0] * 2;
        const uint32_t address = (reg(base) & ~3u) + reg(reg::VGT_INDX_OFFSET) * 32, endian = reg(base + 1) & 3;
        const uint8_t* data = memory->host(Memory::fromPhysical(address));
        std::vector<BloodDecals::Quad> quads, drops;
        bool blood = false;
        for (uint32_t q = 0; q < count / 4; ++q) {
            BloodDecals::Quad quad{};
            uint32_t raw[4][8];
            std::memcpy(raw, data + q * sizeof(raw), sizeof(raw));
            for (int v = 0; v < 4; ++v) {
                for (int i = 0; i < 3; ++i) quad.corner[v][i] = asFloat(gpuSwap(raw[v][i], endian));
                for (int i = 0; i < 2; ++i) quad.uv[v][i] = asFloat(gpuSwap(raw[v][5 + i], endian));
            }
            const uint32_t color = gpuSwap(raw[0][4], endian);
            for (int i = 0; i < 4; ++i) quad.color[i] = float((color >> (i == 3 ? 24 : 16 - i * 8)) & 0xFF) / 255.0f;
            if (quad.corner[0][0] == quad.corner[2][0] && quad.corner[0][2] == quad.corner[2][2]) continue;  // unused
            blood |= BloodDecals::published(quad);
            (quad.drop > 0.0f ? drops : quads).push_back(quad);
        }
        if (!blood) return false;
        float toClip[4][4];
        for (int row = 0; row < 4; ++row)
            for (int i = 0; i < 4; ++i) {
                const float w = asFloat(reg(reg::SHADER_CONSTANT_000_X + 12 + i));
                toClip[row][i] = row == 3 ? w
                                          : asFloat(reg(reg::SHADER_CONSTANT_000_X + row * 4 + i)) * shared.positionScale[row] +
                                                shared.positionOffset[row] * w;
            }
        context->OMSetRenderTargets(4, colorViews, nullptr);  // its depth is read
        const bool drawn = bloodDecals.draw(quads, toClip, viewport.Width, viewport.Height, depthTarget->depthView,
                                            depthTarget->samples > 1, picture, shared.textureScale[0], shared.textureSwizzle[0]);
        bloodDecals.drawDrops(drops, toClip, viewport.Width, viewport.Height, depthTarget->depthView, depthTarget->samples > 1);
        forgetBoundState();
        if (traceFrame()) logf("[draw]   blood: %zu squares %s", quads.size(), drawn ? "projected" : "NOT drawn");
        return true;
    }
    void draw(const DrawRequest& request, uint64_t vsHash, uint64_t psHash) {
        ScopedTime timed{hostTime[1]};
        gpu::perf::frameBegin(device, context);
        const uint32_t edramMode = reg(reg::RB_MODECONTROL) & 7;
        if (edramMode == 6) {
            resolve();
            return;
        }
        // Hide HUD (F9, issue #18): the HUD is what the game draws after its scene composite.
        if (sceneComposited && host::overlay::hudHidden()) {
            ++hiddenHudDraws;
            return;
        }
        if (edramMode != 4 && edramMode != 5) { ++dropped[0]; return; }  // mode
        const uint32_t primitive = request.initiator & 0x3F;
        const uint32_t count = request.initiator >> 16;
        if (!count) { ++dropped[1]; return; }  // count

        // TENCHU_SKIP_VS=<hash>: drop that vertex shader's draws (finding which draw is which).
        static const uint64_t skipVertexShader = [] {
            char value[32]{};
            return GetEnvironmentVariableA("TENCHU_SKIP_VS", value, sizeof(value)) ? strtoull(value, nullptr, 16) : 0ull;
        }();
        if (skipVertexShader && vsHash == skipVertexShader) return;
        // TENCHU_FIND_WRITER=<vs hash>: log which guest code writes that shader's vertex data.
        static const uint64_t findWriter = [] {
            char value[32]{};
            return GetEnvironmentVariableA("TENCHU_FIND_WRITER", value, sizeof(value)) ? strtoull(value, nullptr, 16) : 0ull;
        }();
        auto* vs = shader(vsHash, xenos::ShaderType::Vertex);
        auto* ps = edramMode == 4 ? shader(psHash, xenos::ShaderType::Pixel) : nullptr;
        if (!vs || (edramMode == 4 && !ps)) { ++dropped[2]; return; }  // shader
        const gpu::SkyPart sky = ps ? skyPart(psHash, *vs) : gpu::SkyPart::None;
        if (sky == gpu::SkyPart::Clouds) return;  // the new skies have their own

        // Direct draws: list primitives whose vertex buffers and indices are all current
        // in the mirror read their indices in the vertex shader, so the index list is
        // neither converted nor uploaded. Strips, fans, quads, inline indices and hot
        // (rewritten every frame) data take the host path below.
        const uint32_t indexSource = (request.initiator >> 6) & 3;
        const bool wideIndices = (request.initiator >> 11) & 1;
        const auto& bindings = vs->info.vertexFetchConstants;
        const size_t streamCount = (std::min)(bindings.size(), size_t(16));
        static const bool noDirect = traceEnabled("nodirect");
        bool direct = mirror && !noDirect && (primitive <= 4 || primitive == 8) && primitive >= 1 &&
                      (indexSource == 2 || (indexSource == 0 && !(request.indexBase & 3)));
        MirrorSpan span;
        if (direct && mirrorWindowed) {
            bool fits = true;
            for (size_t slot = 0; fits && slot < streamCount; ++slot) {
                const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[slot] * 2;
                fits = span.add(reg(base) & 0x1FFFFFFC, (std::max)(((reg(base + 1) >> 2) & 0xFFFFFF) * 4, 16u));
            }
            if (fits && indexSource == 0) fits = span.add(request.indexBase & 0x1FFFFFFF, count * (wideIndices ? 4 : 2));
            if (!fits) {
                direct = false;
                noteWindowMiss();
            }
        }
        for (size_t slot = 0; direct && slot < streamCount; ++slot) {
            const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[slot] * 2;
            const uint32_t size = (std::max)(((reg(base + 1) >> 2) & 0xFFFFFF) * 4, 16u);
            direct = mirrorRange(reg(base) & 0x1FFFFFFC, size);
        }
        if (direct && indexSource == 0) direct = mirrorRange(request.indexBase & 0x1FFFFFFF, count * (wideIndices ? 4 : 2));
        if (!direct) span = {};
        if (findWriter && vsHash == findWriter && !bindings.empty()) {
            const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[0] * 2;
            const uint32_t address = reg(base) & 0x1FFFFFFC, size = ((reg(base + 1) >> 2) & 0xFFFFFF) * 4;
            static int logged = 0;
            if (logged++ < 20) logf("[writer] draw reads %08X size %X", address, size);
            memory->probeWrites(address >> 12, ((address + (std::max)(size, 4u) - 1) >> 12) - (address >> 12) + 1);
        }

        std::vector<uint32_t>& indices = drawIndices;  // reused across draws
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        bool rectangles = primitive == 8;
        uint32_t vertexCount = count;
        if (direct) {
            topology = primitive == 1 ? D3D11_PRIMITIVE_TOPOLOGY_POINTLIST
                     : primitive == 2 ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST
                     : primitive == 3 ? D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP
                                      : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        } else {
            if (!buildIndices(request, primitive, count, indices, topology, rectangles)) {
                TZ_TRACE("draw", "[d3d11] unsupported primitive type %u", primitive);
                ++dropped[6];
                return;
            }
            if (indices.empty()) { ++dropped[3]; return; }  // indices
            vertexCount = uint32_t(indices.size());
        }

        // Render targets.
        const uint32_t surfaceInfo = reg(reg::RB_SURFACE_INFO);
        const uint32_t pitch = surfaceInfo & 0x3FFF;
        const uint32_t samples = 1u << ((surfaceInfo >> 16) & 3);
        const uint32_t colorMask = reg(reg::RB_COLOR_MASK);
        ID3D11RenderTargetView* colorViews[4] = {};
        RenderTarget* firstTarget = nullptr;
        if (edramMode == 4) {
            const uint32_t infoRegisters[4] = {reg::RB_COLOR_INFO, reg::RB_COLOR1_INFO, reg::RB_COLOR2_INFO,
                                               reg::RB_COLOR3_INFO};
            for (int i = 0; i < 4; ++i) {
                if (!((ps->info.colorTargetMask >> i) & 1) || !((colorMask >> (i * 4)) & 0xF)) continue;
                const uint32_t info = reg(infoRegisters[i]);
                if (auto* target = renderTarget(info & 0xFFF, pitch, (info >> 16) & 0xF, samples, false)) {
                    colorViews[i] = target->color;
                    if (!firstTarget) firstTarget = target;
                }
            }
        }
        const uint32_t depthControl = reg(reg::RB_DEPTHCONTROL);
        ID3D11DepthStencilView* depthView = nullptr;
        const RenderTarget* depthTarget = nullptr;
        bool shadowMap = false;  // a caster of the finer shadow map
        if (depthControl & 7) {
            const uint32_t info = reg(reg::RB_DEPTH_INFO);
            const bool fine = finerShadow(pitch, info) && !firstTarget;
            shadowMap = fine;
            if (auto* target = renderTarget(info & 0xFFF, pitch, (info >> 16) & 1, samples, true, fine)) {
                depthView = target->depth;
                depthTarget = target;
                if (!firstTarget) firstTarget = target;
            }
        }
        if (!firstTarget) {
            if (traceFrame())
                logf("[draw] DROPPED (no target) prim %u count %u vs %016llX ps %016llX colormask %X psmask %X depthctl %08X "
                     "rt %08X depth %08X modecontrol %X",
                     primitive, count, (unsigned long long)vsHash, (unsigned long long)psHash, colorMask,
                     ps ? ps->info.colorTargetMask : 0, depthControl, reg(reg::RB_COLOR_INFO), reg(reg::RB_DEPTH_INFO),
                     reg(reg::RB_MODECONTROL));
            ++dropped[4];
            return;
        }  // target
        // [graphics] character_shadows = false: the shadow map's caster passes are not drawn
        // (depth only, 24-bit float depth, the 560-pitch surface of the 1024x1024 shadow map;
        // CLAUDE.md "Character shadows"). The receivers no longer read it (readsShadowMap).
        if (!host::settings().characterShadows && pitch == 560 && depthView && !colorViews[0] && !colorViews[1] &&
            !colorViews[2] && !colorViews[3] && ((reg(reg::RB_DEPTH_INFO) >> 16) & 1)) {
            if (!skippedShadowDraws++) logf("[d3d11] character shadows off: shadow map passes skipped");
            return;
        }

        // Uploads: vertex data per binding, then the index list.
        SharedConstants shared{};
        for (int i = 0; i < 8; ++i) shared.bools[i] = reg(reg::SHADER_CONSTANT_BOOL_000_031 + i);
        // [graphics] character_shadows = false: shadow receivers (K2XMesh/K2XSkinMesh read the
        // shadow map as fetch constant 8, k_24_8_FLOAT) see g_bShadowEnable (pixel bool b0 =
        // BoolConstant(128), word 4 bit 0) cleared, so they skip the 13-tap shadow filter.
        if (!host::settings().characterShadows && ps && (shared.bools[4] & 1) && readsShadowMap(ps->info))
            shared.bools[4] &= ~1u;
        for (int i = 0; i < 32; ++i) shared.loops[i] = reg(reg::SHADER_CONSTANT_LOOP_00 + i);
        if (direct) {
            for (size_t slot = 0; slot < streamCount; ++slot) {
                const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[slot] * 2;
                shared.vertexEndian[slot] = (reg(base + 1) & 3) | 4;
                shared.vertexBase[slot] = (reg(base) & 0x1FFFFFFC) - span.window() * kMirrorWindowStep;
            }
            shared.draw[0] = indexSource == 2 ? ~0u
                                              : (request.indexBase & 0x1FFFFFFF) - span.window() * kMirrorWindowStep;
            shared.draw[1] = reg(reg::VGT_INDX_OFFSET);
            shared.draw[2] = indexSource == 2 ? 0 : 1 | (wideIndices ? 2 : 0) | (request.indexEndian & 3) << 2;
        } else {
        // Vertex data not current in the mirror is copied for every draw: dynamic buffers
        // change between draws of a frame. Streams indexed by the raw vertex index copy
        // only the bytes this draw's index range can reach.
        uint32_t minIndex = ~0u, maxIndex = 0;
        for (const uint32_t index : indices) {
            minIndex = (std::min)(minIndex, index);
            maxIndex = (std::max)(maxIndex, index);
        }
        const uint32_t indexOffset = reg(reg::VGT_INDX_OFFSET);
        const uint32_t firstVertex = minIndex + indexOffset, lastVertex = maxIndex + indexOffset;
        const bool rangeKnown = !indices.empty() && firstVertex <= lastVertex;  // no wraparound
        // Plan every upload of this draw first: they must land in the same ring
        // generation, since a wrap renames the buffer the draw will read.
        struct StreamUpload { uint32_t address, start, length; bool mirrored; };
        StreamUpload streams[16];
        uint64_t total = (uint64_t(indices.size()) * 4 + 15) & ~15ull;
        for (size_t slot = 0; slot < streamCount; ++slot) {
            const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[slot] * 2;
            const uint32_t word0 = reg(base), word1 = reg(base + 1);
            const uint32_t address = word0 & ~3u, size = (std::max)(((word1 >> 2) & 0xFFFFFF) * 4, 16u);
            shared.vertexEndian[slot] = word1 & 3;
            static const bool vbStats = traceEnabled("vbstats"), wholeBuffers = traceEnabled("wholevb");
            if (vbStats) vertexStats[{address, size}]++;
            uint64_t start = 0, end = size;
            if (rangeKnown && slot < vs->info.vertexStreams.size() && vs->info.vertexStreams[slot].direct &&
                !wholeBuffers) {
                const auto& stream = vs->info.vertexStreams[slot];
                start = (uint64_t(firstVertex) * stream.minStride + stream.minOffset) * 4;
                end = (std::min)((uint64_t(lastVertex) * stream.maxStride + stream.maxEnd) * 4, uint64_t(size));
                if (start >= end) start = end = 0;  // out of range: the draw reads nothing valid
            }
            streams[slot] = {address, uint32_t(start), (std::max)(uint32_t(end - start), 16u), false};
            const uint32_t physical = (address & 0x1FFFFFFF) + uint32_t(start);
            streams[slot].mirrored = mirrorRange(physical, streams[slot].length);
            if (streams[slot].mirrored && mirrorWindowed && !span.add(physical, streams[slot].length)) {
                streams[slot].mirrored = false;
                noteWindowMiss();
            }
            if (streams[slot].mirrored) shared.vertexEndian[slot] |= 4;  // read from the mirror
            else total += (uint64_t(streams[slot].length) + 15) & ~15ull;
        }
        if (total > kRingSize) { ++dropped[5]; return; }
        reserveUploads(total);
        for (size_t slot = 0; slot < streamCount; ++slot) {
            const auto& stream = streams[slot];
            if (stream.mirrored) {
                shared.vertexBase[slot] = (stream.address & 0x1FFFFFFF) - span.window() * kMirrorWindowStep;
                continue;
            }
            const uint32_t offset = upload(memory->host(Memory::fromPhysical(stream.address + stream.start)), stream.length);
            if (offset == ~0u) { endUploads(); ++dropped[5]; return; }
            // The shader adds (index * stride + offset) * 4 to the base; wraparound is intended.
            shared.vertexBase[slot] = offset - stream.start;
        }
        shared.draw[0] = upload(indices.data(), uint32_t(indices.size() * 4));
        shared.draw[1] = reg(reg::VGT_INDX_OFFSET);
        endUploads();
        if (shared.draw[0] == ~0u) { ++dropped[5]; return; }  // upload
        }

        // Guest screen space -> host clip space.
        const uint32_t vte = reg(reg::PA_CL_VTE_CNTL);
        const float width = float(firstTarget->width), height = float(firstTarget->height);
        float scale[3] = {1, 1, 1}, offset[3] = {0, 0, 0};
        for (int axis = 0; axis < 3; ++axis) {
            if ((vte >> (axis * 2)) & 1) scale[axis] = asFloat(reg(reg::PA_CL_VPORT_XSCALE + axis * 2));
            if ((vte >> (axis * 2 + 1)) & 1) offset[axis] = asFloat(reg(reg::PA_CL_VPORT_XSCALE + axis * 2 + 1));
        }
        // Ultrawide: 2D (the HUD after the scene composite; whole frames without one: menus,
        // movies, loading screens) is squeezed back to 16:9 around the picture's middle.
        if (squeezeX(*firstTarget)) {
            ++squeezedDraws;
            scale[0] /= wideFactor;
            offset[0] = kGuestFrameCenter + (offset[0] - kGuestFrameCenter) / wideFactor;
        }
        if ((reg(reg::PA_SU_SC_MODE_CNTL) >> 16) & 1) {
            const uint32_t windowOffset = reg(reg::PA_SC_WINDOW_OFFSET);
            offset[0] += float(int32_t(windowOffset << 17) >> 17);
            offset[1] += float(int32_t(windowOffset << 1) >> 17);
        }
        // D3D9-style pixel centers sit at integer coordinates.
        if (!(reg(reg::PA_SU_VTX_CNTL) & 1)) {
            offset[0] += 0.5f;
            offset[1] += 0.5f;
        }
        // Not the rectangles that clear the map: they are placed in pixels, without a viewport.
        if (shadowMap && (vte & 1)) alignShadow(vs->skinned, scale, offset);
        shared.positionScale[0] = scale[0] * 2.0f / width;
        shared.positionScale[1] = -scale[1] * 2.0f / height;
        shared.positionScale[2] = scale[2];
        shared.positionOffset[0] = offset[0] * 2.0f / width - 1.0f;
        shared.positionOffset[1] = 1.0f - offset[1] * 2.0f / height;
        shared.positionOffset[2] = offset[2];
        // Enhanced lighting: depth-writing draws vote for the camera projection that ambient
        // occlusion rebuilds view positions with (post_effects.h).
        if (depthView && (depthControl & 4) && postEffects.wantsProjection())
            postEffects.noteProjection(reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X, scale[2],
                                       offset[2]);
        const uint32_t colorControl = reg(reg::RB_COLORCONTROL);
        shared.alphaTest[0] = (colorControl >> 3) & 1 ? float(colorControl & 7) : 7.0f;
        shared.alphaTest[1] = asFloat(reg(reg::RB_ALPHA_REF));
        // Smooth cut-outs ([graphics] smooth_cutouts): opaque draws with a "greater" alpha test into a
        // multisampled target. Blended draws have soft edges already.
        const uint32_t hostSamples = firstTarget->samples;
        const bool smoothedTest = host::settings().smoothCutouts && ps && psHash != kSceneCompositeShader && hostSamples > 1 &&
                                  colorMask && (shared.alphaTest[0] == 4.0f || shared.alphaTest[0] == 6.0f) &&
                                  (reg(reg::RB_BLENDCONTROL0) & 0x1FFF) == 1 && coverageShader(*ps, psHash);
        if (smoothedTest) shared.alphaTest[2] = float(hostSamples);
        // Animated textures: the picture's offset (c28) says how far on the way to the next one it is.
        PictureFade fade;
        const float* picture = reinterpret_cast<const float*>(registers) + reg::SHADER_CONSTANT_000_X + 28 * 4;
        const bool blendedPictures = host::settings().smoothCaustics && ps && !smoothedTest && vs->picksPicture &&
                                     readPictureFade(picture[0], picture[1], fade) && blendShader(*ps, psHash);
        if (blendedPictures) shared.pictureFade[0] = fade.u, shared.pictureFade[1] = fade.v, shared.pictureFade[2] = fade.blend;
        bool woven = false;  // with the cloth map of the remastered surfaces
        ID3D11PixelShader* detailed = (std::max)(host::settings().characterDetail, host::settings().remasteredSurfaces) > 0 && ps && vs->litCharacter && colorMask
                                          ? detailShader(*ps, psHash, smoothedTest) : nullptr;
        if (detailed) {
            shared.detail[0] = float((std::max)(host::settings().characterDetail, host::settings().remasteredSurfaces)) / 100.0f;
            woven = host::settings().remasteredSurfaces > 0 && surfaceMaps.detail();
            if (woven) shared.detail[3] = float(host::settings().remasteredSurfaces) / 100.0f;
            shared.detail[1] = 2.0f / float(scaledX(firstTarget->width));
            shared.detail[2] = 2.0f / float(scaledY(firstTarget->height));
        }
        ID3D11ShaderResourceView* seams = host::settings().smoothOutlines && ps && vs->litCharacter && colorMask && (primitive == 4 || primitive == 6) && !(reg(reg::PA_CL_CLIP_CNTL) & 0x3F)
                                              ? roundSeams(*vs, vsHash, request, primitive, count) : nullptr;
        if (seams) shared.detail[2] = 2.0f / float(scaledY(firstTarget->height));
        ID3D11PixelShader* bloody = BladeBlood::any() && ps && colorMask && stainBlade(*vs, shared, firstTarget->width, firstTarget->height)
                                        ? bladeShader(*ps, psHash, smoothedTest) : nullptr;
        // Remastered surfaces: the world's lit draws, once their shader and material map are ready.
        ID3D11PixelShader* surfaced = nullptr;
        ID3D11ShaderResourceView* material = nullptr;
        if ((host::settings().remasteredSurfaces > 0 || host::settings().wetFloors > 0 || weathered()) && ps && colorMask && !bloody && !blendedPictures)
            if ((surfaced = workerVariant(*ps, psHash, ps->surfaceSource[smoothedTest], ps->pixelSurface[smoothedTest])))
                material = surfaceMaterial();
        if (!material) surfaced = nullptr;
        if (surfaced) shared.surface[0] = float(host::settings().remasteredSurfaces) / 100.0f;
        const bool wet = surfaced && (host::settings().wetFloors > 0 || weathered()) && wetFloor(shared, firstTarget->width, firstTarget->height);
        const bool newSky = sky == gpu::SkyPart::Dome && skyView(shared, firstTarget->width, firstTarget->height);
        shared.alphaTest[3] = float(shadowScale);  // fineShadows; the composite has its own use for it below
        for (int i = 0; i < 16; ++i) {
            shared.textureSize[i][0] = shared.textureSize[i][1] = shared.textureSize[i][2] = 1.0f;
            shared.textureScale[i][0] = shared.textureScale[i][1] = 1.0f;
            shared.textureSwizzle[i] = 0 | 1 << 3 | 2 << 6 | 3 << 9;
        }
        ID3D11ShaderResourceView* pixelViews[16]{};
        ID3D11ShaderResourceView* vertexViews[16]{};
        ID3D11SamplerState* pixelSamplers[16]{};
        ID3D11SamplerState* vertexSamplers[16]{};
        // Vertex and pixel shaders share SharedConstants; pixel bindings win on overlap.
        const UINT vertexViewCount = bindTextures(vs->info, shared, vertexViews, vertexSamplers);
        lightThreshold = -1.0f;
        const UINT pixelViewCount = ps ? bindTextures(ps->info, shared, pixelViews, pixelSamplers) : 0;
        // Light sources ([color] light_sources): lit effects read their light map as fetch constant 7
        // (the scene composite reads bloom there and keeps the original). Above the threshold the
        // texture cache measured lie the pools of lanterns and lamps.
        bool adjustedComposite = false;
        if (psHash == kSceneCompositeShader) {
            const host::Settings& s = host::settings();
            const int depthOfField = s.depthOfField ? s.depthOfFieldStrength : 0;
            adjustedComposite = ps && ps->pixelAdjustable &&
                                (depthOfField != 100 || s.bloomStrength != 100 || s.motionBlur != 100);
            shared.alphaTest[3] = float(depthOfField) / 100.0f;
            shared.lighting[2] = float(s.bloomStrength) / 100.0f;
            shared.lighting[3] = float(s.motionBlur) / 100.0f;
        } else {
            shared.lighting[0] = float(host::settings().lightSources - 100) / 100.0f;
            shared.lighting[1] = lightThreshold >= 0.0f ? lightThreshold : 0.42f;
            shared.lighting[2] = shadowScale ? float(host::settings().shadowDarkness) / 100.0f : 0.0f;  // fineShadows
            shared.lighting[3] = shadowScale && shadowDepthUnit > 0.0f ? 1.0f / shadowDepthUnit : 0.0f;
        }
        // Uploading or mipmapping a texture draws with its own pipeline state.
        if (textures.pipelineChanges() != texturePipelineChanges) {
            texturePipelineChanges = textures.pipelineChanges();
            forgetBoundState();
        }
        if (ps && psHash == kSceneCompositeShader) {
            if (keepsPicture()) keepWetScene(ps->info, pixelViewCount);
            if (postEffects.enabled()) substituteCompositeScene(ps->info, pixelViews, pixelViewCount);
            noteSceneDepth(ps->info, pixelViewCount);
        } else if (ps && psHash == kBloomShrinkShader) {
            if (renderScale >= 2 && host::settings().stableBloom)
                substituteBloomSource(ps->info, pixelViews, pixelViewCount);
        } else if (ps && rectangles && vsHash == kSceneCopyVertexShader && psHash == kSceneCopyShader) {
            if (host::settings().smaa || host::weather::g_state.stage) substituteCopiedScene(ps->info, pixelViews, pixelViewCount, *firstTarget);
        } else if (ps && rectangles && tracePostFx && firstTarget->samples == 1 && pixelViewCount >= 2) {
            noteCompositeCandidate(psHash, ps->info, pixelViewCount);
        }
        if (!bound.sharedValid || std::memcmp(&shared, &bound.shared, sizeof(shared)) != 0) {
            bound.shared = shared;
            bound.sharedValid = true;
            writeConstants(2, &shared, sizeof(shared));
        }
        // User clip planes: PA_CL_CLIP_CNTL enables them unless clipping is disabled.
        // UCP_CULL_ONLY (bit 17, whole primitives culled) is approximated by clipping.
        static const bool noUserClip = traceEnabled("noucp");
        ClipConstants clip{};
        const uint32_t clipControl = reg(reg::PA_CL_CLIP_CNTL);
        clip.enabled[0] = (clipControl >> 16) & 1 || noUserClip ? 0 : clipControl & 63;
        for (int plane = 0; plane < 6; ++plane)
            if ((clip.enabled[0] >> plane) & 1)
                for (int lane = 0; lane < 4; ++lane) clip.planes[plane][lane] = asFloat(reg(reg::PA_CL_UCP_0_X + plane * 4 + lane));
        if (!bound.clipValid || std::memcmp(&clip, &bound.clip, sizeof(clip)) != 0) {
            bound.clip = clip;
            bound.clipValid = true;
            writeBuffer(clipConstants, &clip, sizeof(clip));
        }

        const auto constantsStart = stamp();
        // Constant buffers are rewritten only when the registers changed.
        // The command processor flags constant register writes (constantsWritten);
        // the registers hold the floats in buffer layout, so they are copied as is.
        static const bool alwaysConstants = traceEnabled("noconstskip");
        // std::atomic<uint32_t> has uint32_t's layout; only this thread writes them.
        const auto* constantRegisters = reinterpret_cast<const uint32_t*>(registers) + reg::SHADER_CONSTANT_000_X;
        // Titles rewrite constants with the same values between draws: a 4 KB compare
        // with the last upload is much cheaper than mapping the buffer again.
        if (alwaysConstants || constantsWritten[0].exchange(false, std::memory_order_relaxed)) {
            if (alwaysConstants || std::memcmp(lastVertexConstants, constantRegisters, 256 * 16) != 0) {
                std::memcpy(lastVertexConstants, constantRegisters, 256 * 16);
                writeConstants(0, constantRegisters, 256 * 16);
            }
        }
        if (ps && (alwaysConstants || constantsWritten[1].exchange(false, std::memory_order_relaxed))) {
            if (alwaysConstants || std::memcmp(lastPixelConstants, constantRegisters + 1024, 256 * 16) != 0) {
                std::memcpy(lastPixelConstants, constantRegisters + 1024, 256 * 16);
                writeConstants(1, constantRegisters + 1024, 256 * 16);
            }
        }
        addTime(hostTime[4], constantsStart);
        // TENCHU_TRACE=judder: the first static-mesh draw's view-projection rows (c0-c3) per
        // frame, to follow where the player lands on screen (pair with trace 'playerpos').
        static const bool traceJudder = traceEnabled("judder");
        if (traceJudder && vsHash == 0x823563D4BC2C4D10ull && judderFrame != frames) {
            judderFrame = frames;
            const auto* c = reinterpret_cast<const float*>(constantRegisters);
            logf("[judder] %llu %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g",
                 (unsigned long long)(frames + 1), c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10],
                 c[11], c[12], c[13], c[14], c[15]);
        }

        // Pipeline (only what changed since the last draw).
        if (!bound.valid) {
            context->IASetInputLayout(nullptr);
            ID3D11Buffer* vsBuffers[3] = {vertexConstants, sharedConstants, clipConstants};
            context->VSSetConstantBuffers(0, 3, vsBuffers);
            ID3D11Buffer* psBuffers[3] = {pixelConstants, sharedConstants, vertexConstants};  // [2]: characterDetail
            context->PSSetConstantBuffers(0, 3, psBuffers);
        }
        if (!bound.valid || std::memcmp(colorViews, bound.colors, sizeof(colorViews)) != 0 || depthView != bound.depth) {
            context->OMSetRenderTargets(4, colorViews, depthView);
            std::memcpy(bound.colors, colorViews, sizeof(colorViews));
            bound.depth = depthView;
            forgetTextureBindings();
        }
        const bool fine = firstTarget->fine;
        const D3D11_VIEWPORT viewport{0, 0, float(hostX(UINT(width), fine)), float(hostY(UINT(height), fine)), 0, 1};
        if (!bound.valid || std::memcmp(&viewport, &bound.viewport, sizeof(viewport)) != 0) {
            context->RSSetViewports(1, &viewport);
            bound.viewport = viewport;
        }
        const uint32_t scissorTl = reg(reg::PA_SC_WINDOW_SCISSOR_TL), scissorBr = reg(reg::PA_SC_WINDOW_SCISSOR_BR);
        D3D11_RECT scissor{LONG(scissorTl & 0x7FFF), LONG((scissorTl >> 16) & 0x7FFF),
                           LONG(scissorBr & 0x7FFF), LONG((scissorBr >> 16) & 0x7FFF)};
        // The window offset moves the scissor too unless bit 31 disables it.
        if (!(scissorTl >> 31)) {
            const uint32_t windowOffset = reg(reg::PA_SC_WINDOW_OFFSET);
            const LONG dx = int32_t(windowOffset << 17) >> 17, dy = int32_t(windowOffset << 1) >> 17;
            scissor.left = (std::max)(LONG(0), scissor.left + dx);
            scissor.right = (std::max)(LONG(0), scissor.right + dx);
            scissor.top = (std::max)(LONG(0), scissor.top + dy);
            scissor.bottom = (std::max)(LONG(0), scissor.bottom + dy);
        }
        D3D11_RECT hostScissor = scaled(scissor);
        if (fine) {
            const LONG s = LONG(shadowScale);
            hostScissor = {scissor.left * s, scissor.top * s, scissor.right * s, scissor.bottom * s};
        }
        if (!bound.valid || std::memcmp(&hostScissor, &bound.scissor, sizeof(hostScissor)) != 0) {
            context->RSSetScissorRects(1, &hostScissor);
            bound.scissor = hostScissor;
        }
        auto* raster = rasterState(reg(reg::PA_SU_SC_MODE_CNTL), (reg(reg::PA_CL_CLIP_CNTL) >> 16) & 1);
        if (!bound.valid || raster != bound.raster) {
            context->RSSetState(raster);
            bound.raster = raster;
        }
        const uint32_t blendControl[4] = {reg(reg::RB_BLENDCONTROL0), reg(reg::RB_BLENDCONTROL1),
                                          reg(reg::RB_BLENDCONTROL2), reg(reg::RB_BLENDCONTROL3)};
        const float blendColor[4] = {asFloat(reg(reg::RB_BLEND_RED)), asFloat(reg(reg::RB_BLEND_RED + 1)),
                                     asFloat(reg(reg::RB_BLEND_RED + 2)), asFloat(reg(reg::RB_BLEND_RED + 3))};
        auto* blend = blendState(blendControl, colorMask);
        if (!bound.valid || blend != bound.blend || std::memcmp(blendColor, bound.blendColor, sizeof(blendColor)) != 0) {
            context->OMSetBlendState(blend, blendColor, 0xFFFFFFFF);
            bound.blend = blend;
            std::memcpy(bound.blendColor, blendColor, sizeof(blendColor));
        }
        const uint32_t stencil = reg(reg::RB_STENCILREFMASK);
        static const bool noDepth = traceEnabled("nodepth");
        // TENCHU_NODEPTH_PS=<hash>: depth test off for one pixel shader (debugging).
        static const uint64_t noDepthShader = [] {
            char value[32]{};
            return GetEnvironmentVariableA("TENCHU_NODEPTH_PS", value, sizeof(value)) ? strtoull(value, nullptr, 16) : 0ull;
        }();
        const bool skipDepth = noDepth || (noDepthShader && psHash == noDepthShader);
        auto* depthStencil = depthState(skipDepth ? 0 : depthControl, stencil);
        if (!bound.valid || depthStencil != bound.depthStencil || (stencil & 0xFF) != bound.stencilRef) {
            context->OMSetDepthStencilState(depthStencil, stencil & 0xFF);
            bound.depthStencil = depthStencil;
            bound.stencilRef = stencil & 0xFF;
        }
        if (!bound.valid || topology != bound.topology) {
            context->IASetPrimitiveTopology(topology);
            bound.topology = topology;
        }
        if (!bound.valid || vs->vertex != bound.vertex) {
            context->VSSetShader(vs->vertex, nullptr, 0);
            bound.vertex = vs->vertex;
        }
        if (const uint32_t window = span.window(); !bound.texturesValid || window != bound.mirrorWindow) {
            // TENCHU_TRACE=deadmirror: reads of the mirror return 0, as on Adreno 7xx without windows.
            static const bool deadMirror = traceEnabled("deadmirror");
            ID3D11ShaderResourceView* vertexData[2] = {ringView, deadMirror ? nullptr : mirrorViews[window]};
            context->VSSetShaderResources(0, mirror ? 2 : 1, vertexData);
            bound.mirrorWindow = window;
        }
        if (vertexViewCount &&
            (std::memcmp(vertexViews, bound.vertexViews, vertexViewCount * sizeof(vertexViews[0])) != 0 ||
             std::memcmp(vertexSamplers, bound.vertexSamplers, vertexViewCount * sizeof(vertexSamplers[0])) != 0)) {
            context->VSSetShaderResources(8, vertexViewCount, vertexViews);
            context->VSSetSamplers(0, vertexViewCount, vertexSamplers);
            std::memcpy(bound.vertexViews, vertexViews, sizeof(vertexViews));
            std::memcpy(bound.vertexSamplers, vertexSamplers, sizeof(vertexSamplers));
        }
        ID3D11GeometryShader* geometry = rectangles ? rectangleShader : nullptr;
        if (!bound.valid || geometry != bound.geometry) {
            context->GSSetShader(geometry, nullptr, 0);
            bound.geometry = geometry;
        }
        if (ps) {
            // TENCHU_FLAT_PRIM=<type> limits the magenta override to one primitive type.
            static const int flatPrimitive = [] {
                char value[16]{};
                return GetEnvironmentVariableA("TENCHU_FLAT_PRIM", value, sizeof(value)) ? atoi(value) : -1;
            }();
            static const bool flatAll = traceEnabled("flat");
            const bool flat = flatAll || int(primitive) == flatPrimitive;
            ID3D11PixelShader* pixel = flat ? flatShader : ps->pixel;
            if (!flat && newSky) pixel = skyShader.load();
            else if (!flat && adjustedComposite) pixel = ps->pixelAdjustable;
            else if (!flat && detailed) pixel = detailed;
            else if (!flat && bloody) pixel = bloody;
            else if (!flat && surfaced) pixel = surfaced;
            else if (!flat && smoothedTest) pixel = ps->pixelCoverage;
            else if (!flat && blendedPictures) pixel = ps->pixelBlend;
            if (!bound.valid || pixel != bound.pixel) {
                context->PSSetShader(pixel, nullptr, 0);
                bound.pixel = pixel;
            }
            if ((surfaced || woven) && !bound.surfaceDetail) {
                ID3D11ShaderResourceView* detail = surfaceMaps.detail();
                context->PSSetShaderResources(20, 1, &detail);
                context->PSSetSamplers(13, 1, &surfaceSampler);
                bound.surfaceDetail = true;
            }
            if (newSky && !bound.sky) {
                ID3D11ShaderResourceView* noise = skyNoise.load();
                context->PSSetShaderResources(25, 1, &noise);
                context->PSSetSamplers(13, 1, &surfaceSampler);
                context->PSSetConstantBuffers(3, 1, &skyConstants);
                bound.sky = true;
            }
            if (shadowScale && !bound.shadowMask) {
                context->PSSetShaderResources(24, 1, &shadowMask);
                bound.shadowMask = true;
            }
            if (wet && !bound.wetPicture) {
                ID3D11ShaderResourceView* picture[2] = {postEffects.keptScene(), postEffects.keptDepth()};
                ID3D11SamplerState* clamp = postEffects.clampSampler();
                context->PSSetShaderResources(22, 2, picture);
                context->PSSetShaderResources(26, 1, &roofMap);
                context->PSSetSamplers(14, 1, &clamp);
                bound.wetPicture = true;
            }
            if (surfaced && material != bound.surfaceMaterial) {
                context->PSSetShaderResources(21, 1, &material);
                bound.surfaceMaterial = material;
            }
            if (pixelViewCount &&
                (std::memcmp(pixelViews, bound.pixelViews, pixelViewCount * sizeof(pixelViews[0])) != 0 ||
                 std::memcmp(pixelSamplers, bound.pixelSamplers, pixelViewCount * sizeof(pixelSamplers[0])) != 0)) {
                context->PSSetShaderResources(0, pixelViewCount, pixelViews);
                context->PSSetSamplers(0, pixelViewCount, pixelSamplers);
                std::memcpy(bound.pixelViews, pixelViews, sizeof(pixelViews));
                std::memcpy(bound.pixelSamplers, pixelSamplers, sizeof(pixelSamplers));
            }
        } else if (!bound.valid || bound.pixel) {
            context->PSSetShader(nullptr, nullptr, 0);
            bound.pixel = nullptr;
        }
        bound.texturesValid = true;  // the vertex data views (t0, t1) are bound
        bound.valid = true;
        if (traceFrame()) {
            logf("[draw] prim %u count %u -> %zu vs %016llX ps %016llX rt %08X/%08X depth %08X ctl %08X mask %X "
                 "mode %X clip %X vte %X scale %.3f %.3f %.3f off %.3f %.3f %.3f scissor %ld,%ld-%ld,%ld target %ux%u",
                 primitive, count, indices.size(), (unsigned long long)vsHash, (unsigned long long)psHash,
                 reg(reg::RB_SURFACE_INFO), reg(reg::RB_COLOR_INFO), reg(reg::RB_DEPTH_INFO), depthControl, colorMask,
                 reg(reg::PA_SU_SC_MODE_CNTL), reg(reg::PA_CL_CLIP_CNTL), vte, scale[0], scale[1], scale[2], offset[0], offset[1], offset[2], scissor.left, scissor.top,
                 scissor.right, scissor.bottom, firstTarget->width, firstTarget->height);
            logf("[draw]   window offset %08X scissor tl %08X br %08X blend %08X colorcontrol %08X alpharef %08X",
                 reg(reg::PA_SC_WINDOW_OFFSET), scissorTl, scissorBr, reg(reg::RB_BLENDCONTROL0),
                 reg(reg::RB_COLORCONTROL), reg(reg::RB_ALPHA_REF));
        }
        // TENCHU_PROBE_VS=<hash>: on traced frames, print that shader's constants and first vertices.
        static const uint64_t probeShader = [] {
            char value[32]{};
            return GetEnvironmentVariableA("TENCHU_PROBE_VS", value, sizeof(value)) ? strtoull(value, nullptr, 16) : 0ull;
        }();
        if (traceFrame() && probeShader && vsHash == probeShader) {
            for (int c = 0; c < 256; ++c) {
                const float x = asFloat(reg(reg::SHADER_CONSTANT_000_X + c * 4)), y = asFloat(reg(reg::SHADER_CONSTANT_000_X + c * 4 + 1)),
                            z = asFloat(reg(reg::SHADER_CONSTANT_000_X + c * 4 + 2)), w = asFloat(reg(reg::SHADER_CONSTANT_000_X + c * 4 + 3));
                if (x || y || z || w) logf("[probe]   c%d = %g %g %g %g", c, x, y, z, w);
            }
            for (int b = 0; b < 8; ++b) logf("[probe]   bool %d = %08X", b, reg(reg::SHADER_CONSTANT_BOOL_000_031 + b));
            if (!bindings.empty()) {
                const uint32_t base = reg::SHADER_CONSTANT_FETCH_00_0 + bindings[0] * 2;
                const uint32_t address = reg(base) & ~3u, endian = reg(base + 1) & 3;
                // TENCHU_PROBE_VERTICES=<n>: first n vertices of binding 0, in its own stride.
                static const uint32_t probeCount = [] {
                    char value[16]{};
                    return GetEnvironmentVariableA("TENCHU_PROBE_VERTICES", value, sizeof(value)) ? uint32_t(atoi(value)) : 2u;
                }();
                const uint32_t stride = vs->info.vertexStreams.empty() ? 10 : (std::max)(1u, vs->info.vertexStreams[0].maxStride);
                for (uint32_t v = 0; v < probeCount; ++v) {
                    std::string words;
                    char cell[16];
                    for (uint32_t k = 0; k < stride && k < 16; ++k) {
                        uint32_t raw;
                        std::memcpy(&raw, memory->host(Memory::fromPhysical(address + (v * stride + k) * 4)), 4);
                        snprintf(cell, sizeof(cell), " %08X", gpuSwap(raw, endian));
                        words += cell;
                    }
                    logf("[probe]   vertex %u:%s", v, words.c_str());
                }
            }
        }
        if (drawBlood(vsHash, psHash, vs->info.vertexFetchConstants, primitive, count, indexSource, shared, colorViews, depthTarget,
                      viewport, pixelViews[0]))
            return;
        ID3D11Query* statistics = nullptr;
        if (traceFrame()) {
            const D3D11_QUERY_DESC query{D3D11_QUERY_PIPELINE_STATISTICS, 0};
            device->CreateQuery(&query, &statistics);
            context->Begin(statistics);
        }
        const auto drawStart = stamp();
        if (reg(reg::PA_SC_WINDOW_OFFSET)) ++tileDraws[1]; else ++tileDraws[0];
        if (flickerLog) {
            char line[512];
            const uint32_t fetchBase = reg::SHADER_CONSTANT_FETCH_00_0 + (vs->info.vertexFetchConstants.empty() ? 0 : vs->info.vertexFetchConstants[0] * 2);
            snprintf(line, sizeof(line),
                     "prim %u n %u vs %016llX ps %016llX rt %08X wo %08X sc %ld,%ld-%ld,%ld scale %.1f %.1f off %.1f %.1f vb %08X/%u ib %08X mode %X "
                     "vc %016llX pc %016llX vd %016llX",
                     primitive, count, (unsigned long long)vsHash, (unsigned long long)psHash, reg(reg::RB_COLOR_INFO),
                     reg(reg::PA_SC_WINDOW_OFFSET), scissor.left, scissor.top, scissor.right, scissor.bottom, scale[0],
                     scale[1], offset[0], offset[1], reg(fetchBase) & ~3u, ((reg(fetchBase + 1) >> 2) & 0xFFFFFF) * 4,
                     request.indexBase, reg(reg::PA_SU_SC_MODE_CNTL), (unsigned long long)hashFloats(lastVertexConstants),
                     (unsigned long long)hashFloats(lastPixelConstants),
                     (unsigned long long)sampleChecksum(memory->host(Memory::fromPhysical(reg(fetchBase) & ~3u)),
                                                        (std::min)(4096u, (std::max)(16u, ((reg(fetchBase + 1) >> 2) & 0xFFFFFF) * 4))));
            frameLog.emplace_back(line);
        }
        if (vs->streamOut && traceFrame()) {
            // Capture the first vertices' outputs (debug), then draw normally.
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = 32 * 64;
            desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
            ID3D11Buffer* target = nullptr;
            device->CreateBuffer(&desc, nullptr, &target);
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Buffer* staging = nullptr;
            device->CreateBuffer(&desc, nullptr, &staging);
            const UINT zero = 0;
            ID3D11GeometryShader* previous = nullptr;
            context->GSGetShader(&previous, nullptr, nullptr);
            context->GSSetShader(vs->streamOut, nullptr, 0);
            context->SOSetTargets(1, &target, &zero);
            const D3D11_PRIMITIVE_TOPOLOGY topologyBefore = topology;
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
            context->Draw((std::min)(UINT(vertexCount), 64u), 0);
            ID3D11Buffer* none = nullptr;
            context->SOSetTargets(1, &none, &zero);
            context->GSSetShader(previous, nullptr, 0);
            release(previous);
            context->IASetPrimitiveTopology(topologyBefore);
            forgetBoundState();
            context->CopyResource(staging, target);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                const float* v = static_cast<const float*>(mapped.pData);
                for (int i = 0; i < 6; ++i)
                    logf("[probe]   out %d: pos %g %g %g %g  t0 %g %g %g %g", i, v[i * 8], v[i * 8 + 1], v[i * 8 + 2],
                         v[i * 8 + 3], v[i * 8 + 4], v[i * 8 + 5], v[i * 8 + 6], v[i * 8 + 7]);
                context->Unmap(staging, 0);
            }
            release(staging);
            release(target);
        }
        if (seams) {
            ID3D11Buffer* constants[2] = {vertexConstants, sharedConstants};
            context->HSSetConstantBuffers(0, 2, constants);
            context->DSSetConstantBuffers(0, 2, constants);
            context->VSSetShaderResources(2, 1, &seams);
            context->VSSetShader(vs->vertexRound, nullptr, 0);
            context->HSSetShader(hullShader, nullptr, 0);
            context->DSSetShader(domainShader, nullptr, 0);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
            context->Draw(UINT(vertexCount), 0);
            context->HSSetShader(nullptr, nullptr, 0);
            context->DSSetShader(nullptr, nullptr, 0);
            context->IASetPrimitiveTopology(topology);
            context->VSSetShader(vs->vertex, nullptr, 0);
        } else {
            context->Draw(UINT(vertexCount), 0);
        }
        if (psHash == kSceneCompositeShader) {
            sceneComposited = true;
            BladeBlood::flash = asFloat(reg(reg::SHADER_CONSTANT_000_X + 1024));  // c0: the blur of a killing blow
        }
        if (lavaLog.capturing()) noteLavaDraw(primitive, count, vsHash, psHash, ps, firstTarget, pixelViews, pixelViewCount);
        // The scene before the HUD: for HDR, color grading, and while the menu is open (the Color
        // page grades the paused frame live).
        if (psHash == kSceneCompositeShader && (renderer.wantsSceneOnly() || host::overlay::isOpen()))
            copySceneOnly(*firstTarget, hostScissor);
        addTime(hostTime[5], drawStart);
        if (statistics) {
            context->End(statistics);
            D3D11_QUERY_DATA_PIPELINE_STATISTICS data{};
            while (context->GetData(statistics, &data, sizeof(data), 0) == S_FALSE) {}
            logf("[draw]   stats: vs %llu, clipper in %llu out %llu, ps %llu", data.VSInvocations, data.CInvocations,
                 data.CPrimitives, data.PSInvocations);
            release(statistics);
        }
        ++draws;
    }
    // lava_Floor_Log: what one draw did, for the captured training-stage frames (issue #3).
    void noteLavaDraw(uint32_t primitive, uint32_t count, uint64_t vsHash, uint64_t psHash, const CompiledShader* ps,
                      const RenderTarget* target, ID3D11ShaderResourceView* const* views, UINT viewCount) {
        lavalog::DrawDetails details;
        details.primitive = primitive;
        details.count = count;
        details.vs = vsHash;
        details.ps = psHash;
        details.surfaceInfo = reg(reg::RB_SURFACE_INFO);
        details.colorInfo = reg(reg::RB_COLOR_INFO);
        details.depthInfo = reg(reg::RB_DEPTH_INFO);
        details.depthControl = reg(reg::RB_DEPTHCONTROL);
        details.colorMask = reg(reg::RB_COLOR_MASK);
        details.blend = reg(reg::RB_BLENDCONTROL0);
        details.colorControl = reg(reg::RB_COLORCONTROL);
        details.alphaRef = reg(reg::RB_ALPHA_REF);
        details.windowOffset = reg(reg::PA_SC_WINDOW_OFFSET);
        details.modeControl = reg(reg::RB_MODECONTROL);
        for (uint32_t i = 0; i < 256 * 4; ++i) details.pixelConstants[i] = reg(reg::SHADER_CONSTANT_000_X + 1024 + i);
        for (uint32_t b = 0; b < 8; ++b) details.bools[b] = reg(reg::SHADER_CONSTANT_BOOL_000_031 + b);
        if (ps) {
            for (const auto& texture : ps->info.textures) {
                lavalog::DrawDetails::Fetch fetch;
                fetch.constant = texture.fetchConstant;
                for (uint32_t w = 0; w < 6; ++w) fetch.words[w] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + texture.fetchConstant * 6 + w);
                details.fetches.push_back(fetch);
            }
        }
        for (UINT t = 0; t < viewCount; ++t) {
            std::string text = "none";
            if (views[t]) {
                ID3D11Resource* resource = nullptr;
                views[t]->GetResource(&resource);
                ID3D11Texture2D* texture = nullptr;
                if (resource && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)))) {
                    D3D11_TEXTURE2D_DESC desc{};
                    texture->GetDesc(&desc);
                    char line[128];
                    snprintf(line, sizeof(line), "%ux%u dxgi %u mips %u x%u%s", desc.Width, desc.Height, unsigned(desc.Format),
                             desc.MipLevels, desc.SampleDesc.Count, (desc.BindFlags & D3D11_BIND_RENDER_TARGET) ? " target" : "");
                    text = line;
                    texture->Release();
                } else {
                    text = "not 2D";
                }
                if (resource) resource->Release();
            }
            details.views.push_back(std::move(text));
        }
        const bool color = target && target->color;
        lavaLog.afterDraw(std::move(details), color ? target->texture : nullptr, color ? target->resolveScratch : nullptr,
                          color ? target->samples : 1, color ? target->format : DXGI_FORMAT_UNKNOWN);
    }
    bool sceneComposited = false;  // the scene composite was drawn this frame (Hide HUD skips what follows)
    bool lastFrameComposited = false;
    uint32_t squeezedDraws = 0;
    static constexpr float kGuestFrameCenter = 640.0f;  // the 1280-wide front buffer's middle
    // Draws into a frame-wide target that are 2D: after this frame's composite, or in frames
    // that have none (judged by the previous frame: the composite comes late in a frame).
    bool squeezeX(const RenderTarget& target) const {
        if (wideFactor <= 1.0f || target.width < 1280) return false;
        return sceneComposited || !lastFrameComposited;
    }
    uint64_t hiddenHudDraws = 0;
    uint64_t draws = 0;
    uint64_t frames = 0;
    uint32_t tileDraws[2] = {}, resolves = 0;  // per frame (swap trace)
    const bool flickerLog = traceEnabled("flickerlog");
    const bool tracePostFx = traceEnabled("postfx");
    uint64_t resolveGeneration = 0;  // counts every resolve (post effects reuse results within one)
    std::vector<std::string> frameLog, previousFrameLog;  // flickerlog: this and the last good frame
    // Draws skipped since the last swap: mode, count, shader, indices, target, upload, primitive.
    uint64_t dropped[7] = {};
    uint64_t skippedShadowDraws = 0;  // [graphics] character_shadows = false
    // TENCHU_TRACE_FRAME=<n> logs every draw of frame n.
    bool traceFrame() const {
        static const uint64_t frame = [] {
            char value[32]{};
            return GetEnvironmentVariableA("TENCHU_TRACE_FRAME", value, sizeof(value)) ? strtoull(value, nullptr, 10) : 0ull;
        }();
        return (frame && frames == frame) || frames == liveTraceFrame;
    }
    uint64_t liveTraceFrame = ~0ull;  // set by the control file's traceframe command
    // Resolved textures are saved to build/resolved on traced frames with the dumpresolved
    // category, or on the frame after a dumpframe control command (without tracing).
    bool dumpFrame() const { return (traceFrame() && traceEnabled("dumpresolved")) || frames == liveDumpFrame; }
    uint64_t liveDumpFrame = ~0ull;

    // ---- Resolve -------------------------------------------------------------------
    void resolve() {
        forgetBoundState();  // resolves draw with their own pipeline state
        ScopedTime timed{hostTime[2]};
        ++resolves;
        ++resolveGeneration;
        if (flickerLog) {
            char line[160];
            snprintf(line, sizeof(line), "resolve control %08X dest %08X pitch %08X wo %08X", reg(reg::RB_COPY_CONTROL),
                     reg(reg::RB_COPY_DEST_BASE), reg(reg::RB_COPY_DEST_PITCH), reg(reg::PA_SC_WINDOW_OFFSET));
            frameLog.emplace_back(line);
        }
        const uint32_t copyControl = reg(reg::RB_COPY_CONTROL);
        const uint32_t sourceSelect = copyControl & 7;
        const bool clearColor = (copyControl >> 8) & 1, clearDepth = (copyControl >> 9) & 1;
        const uint32_t command = (copyControl >> 20) & 3;
        const uint32_t surfaceInfo = reg(reg::RB_SURFACE_INFO);
        const uint32_t pitch = surfaceInfo & 0x3FFF;
        const uint32_t samples = 1u << ((surfaceInfo >> 16) & 3);

        // The copied rectangle is given by three 32_32_FLOAT vertices in fetch constant 0.
        const uint32_t fetch0 = reg(reg::SHADER_CONSTANT_FETCH_00_0) & ~3u;
        const uint32_t fetchEndian = reg(reg::SHADER_CONSTANT_FETCH_00_0 + 1) & 3;
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (int v = 0; v < 3; ++v) {
            uint32_t rawX, rawY;
            std::memcpy(&rawX, memory->host(Memory::fromPhysical(fetch0 + v * 8)), 4);
            std::memcpy(&rawY, memory->host(Memory::fromPhysical(fetch0 + v * 8 + 4)), 4);
            const float x = asFloat(gpuSwap(rawX, fetchEndian)), y = asFloat(gpuSwap(rawY, fetchEndian));
            minX = (std::min)(minX, x); maxX = (std::max)(maxX, x);
            minY = (std::min)(minY, y); maxY = (std::max)(maxY, y);
        }
        const uint32_t windowOffset = reg(reg::PA_SC_WINDOW_OFFSET);
        const int offsetX = int32_t(windowOffset << 17) >> 17, offsetY = int32_t(windowOffset << 1) >> 17;
        // Pixels whose centers lie inside the rectangle (vertices sit on pixel edges, -0.5..639.5).
        auto edge = [](float value) { return LONG(std::floor(value + 0.5f)); };
        D3D11_RECT rect{edge(minX) + offsetX, edge(minY) + offsetY, edge(maxX) + offsetX, edge(maxY) + offsetY};
        rect.left = (std::max)(LONG(0), rect.left);
        rect.top = (std::max)(LONG(0), rect.top);

        RenderTarget* source = nullptr;
        if (sourceSelect < 4) {
            const uint32_t infoRegisters[4] = {reg::RB_COLOR_INFO, reg::RB_COLOR1_INFO, reg::RB_COLOR2_INFO,
                                               reg::RB_COLOR3_INFO};
            const uint32_t info = reg(infoRegisters[sourceSelect]);
            source = renderTarget(info & 0xFFF, pitch, (info >> 16) & 0xF, samples, false);
        } else if (sourceSelect == 4) {
            const uint32_t info = reg(reg::RB_DEPTH_INFO);
            const bool fine = finerShadow(pitch, info);
            source = renderTarget(info & 0xFFF, pitch, (info >> 16) & 1, samples, true, fine);
        }
        const bool depthSource = sourceSelect == 4;
        const DXGI_FORMAT destFormat = !source ? DXGI_FORMAT_UNKNOWN : depthSource ? kResolvedDepthFormat : source->format;
        TZ_TRACE("resolve", "[d3d11] resolve src %u verts %.1f,%.1f-%.1f,%.1f wo %08X mode %08X surf %08X dinfo %08X",
                 sourceSelect, minX, minY, maxX, maxY, windowOffset, reg(reg::PA_SU_SC_MODE_CNTL), surfaceInfo,
                 reg(reg::RB_DEPTH_INFO));
        TZ_TRACE("resolve", "[d3d11] resolve src %u rect %ld,%ld-%ld,%ld -> %08X pitch %08X info %08X cmd %u clear %d%d",
                 sourceSelect, rect.left, rect.top, rect.right, rect.bottom, reg(reg::RB_COPY_DEST_BASE),
                 reg(reg::RB_COPY_DEST_PITCH), reg(reg::RB_COPY_DEST_INFO), command, clearColor, clearDepth);
        if (traceFrame())
            logf("[draw] resolve src %u rect %ld,%ld-%ld,%ld -> %08X cmd %u clear %d%d", sourceSelect, rect.left, rect.top,
                 rect.right, rect.bottom, reg(reg::RB_COPY_DEST_BASE), command, clearColor, clearDepth);

        if (source && command != 3 && rect.right > rect.left && rect.bottom > rect.top) {
            rect.right = (std::min)(LONG(source->width), rect.right);
            rect.bottom = (std::min)(LONG(source->height), rect.bottom);
            const uint32_t destination = reg(reg::RB_COPY_DEST_BASE) & 0x1FFFFFFF;
            const uint32_t destPitch = reg(reg::RB_COPY_DEST_PITCH);
            const UINT destWidth = (std::max)(1u, destPitch & 0x3FFF), destHeight = (std::max)(1u, (destPitch >> 16) & 0x3FFF);
            uint32_t base = destination;
            UINT destX = 0, destY = 0;
            ResolvedTexture* target = containingResolved(destination, base, destX, destY);
            if (target && base != destination) {
                // A resolve into part of a larger texture (a later tile, or the lower half of
                // a reflection map resolved with its own smaller destination height): keep
                // writing into the containing texture when the layout matches and it fits.
                const bool fits = target->width == destWidth && target->fine == source->fine && target->format == destFormat &&
                                  destY + destHeight <= target->height;
                if (!fits) {
                    target = nullptr;
                    destX = destY = 0;
                    base = destination;
                }
            } else if (target && (target->width != destWidth || target->height != destHeight || target->format != destFormat)) {
                // A different texture now lives here.
                destX = destY = 0;
            }
            if (!target || base == destination) {
                target = resolvedTexture(destination, destWidth, destHeight, destFormat, source->fine);
                destX = destY = 0;
            }
            // The copy lands at the rectangle's position (after the window offset) relative to
            // the destination address, as in Xenia's GetResolveInfo. D3D's tiled resolves start
            // at 0 with the tile's position in the address; a later tile's resolve issued while
            // an earlier tile is in EDRAM (shadow maps wider than EDRAM) starts further right.
            destX += UINT(rect.left);
            destY += UINT(rect.top);
            textures.invalidate(base);
            TZ_TRACE("resolve", "[d3d11]   into %08X at %u,%u (%ux%u)", base, destX, destY, target ? target->width : 0,
                     target ? target->height : 0);
            // Clip the copy to the destination texture (the clear below keeps the EDRAM rectangle).
            D3D11_RECT copy = rect;
            if (target) {
                copy.right = (std::min)(copy.right, LONG(copy.left + (target->width - (std::min)(destX, target->width))));
                copy.bottom = (std::min)(copy.bottom, LONG(copy.top + (target->height - (std::min)(destY, target->height))));
            }
            if (target && copy.right > copy.left && copy.bottom > copy.top) {
                // Multisampled targets are averaged first; the copy shader then
                // places the rectangle and applies the red/blue swap.
                ID3D11Texture2D* single = nullptr;
                ID3D11ShaderResourceView* sourceView = depthSource ? source->depthView : source->view;
                ID3D11PixelShader* copyShader = depthSource ? depthCopyShaders[source->samples > 1] : copyPixelShader;
                if (source->samples > 1 && !depthSource) {
                    if (!source->resolveScratch) return;
                    context->ResolveSubresource(source->resolveScratch, 0, source->texture, 0, source->format);
                    single = source->resolveScratch;
                    sourceView = source->resolveScratchView;
                }
                if (!sourceView || !copyShader) return;
                watchResolved(base, *target);
                const bool swap = !depthSource && ((reg(reg::RB_COPY_DEST_INFO) >> 24) & 1);
                const bool float24 = depthSource && ((reg(reg::RB_DEPTH_INFO) >> 16) & 1);
                const bool fine = source->fine;
                const UINT left = hostX(UINT(copy.left), fine), top = hostY(UINT(copy.top), fine);
                const UINT x = hostX(destX, fine), y = hostY(destY, fine);
                const int32_t constants[8] = {int32_t(left), int32_t(top), int32_t(x), int32_t(y),
                                              swap || float24 ? 1 : 0, 0, 0, 0};
                writeBuffer(copyConstants, constants, sizeof(constants));
                context->OMSetRenderTargets(1, &target->target, nullptr);
                const D3D11_VIEWPORT viewport{float(x), float(y), float(hostX(UINT(copy.right), fine) - left),
                                              float(hostY(UINT(copy.bottom), fine) - top), 0, 1};
                context->RSSetViewports(1, &viewport);
                context->RSSetState(nullptr);
                context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
                context->OMSetDepthStencilState(nullptr, 0);
                context->IASetInputLayout(nullptr);
                context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                context->VSSetShader(copyVertexShader, nullptr, 0);
                context->GSSetShader(nullptr, nullptr, 0);
                context->PSSetShader(copyShader, nullptr, 0);
                context->PSSetShaderResources(0, 1, &sourceView);
                context->PSSetConstantBuffers(0, 1, &copyConstants);
                context->Draw(3, 0);
                ID3D11ShaderResourceView* none = nullptr;
                context->PSSetShaderResources(0, 1, &none);
                if (fine && depthSource) drawShadowMask(target->view, viewport);
                target->swapped = swap;
                target->depth = depthSource;
                if (dumpFrame() && single) {
                    CreateDirectoryA("build/resolved", nullptr);
                    char path[96];
                    snprintf(path, sizeof(path), "build/resolved/source_%08X.bmp", destination);
                    saveTexture(single, path);
                }
            }
        }
        RenderTarget* colorTarget = source;
        if (depthSource) {
            const uint32_t info = reg(reg::RB_COLOR_INFO);
            colorTarget = renderTarget(info & 0xFFF, pitch, (info >> 16) & 0xF, samples, false);
        }
        if (clearColor && colorTarget) {
            // RB_COLOR_CLEAR holds a packed ARGB color for 32-bit targets.
            const uint32_t value = reg(reg::RB_COLOR_CLEAR);
            const float color[4] = {((value >> 16) & 0xFF) / 255.0f, ((value >> 8) & 0xFF) / 255.0f,
                                    (value & 0xFF) / 255.0f, (value >> 24) / 255.0f};
            TZ_TRACE("skyclear", "[sky] clear %08X target %03X pitch %u samples %u", value, reg(reg::RB_COLOR_INFO) & 0xFFF, pitch, samples);
            if (samples > 1 && (value & 0xFFFFFF)) std::copy(color, color + 3, airColor);
            ID3D11DeviceContext1* context1 = nullptr;
            if (SUCCEEDED(context->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&context1)))) {
                const D3D11_RECT hostRect = scaled(rect);
                context1->ClearView(colorTarget->color, color, &hostRect, 1);
                release(context1);
            } else {
                context->ClearRenderTargetView(colorTarget->color, color);
            }
        }
        if (clearDepth) {
            const uint32_t info = reg(reg::RB_DEPTH_INFO);
            if (auto* depth = renderTarget(info & 0xFFF, pitch, (info >> 16) & 1, samples, true)) {
                const uint32_t value = reg(reg::RB_DEPTH_CLEAR);
                context->ClearDepthStencilView(depth->depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                               float(value >> 8) / 16777215.0f, UINT8(value & 0xFF));
                if (finerShadow(pitch, info))
                    if (auto* map = renderTarget(info & 0xFFF, pitch, 1, 1, true, true))
                        context->ClearDepthStencilView(map->depth, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                                       float(value >> 8) / 16777215.0f, UINT8(value & 0xFF));
            }
        }
    }

    // Saves an RGBA8 texture as a 32-bit BMP (debugging). Resolved depth is saved as gray (its
    // k_24_8 reading), stretched from its smallest to its largest value; the range is logged.
    void saveTexture(ID3D11Texture2D* texture, const char* path, bool depthResolve = false) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const bool depth = depthResolve && desc.Format == kResolvedDepthFormat;
        const UINT depthStride = 2;  // floats per texel: x = k_24_8, y = k_24_8_FLOAT
        if ((desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM && !depth) || desc.SampleDesc.Count != 1) return;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return;
        context->CopyResource(staging, texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
            BITMAPFILEHEADER file{};
            BITMAPINFOHEADER info{};
            info.biSize = sizeof(info);
            info.biWidth = LONG(desc.Width);
            info.biHeight = LONG(desc.Height);
            info.biPlanes = 1;
            info.biBitCount = 32;
            file.bfType = 0x4D42;
            file.bfOffBits = sizeof(file) + sizeof(info);
            file.bfSize = file.bfOffBits + desc.Width * desc.Height * 4;
            if (FILE* out = fopen(path, "wb")) {
                fwrite(&file, sizeof(file), 1, out);
                fwrite(&info, sizeof(info), 1, out);
                std::vector<uint8_t> row(desc.Width * 4);
                float low = 1e30f, high = -1e30f;
                if (depth) {
                    for (UINT y = 0; y < desc.Height; ++y) {
                        const float* values = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) +
                                                                             size_t(y) * mapped.RowPitch);
                        for (UINT x = 0; x < desc.Width; ++x) {
                            low = (std::min)(low, values[x * depthStride]);
                            high = (std::max)(high, values[x * depthStride]);
                        }
                    }
                    logf("[dump] %s depth %.7f..%.7f", path, low, high);
                }
                for (UINT y = desc.Height; y-- > 0;) {
                    const uint8_t* source = static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch;
                    if (depth) {
                        const float* values = reinterpret_cast<const float*>(source);
                        for (UINT x = 0; x < desc.Width; ++x) {
                            const float unit = high > low ? (values[x * depthStride] - low) / (high - low) : 0.0f;
                            const uint8_t gray = uint8_t(std::lround(unit * 255.0f));
                            row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = gray;
                            row[x * 4 + 3] = 255;
                        }
                        fwrite(row.data(), 1, row.size(), out);
                        continue;
                    }
                    for (UINT x = 0; x < desc.Width; ++x) {
                        row[x * 4 + 0] = source[x * 4 + 2];
                        row[x * 4 + 1] = source[x * 4 + 1];
                        row[x * 4 + 2] = source[x * 4 + 0];
                        row[x * 4 + 3] = source[x * 4 + 3];
                    }
                    fwrite(row.data(), 1, row.size(), out);
                }
                fclose(out);
            }
            context->Unmap(staging, 0);
        }
        release(staging);
    }

    // ---- HDR: the scene before the HUD -------------------------------------------------
    // A copy of the composite's target taken before the HUD is drawn over it: the present
    // expands the highlights only where the front buffer still matches it, so the HUD,
    // menus and movies (no composite) stay at paper white.
    // The scene composite's depth resolve (fetch constant 3), for the color grading's haze.
    ID3D11ShaderResourceView* sceneDepthView = nullptr;
    uint64_t sceneDepthFrame = ~0ull;
    void noteSceneDepth(const xenos::ShaderInfo& info, UINT count) {
        for (UINT slot = 0; slot < count; ++slot)
            if (info.textures[slot].fetchConstant == 3) {
                TextureFetch fetch;
                for (int i = 0; i < 6; ++i) fetch.words[i] = reg(reg::SHADER_CONSTANT_FETCH_00_0 + 3 * 6 + i);
                sceneDepthAddress = fetch.baseAddress() & 0x1FFFFFFF;
            }
        if (host::settings().haze <= 0 && !host::overlay::isOpen()) return;  // open: haze may be turned on
        for (UINT slot = 0; slot < count; ++slot) {
            if (info.textures[slot].fetchConstant != 3) continue;
            ResolvedTexture* depth = resolvedBinding(info, slot);
            if (!depth || !depth->depth || !depth->view) return;
            depth->view->AddRef();
            release(sceneDepthView);
            sceneDepthView = depth->view;
            sceneDepthFrame = frames;
            return;
        }
    }
    ID3D11Texture2D* sceneOnly = nullptr;
    ID3D11ShaderResourceView* sceneOnlyView = nullptr;
    uint64_t sceneOnlyFrame = ~0ull;
    uint64_t judderFrame = ~0ull;  // trace 'judder'

    void copySceneOnly(const RenderTarget& target, const D3D11_RECT& scissor) {
        // The front buffer is resolved from the target's top left corner.
        const UINT width = (std::min)(UINT(scissor.right), scaledX(UINT(target.width)));
        const UINT height = (std::min)(UINT(scissor.bottom), scaledY(UINT(target.height)));
        if (scissor.left || scissor.top || target.samples != 1 || !width || !height) return;
        D3D11_TEXTURE2D_DESC desc{};
        if (sceneOnly) sceneOnly->GetDesc(&desc);
        if (sceneOnly && (desc.Width != width || desc.Height != height || desc.Format != target.format)) {
            release(sceneOnlyView);
            release(sceneOnly);
        }
        if (!sceneOnly) {
            desc = {};
            desc.Width = width;
            desc.Height = height;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = target.format;
            desc.SampleDesc.Count = 1;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &sceneOnly))) return;
            device->CreateShaderResourceView(sceneOnly, nullptr, &sceneOnlyView);
        }
        const D3D11_BOX box{0, 0, 0, width, height, 1};
        context->CopySubresourceRegion(sceneOnly, 0, 0, 0, 0, target.texture, 0, &box);
        sceneOnlyFrame = frames;
    }

    // ---- Swap ---------------------------------------------------------------------
    void swap(uint32_t frontBuffer) {
        forgetBoundState();  // present and dumps use the context too
        // TENCHU_PROBE_RANGE=<first page hex>,<last page hex>: log the writers of those pages, every frame.
        static const std::pair<uint32_t, uint32_t> probeRange = [] {
            char value[64]{};
            if (!GetEnvironmentVariableA("TENCHU_PROBE_RANGE", value, sizeof(value))) return std::pair<uint32_t, uint32_t>{0, 0};
            uint32_t first = 0, last = 0;
            sscanf_s(value, "%x,%x", &first, &last);
            return std::pair<uint32_t, uint32_t>{first, last};
        }();
        if (probeRange.second > probeRange.first)
            memory->probeWrites(probeRange.first, probeRange.second - probeRange.first + 1);
        auto it = resolved.find(frontBuffer & 0x1FFFFFFF);
        if (it == resolved.end()) it = resolved.find(Memory::physicalAddress(frontBuffer));
        if (!validResolved(it)) it = resolved.end();
        if (dumpFrame()) {
            CreateDirectoryA("build/resolved", nullptr);
            for (const auto& [address, entry] : resolved) {
                char path[96];
                snprintf(path, sizeof(path), "build/resolved/%08X_%ux%u.bmp", address, entry.width, entry.height);
                if (entry.texture) saveTexture(entry.texture, path, entry.depth);
            }
        }
        // The scene before the HUD, when this frame had a composite of the front buffer's size.
        ID3D11ShaderResourceView* scene = nullptr;
        if (it != resolved.end() && sceneOnly && sceneOnlyFrame == frames) {
            D3D11_TEXTURE2D_DESC desc{};
            sceneOnly->GetDesc(&desc);
            if (desc.Width == scaledX(UINT(it->second.width)) && desc.Height == scaledY(UINT(it->second.height)))
                scene = sceneOnlyView;
        }
        // The haze's depth: this frame's composite depth and camera (same size as the scene).
        SceneDepth depth;
        if (scene && sceneDepthView && sceneDepthFrame == frames) {
            if (const Projection* camera = postEffects.cameraProjection()) {
                depth = {sceneDepthView, camera->a, camera->b, camera->zScale, camera->zOffset};
                if (const Orientation* tilt = postEffects.cameraOrientation()) {
                    depth.hasHeight = true;
                    depth.rise[0] = tilt->up[0] / camera->px;
                    depth.rise[1] = tilt->up[1] / camera->py;
                    depth.rise[2] = tilt->up[2];
                    depth.eyeHeight = tilt->eye - host::g_stageGround;
                }
            }
        }
        const auto presentStart = stamp();
        renderer.present(it != resolved.end() ? it->second.view : nullptr,
                         it != resolved.end() && it->second.swapped, scene, depth.view ? &depth : nullptr);
        gpu::perf::framePresented(context, draws);
        TZ_TRACE("swap", "[d3d11] swap %llu %08X (%s), tiles %u/%u, resolves %u, %llu draws, dropped %llu/%llu/%llu/%llu/%llu/%llu/%llu",
                 (unsigned long long)frames, frontBuffer, it != resolved.end() ? "resolved" : "missing", tileDraws[0],
                 tileDraws[1], resolves, (unsigned long long)draws,
                 (unsigned long long)dropped[0], (unsigned long long)dropped[1], (unsigned long long)dropped[2],
                 (unsigned long long)dropped[3], (unsigned long long)dropped[4], (unsigned long long)dropped[5],
                 (unsigned long long)dropped[6]);
        addTime(hostTime[3], presentStart);
        if (traceEnabled("hosttime")) {
            auto ms = [](std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
            logf("[hosttime] draws %.1f ms (textures %.1f, constants %.1f, Draw %.1f), resolves %.1f, present %.1f, "
                 "uploads %.1f MB, mirrored %.1f MB, buffer writes %u/%u/%u, draws %llu", ms(hostTime[1]), ms(hostTime[0]),
                 ms(hostTime[4]), ms(hostTime[5]), ms(hostTime[2]), ms(hostTime[3]), uploadedBytes / 1048576.0,
                 mirroredBytes / 1048576.0, bufferWrites[0], bufferWrites[1], bufferWrites[2], (unsigned long long)draws);
            std::fill(std::begin(bufferWrites), std::end(bufferWrites), 0u);
        }
        if (traceEnabled("vbstats") && !vertexStats.empty()) {
            uint64_t unique = 0;
            for (const auto& [key, count] : vertexStats) unique += key.second;
            logf("[vbstats] %zu distinct vertex ranges, %.1f MB distinct", vertexStats.size(), unique / 1048576.0);
            std::vector<std::pair<uint32_t, std::pair<uint32_t, uint32_t>>> top;
            for (const auto& [key, count] : vertexStats) top.push_back({count, key});
            std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return uint64_t(a.first) * a.second.second > uint64_t(b.first) * b.second.second; });
            for (size_t i = 0; i < top.size() && i < 6; ++i)
                logf("[vbstats]   %08X size %u x%u", top[i].second.first, top[i].second.second, top[i].first);
            vertexStats.clear();
        }
        for (auto& time : hostTime) time = {};
        uploadedBytes = 0;
        mirroredBytes = 0;
        if (flickerLog) {
            if (renderer.takeSuspicious()) {
                static int dumps = 0;
                if (dumps++ < 4) {
                    logf("[flicker] suspicious frame %llu: previous frame then this one", (unsigned long long)frames);
                    for (const auto& line : previousFrameLog) logf("[flicker] prev %s", line.c_str());
                    for (const auto& line : frameLog) logf("[flicker] this %s", line.c_str());
                }
            }
            previousFrameLog.swap(frameLog);
            frameLog.clear();
        }
        draws = 0;
        tileDraws[0] = tileDraws[1] = resolves = 0;
        std::fill(std::begin(dropped), std::end(dropped), 0);
        lavaLog.endFrame(frames);
        lastFrameComposited = sceneComposited;
        sceneComposited = false;
        squeezedDraws = 0;
        ++frames;
        updateHotPages();
        postEffects.endFrame();
        if (control::takeFlag("traceframe")) liveTraceFrame = frames;
        if (control::takeFlag("dumpframe")) liveDumpFrame = frames;
        textures.beginFrame();
    }
};

XenosBackend::XenosBackend(D3D11Renderer& renderer, const std::atomic<uint32_t>* registers, ShaderSource shaders)
    : impl_(std::make_unique<Impl>(renderer, registers, std::move(shaders))) {}
XenosBackend::~XenosBackend() = default;
void XenosBackend::draw(const DrawRequest& request, uint64_t vs, uint64_t ps) { impl_->draw(request, vs, ps); }
void XenosBackend::swap(uint32_t frontBuffer) { impl_->swap(frontBuffer); }
void XenosBackend::presentAgain() {
    impl_->forgetBoundState();  // presenting binds its own pipeline state
    impl_->renderer.presentAgain();
}

}  // namespace tz::gpu
