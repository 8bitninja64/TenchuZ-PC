// lava_Floor_Log.txt: see lava_floor_log.h (issue #3).
#include "gpu/d3d11/lava_floor_log.h"

#include "host/settings.h"
#include "host/update_check.h"
#include "kernel/kernel.h"

#include <dxgi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <set>
#ifndef _WIN32
#include <sys/utsname.h>
#endif

namespace tz::lavalog {
namespace {

using Clock = std::chrono::steady_clock;

// Set while the training stage is loaded: the time its set file was read (0 = not loaded).
std::atomic<int64_t> trainingSince{0};
std::atomic<uint32_t> trainingVisits{0};

constexpr int kGrid = 8;                     // kGrid x kGrid probe points per target
constexpr int kPoints = kGrid * kGrid;
constexpr uint32_t kMaxDraws = 4096;         // rows of the readback textures
constexpr double kCaptureSeconds[] = {10, 25, 45};
constexpr int kMaxCaptures = 9;              // per session (three training visits)
constexpr size_t kMaxDetailedDraws = 24;     // full dumps (constants, textures) per capture

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

float halfToFloat(uint16_t h) {
    const uint32_t sign = uint32_t(h & 0x8000) << 16, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    uint32_t bits;
    if (exponent == 0) {
        if (!mantissa) {
            bits = sign;
        } else {  // subnormal
            float value = std::ldexp(float(mantissa), -24);
            return sign ? -value : value;
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000 | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
    }
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}

UINT bytesPerPixel(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT: return 8;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT: return 4;
    default: return 0;  // not decoded
    }
}

bool isFloatFormat(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R16G16B16A16_FLOAT || format == DXGI_FORMAT_R32G32_FLOAT ||
           format == DXGI_FORMAT_R16G16_FLOAT || format == DXGI_FORMAT_R32_FLOAT;
}

const char* formatName(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
    case DXGI_FORMAT_R32G32_FLOAT: return "RG32F";
    case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2";
    case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
    case DXGI_FORMAT_R32_FLOAT: return "R32F";
    default: return "other";
    }
}

std::array<float, 4> decode(DXGI_FORMAT format, const uint8_t* p) {
    std::array<float, 4> v{0, 0, 0, 1};
    switch (format) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        for (int i = 0; i < 4; ++i) {
            uint16_t h;
            std::memcpy(&h, p + i * 2, 2);
            v[i] = halfToFloat(h);
        }
        break;
    case DXGI_FORMAT_R16G16_FLOAT:
        for (int i = 0; i < 2; ++i) {
            uint16_t h;
            std::memcpy(&h, p + i * 2, 2);
            v[i] = halfToFloat(h);
        }
        v[2] = 0;
        break;
    case DXGI_FORMAT_R32G32_FLOAT:
        std::memcpy(v.data(), p, 8);
        v[2] = 0;
        break;
    case DXGI_FORMAT_R32_FLOAT:
        std::memcpy(v.data(), p, 4);
        v[1] = v[2] = 0;
        break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        for (int i = 0; i < 4; ++i) v[i] = p[i] / 255.0f;
        break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: {
        uint32_t w;
        std::memcpy(&w, p, 4);
        v = {float(w & 0x3FF) / 1023, float((w >> 10) & 0x3FF) / 1023, float((w >> 20) & 0x3FF) / 1023,
             float(w >> 30) / 3};
        break;
    }
    default: break;
    }
    return v;
}

bool finite4(const std::array<float, 4>& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) && std::isfinite(v[3]);
}
float luma(const std::array<float, 4>& v) { return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]; }

// Why a probe point's new value is suspicious ("" = it is not).
const char* hotReason(DXGI_FORMAT format, const std::array<float, 4>& before, const std::array<float, 4>& after) {
    if (!finite4(after)) return "non-finite";
    if (isFloatFormat(format)) {
        for (int i = 0; i < 3; ++i)
            if (std::fabs(after[i]) > 4.0f && std::fabs(after[i]) > 2.0f * std::fabs(before[i]) + 1.0f) return "huge";
        if (after[0] < -0.01f || after[1] < -0.01f || after[2] < -0.01f) return "negative";
    }
    if (luma(before) < 0.35f && luma(after) > 0.9f) return "dark->white";
    return "";
}

std::string text(const char* format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return buffer;
}

std::string valueText(const std::array<float, 4>& v) {
    return text("(%.6g %.6g %.6g %.6g)", v[0], v[1], v[2], v[3]);
}

std::string osText() {
#ifdef _WIN32
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (auto get = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))) {
            OSVERSIONINFOW info{sizeof(info)};
            if (get(&info) == 0)
                return text("Windows %lu.%lu build %lu", info.dwMajorVersion, info.dwMinorVersion, info.dwBuildNumber);
        }
    return "Windows";
#else
    utsname name{};
    if (uname(&name) == 0) return text("%s %s %s", name.sysname, name.release, name.machine);
    return "Linux";
#endif
}

#ifdef _WIN32
std::string fileVersion(const wchar_t* module) {
    HMODULE handle = GetModuleHandleW(module);
    if (!handle) return "not loaded";
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(handle, path, MAX_PATH);
    using SizeFn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    using InfoFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using QueryFn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    HMODULE version = LoadLibraryW(L"version.dll");
    if (!version) return "?";
    auto size = reinterpret_cast<SizeFn>(GetProcAddress(version, "GetFileVersionInfoSizeW"));
    auto info = reinterpret_cast<InfoFn>(GetProcAddress(version, "GetFileVersionInfoW"));
    auto query = reinterpret_cast<QueryFn>(GetProcAddress(version, "VerQueryValueW"));
    std::string result = "?";
    DWORD ignored = 0;
    const DWORD bytes = size && info && query ? size(path, &ignored) : 0;
    if (bytes) {
        std::vector<uint8_t> data(bytes);
        VS_FIXEDFILEINFO* fixed = nullptr;
        UINT length = 0;
        if (info(path, 0, bytes, data.data()) && query(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &length) &&
            fixed)
            result = text("%u.%u.%u.%u", HIWORD(fixed->dwFileVersionMS), LOWORD(fixed->dwFileVersionMS),
                          HIWORD(fixed->dwFileVersionLS), LOWORD(fixed->dwFileVersionLS));
    }
    FreeLibrary(version);
    return result;
}
#endif

std::filesystem::path logPath() {
    return std::filesystem::u8path(host::settingsFilePath()).parent_path() / "lava_Floor_Log.txt";
}

}  // namespace

void noteGameFile(const std::string& path) {
    if (path.size() < 5 || path.compare(path.size() - 4, 4, ".set") != 0 || path.find("set/") == std::string::npos)
        return;
    const bool training = path.size() >= 12 && path.compare(path.size() - 12, 12, "tutorial.set") == 0;
    if (training) {
        int64_t expected = 0;
        if (trainingSince.compare_exchange_strong(expected, nowMs())) {
            ++trainingVisits;
            logf("[lava] training stage loaded: lava_Floor_Log captures at 10, 25 and 45 s");
        }
    } else {
        trainingSince = 0;
    }
}

struct Recorder::Impl {
    ID3D11Device* device;
    ID3D11DeviceContext* context;
    std::map<DXGI_FORMAT, ID3D11Texture2D*> staging;  // kPoints x kMaxDraws per format
    struct Draw {
        DrawDetails details;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        UINT width = 0, height = 0, samples = 1;
        ID3D11Texture2D* target = nullptr;  // identity only (not referenced)
        uint32_t row = ~0u;                 // readback row (~0 = not read)
    };
    std::vector<Draw> draws;
    uint32_t rows = 0;
    int captures = 0;
    uint32_t visit = 0;  // trainingVisits at the last capture
    int nextCapture = 0; // index into kCaptureSeconds for this visit
    bool headerWritten = false;
    double captureAt = 0;

    Impl(ID3D11Device* d, ID3D11DeviceContext* c) : device(d), context(c) {}
    ~Impl() {
        for (auto& entry : staging)
            if (entry.second) entry.second->Release();
    }

    ID3D11Texture2D* stagingFor(DXGI_FORMAT format) {
        auto& texture = staging[format];
        if (!texture) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = kPoints;
            desc.Height = kMaxDraws;
            desc.MipLevels = desc.ArraySize = 1;
            desc.Format = format;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture))) texture = nullptr;
        }
        return texture;
    }

    void writeHeader(FILE* file) {
        const auto& s = host::settings();
        std::time_t now = std::time(nullptr);
        char when[64]{};
        std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
        std::fprintf(file, "lava_Floor_Log: Tenchu Z Recomp training-stage render data (issue #3)\n");
        std::fprintf(file, "Please attach this whole file to https://github.com/8bitninja64/TenchuZ-PC/issues/3\n\n");
        std::fprintf(file, "version %s, written %s\nos %s\n", host::update::version(), when, osText().c_str());
        IDXGIDevice* dxgi = nullptr;
        if (SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgi)))) {
            IDXGIAdapter* adapter = nullptr;
            if (SUCCEEDED(dxgi->GetAdapter(&adapter))) {
                DXGI_ADAPTER_DESC desc{};
                adapter->GetDesc(&desc);
                char name[256]{};
                for (int i = 0; i < 127 && desc.Description[i]; ++i) name[i] = char(desc.Description[i] < 128 ? desc.Description[i] : '?');
                std::fprintf(file, "gpu %s (vendor %04X device %04X subsys %08X rev %u), video memory %llu MB\n", name,
                             desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Revision,
                             (unsigned long long)(desc.DedicatedVideoMemory >> 20));
                LARGE_INTEGER umd{};
                if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
                    std::fprintf(file, "driver %u.%u.%u.%u\n", unsigned(uint32_t(umd.HighPart) >> 16),
                                 unsigned(umd.HighPart & 0xFFFF), unsigned(uint32_t(umd.LowPart) >> 16),
                                 unsigned(umd.LowPart & 0xFFFF));
                adapter->Release();
            }
            dxgi->Release();
        }
        std::fprintf(file, "feature level %X\n", unsigned(device->GetFeatureLevel()));
#ifdef _WIN32
        std::fprintf(file, "d3dcompiler_47 %s, d3d11 %s\n", fileVersion(L"d3dcompiler_47.dll").c_str(),
                     fileVersion(L"d3d11.dll").c_str());
#endif
        std::fprintf(file,
                     "settings: resolution_scale %g, msaa %d, anisotropy %d, frame_rate_limit %d, vsync %d, fullscreen %d, "
                     "window %dx%d, hdr %d, ambient_occlusion %d, indirect_light %d, sharpening %d, stable_bloom %d, "
                     "character_shadows %d, depth_of_field %d, exposure %g, contrast %d, saturation %d, haze %d, "
                     "play_as '%s'\n\n",
                     s.resolutionScale, s.msaa, s.anisotropy, s.frameRateLimit, s.vsync, s.fullscreen, s.windowWidth,
                     s.windowHeight, s.hdr, s.ambientOcclusion, s.indirectLight, s.sharpening, s.stableBloom,
                     s.characterShadows, s.depthOfField, s.exposure, s.contrast, s.saturation, s.haze, s.playAs.c_str());
        std::fprintf(file,
                     "Each capture lists every draw of one frame: shaders, target, how many of the 8x8 probe pixels of its\n"
                     "color target it changed, their largest channel (peak) and mean RGBA. HOT marks a draw that wrote\n"
                     "non-finite, huge (>4 on float targets), negative or dark->white values; the first %zu HOT draws are\n"
                     "followed by their pixel shader constants, bool constants, texture fetch constants and bound textures.\n\n",
                     kMaxDetailedDraws);
    }

    void writeCapture(uint64_t frame, double seconds) {
        // Read back every format's rows once.
        std::map<DXGI_FORMAT, std::vector<uint8_t>> pixels;
        for (auto& [format, texture] : staging) {
            if (!texture) continue;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(context->Map(texture, 0, D3D11_MAP_READ, 0, &mapped))) continue;
            const UINT row = kPoints * bytesPerPixel(format);
            auto& out = pixels[format];
            out.resize(size_t(row) * rows);
            for (uint32_t r = 0; r < rows; ++r)
                std::memcpy(out.data() + size_t(r) * row, static_cast<const uint8_t*>(mapped.pData) + size_t(r) * mapped.RowPitch,
                            row);
            context->Unmap(texture, 0);
        }
        auto pointValue = [&](const Draw& draw, int point) {
            const auto it = pixels.find(draw.format);
            if (it == pixels.end() || draw.row == ~0u) return std::array<float, 4>{NAN, NAN, NAN, NAN};
            const UINT size = bytesPerPixel(draw.format);
            return decode(draw.format, it->second.data() + (size_t(draw.row) * kPoints + point) * size);
        };

        const std::filesystem::path path = logPath();
        FILE* file = nullptr;
#ifdef _WIN32
        file = _wfopen(path.c_str(), headerWritten ? L"ab" : L"wb");
#else
        file = std::fopen(path.c_str(), headerWritten ? "ab" : "wb");
#endif
        if (!file) {
            logf("[lava] cannot write %s", utf8(path).c_str());
            return;
        }
        if (!headerWritten) writeHeader(file);
        headerWritten = true;
        std::fprintf(file, "==== capture %d: training visit %u, %.0f s after the stage loaded, frame %llu, %zu draws\n",
                     captures, visit, seconds, (unsigned long long)frame, draws.size());

        // Last known value of every probe point per target.
        std::map<ID3D11Texture2D*, std::array<std::array<float, 4>, kPoints>> last;
        std::vector<size_t> detailed;
        std::set<uint64_t> hotShaders;
        size_t hotDraws = 0;
        for (size_t i = 0; i < draws.size(); ++i) {
            const Draw& draw = draws[i];
            const DrawDetails& d = draw.details;
            std::string line = text("#%zu prim %u n %u vs %016llX ps %016llX rt %08X depth %08X %s %ux%u x%u blend %08X "
                                    "mask %X depthctl %08X colorctl %08X wo %08X",
                                    i, d.primitive, d.count, (unsigned long long)d.vs, (unsigned long long)d.ps,
                                    d.colorInfo, d.depthInfo, formatName(draw.format), draw.width, draw.height,
                                    draw.samples, d.blend, d.colorMask, d.depthControl, d.colorControl, d.windowOffset);
            if (draw.row == ~0u) {
                std::fprintf(file, "%s (not read)\n", line.c_str());
                continue;
            }
            auto found = last.find(draw.target);
            if (found == last.end()) {
                std::array<std::array<float, 4>, kPoints> unknown;
                unknown.fill({0, 0, 0, 0});
                found = last.emplace(draw.target, unknown).first;
            }
            auto& before = found->second;
            int changed = 0;
            std::string hot;
            float peak = 0;
            double changedSum[4] = {};
            for (int p = 0; p < kPoints; ++p) {
                const auto value = pointValue(draw, p);
                if (std::memcmp(&value, &before[p], sizeof(value)) != 0) {
                    ++changed;
                    for (int c = 0; c < 4; ++c)
                        if (std::isfinite(value[c])) changedSum[c] += value[c];
                }
                for (int c = 0; c < 3; ++c)
                    if (std::isfinite(value[c])) peak = (std::max)(peak, std::fabs(value[c]));
                const char* reason = hotReason(draw.format, before[p], value);
                if (*reason && hot.size() < 600)
                    hot += text(" [p%d,%d %s %s -> %s]", p % kGrid, p / kGrid, reason, valueText(before[p]).c_str(),
                                valueText(value).c_str());
                before[p] = value;
            }
            line += text(" changed %d peak %.4g", changed, peak);
            if (changed)
                line += text(" mean %.4g %.4g %.4g %.4g", changedSum[0] / changed, changedSum[1] / changed,
                             changedSum[2] / changed, changedSum[3] / changed);
            if (!hot.empty()) {
                ++hotDraws;
                hotShaders.insert(d.ps);
                line += " HOT" + hot;
                if (detailed.size() < kMaxDetailedDraws) detailed.push_back(i);
            }
            std::fprintf(file, "%s\n", line.c_str());
        }
        std::fprintf(file, "-- %zu HOT draws, pixel shaders:", hotDraws);
        for (uint64_t ps : hotShaders) std::fprintf(file, " %016llX", (unsigned long long)ps);
        std::fprintf(file, "\n");
        for (size_t index : detailed) {
            const DrawDetails& d = draws[index].details;
            std::fprintf(file, "-- draw #%zu ps %016llX details\n", index, (unsigned long long)d.ps);
            std::fprintf(file, "   surface %08X modecontrol %08X alpharef %08X\n", d.surfaceInfo, d.modeControl, d.alphaRef);
            for (int c = 0; c < 256; ++c) {
                const uint32_t* v = &d.pixelConstants[c * 4];
                if (!(v[0] | v[1] | v[2] | v[3])) continue;
                float f[4];
                std::memcpy(f, v, 16);
                std::fprintf(file, "   c%d = %.9g %.9g %.9g %.9g [%08X %08X %08X %08X]\n", c, f[0], f[1], f[2], f[3], v[0],
                             v[1], v[2], v[3]);
            }
            std::fprintf(file, "   bools");
            for (uint32_t b : d.bools) std::fprintf(file, " %08X", b);
            std::fprintf(file, "\n");
            for (const auto& fetch : d.fetches)
                std::fprintf(file, "   fetch %u: %08X %08X %08X %08X %08X %08X\n", fetch.constant, fetch.words[0],
                             fetch.words[1], fetch.words[2], fetch.words[3], fetch.words[4], fetch.words[5]);
            for (size_t t = 0; t < d.views.size(); ++t) std::fprintf(file, "   t%zu: %s\n", t, d.views[t].c_str());
        }
        std::fprintf(file, "\n");
        std::fclose(file);
        logf("[lava] capture %d written to %s (%zu draws, %zu HOT)", captures, utf8(path).c_str(), draws.size(), hotDraws);
    }
};

Recorder::Recorder(ID3D11Device* device, ID3D11DeviceContext* context)
    : impl_(std::make_unique<Impl>(device, context)) {}
Recorder::~Recorder() = default;

void Recorder::afterDraw(DrawDetails&& details, ID3D11Texture2D* texture, ID3D11Texture2D* scratch, UINT samples,
                         DXGI_FORMAT format) {
    Impl& m = *impl_;
    Impl::Draw draw;
    draw.details = std::move(details);
    draw.format = format;
    draw.samples = samples;
    draw.target = texture;
    if (texture && bytesPerPixel(format) && m.rows < kMaxDraws) {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        draw.width = desc.Width;
        draw.height = desc.Height;
        ID3D11Texture2D* source = texture;
        if (samples > 1) {
            source = scratch;
            if (scratch) m.context->ResolveSubresource(scratch, 0, texture, 0, format);
        }
        if (ID3D11Texture2D* staging = source ? m.stagingFor(format) : nullptr) {
            draw.row = m.rows++;
            for (int p = 0; p < kPoints; ++p) {
                const UINT x = UINT((p % kGrid + 0.5) * desc.Width / kGrid), y = UINT((p / kGrid + 0.5) * desc.Height / kGrid);
                const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
                m.context->CopySubresourceRegion(staging, 0, UINT(p), draw.row, 0, source, 0, &box);
            }
        }
    }
    m.draws.push_back(std::move(draw));
}

void Recorder::endFrame(uint64_t frame) {
    Impl& m = *impl_;
    if (capturing_) {
        capturing_ = false;
        ++m.captures;
        m.writeCapture(frame, m.captureAt);
        m.draws.clear();
        m.rows = 0;
        for (auto& entry : m.staging)
            if (entry.second) entry.second->Release();
        m.staging.clear();
    }
    const int64_t since = trainingSince.load();
    if (!since || m.captures >= kMaxCaptures) return;
    const uint32_t visit = trainingVisits.load();
    if (visit != m.visit) {
        m.visit = visit;
        m.nextCapture = 0;
    }
    if (m.nextCapture >= int(std::size(kCaptureSeconds))) return;
    const double seconds = double(nowMs() - since) / 1000.0;
    if (seconds < kCaptureSeconds[m.nextCapture]) return;
    m.captureAt = kCaptureSeconds[m.nextCapture++];
    capturing_ = true;  // the next frame
}

}  // namespace tz::lavalog
