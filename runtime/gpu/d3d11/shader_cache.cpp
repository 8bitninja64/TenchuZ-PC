#include "gpu/d3d11/shader_cache.h"

#include "gpu/effect_shaders.h"
#include "gpu/xenos/translator.h"
#include "host/settings.h"
#include "kernel/kernel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>

#ifndef _WIN32
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tz::gpu::shader_cache {
namespace {

// The disc's effect files, each a set of the title's shaders.
constexpr const char* kEffects[] = {"K2XSkinMesh", "K2XMesh", "water", "Cloth", "Tree", "Grass", "Shoji",
                                    "hdr", "K2XSprite", "K2XCommon", "Particle", "Naruko"};

const char* profileOf(xenos::ShaderType type) { return type == xenos::ShaderType::Pixel ? "ps_5_0" : "vs_5_0"; }

// Written beside its final name first: a stopped compile never leaves half a shader behind.
void store(const std::filesystem::path& path, ID3DBlob* code) {
    static std::atomic<uint32_t> serial{0};
#ifdef _WIN32
    const unsigned long process = GetCurrentProcessId();
#else
    const unsigned long process = (unsigned long)getpid();
#endif
    wchar_t suffix[40];
    swprintf(suffix, 40, L".%lx-%x.tmp", process, serial++);
    const std::filesystem::path part = path.wstring() + suffix;
    std::FILE* file = _wfopen(part.c_str(), L"wb");
    if (!file) return;
    const bool written = std::fwrite(code->GetBufferPointer(), 1, code->GetBufferSize(), file) == code->GetBufferSize();
    const bool closed = std::fclose(file) == 0;
    std::error_code error;
    if (written && closed) std::filesystem::rename(part, path, error);
    if (!written || !closed || error) std::filesystem::remove(part, error);
}

}  // namespace

namespace {
// Inserts text after the only occurrence of anchor.
bool insertAfter(std::string& source, const std::string& anchor, const std::string& text) {
    const size_t at = source.find(anchor);
    if (at == std::string::npos || source.find(anchor, at + 1) != std::string::npos) return false;
    source.insert(at + anchor.size(), text);
    return true;
}
}  // namespace

std::string adjustableComposite(const std::string& hlsl) {
    std::string source = hlsl;
    // r0 holds the earlier frame (wzyx), r2 the scene (xywz), r4 the star glare and r1 the bloom, which
    // are only added. With c3 set the shader mixes half of the earlier frame in, else it adds c0 of it.
    const bool effects = insertAfter(
        source, "        r[0].x = texel.w; r[0].y = texel.z; r[0].z = texel.y; r[0].w = texel.x; \n    }\n",
        "    r[1] *= g_lighting.z; r[4] *= g_lighting.z;  // bloom strength\n"
        "    r[0] = p ? lerp(r[2].zwyx, r[0], g_lighting.w) : r[0] * g_lighting.w;  // blur strength\n");
    // saturate((depth - c4.x)^2 * c255.x * c5.x) is how sharp a pixel is: 0 blurred, 1 sharp.
    const bool depthOfField = insertAfter(
        source, "        float4 v = XMul((r[0]).xxxx, (c[5]).xxxx);\n        v = saturate(v);\n",
        "        v = 1.0 - g_alphaTest.w * (1.0 - v);  // depth of field strength\n");
    return effects && depthOfField ? source : std::string();
}

std::string withCoverage(const std::string& hlsl) {
    std::string source = hlsl;
    static const std::string kTest = "    if (!alphaPass) discard;\n";
    const size_t at = source.find(kTest);
    if (at == std::string::npos) return {};
    // How far alpha is past the reference, in pixels. The reference as bias keeps solid and empty
    // areas as the test left them, and centers the soft edge on the usual references around 0.5.
    source.replace(at, kTest.size(),
                   "    float slope = clamp(fwidth(oC[0].w), 1.0 / 4096.0, 1.0);\n"
                   "    float covered = round(saturate((oC[0].w - reference) / slope + reference) * g_alphaTest.z);\n"
                   "    if (covered < 1.0) discard;\n");
    if (!insertAfter(source, "    float4 color[4] : SV_Target0;\n", "    uint coverage : SV_Coverage;\n")) return {};
    if (!insertAfter(source, "    output.color = oC;\n", "    output.coverage = (1u << uint(covered)) - 1u;\n")) return {};
    return source;
}

const std::filesystem::path& directory() {
    static const std::filesystem::path path = [] {
        // Under cache/, which RecompLauncher's save backups leave out (the game's cache: device
        // is the same folder). Earlier releases kept it in shadercache/: only a cache, so
        // it is removed rather than moved.
        auto result = userDataDirectory() / "cache" / "shaders";
        std::error_code error;
        std::filesystem::remove_all(userDataDirectory() / "shadercache", error);
        std::filesystem::create_directories(result, error);
        return result;
    }();
    return path;
}

uint64_t microcodeHash(const std::vector<uint32_t>& words) {
    uint64_t hash = 1469598103934665603ull;
    for (const uint32_t word : words) hash = (hash ^ word) * 1099511628211ull;
    return hash;
}

UINT compileFlags() {
    // TENCHU_SHADER_OPT: optimization level 0-3 (default 1), or -1 to skip optimization.
    static const int optimization = [] {
        char value[8]{};
        return GetEnvironmentVariableA("TENCHU_SHADER_OPT", value, sizeof(value)) ? atoi(value) : 1;
    }();
    // IEEE strictness: translated guest code relies on exact 0 * inf and infinity rules, so
    // the driver must not refactor it with fast math (as Xenia's and Darkness's shaders).
    return D3DCOMPILE_IEEE_STRICTNESS | (optimization < 0    ? D3DCOMPILE_SKIP_OPTIMIZATION
                                         : optimization == 0 ? D3DCOMPILE_OPTIMIZATION_LEVEL0
                                         : optimization == 1 ? D3DCOMPILE_OPTIMIZATION_LEVEL1
                                         : optimization == 2 ? D3DCOMPILE_OPTIMIZATION_LEVEL2
                                                             : D3DCOMPILE_OPTIMIZATION_LEVEL3);
}

std::filesystem::path file(const std::string& hlsl, const char* profile) {
    uint64_t hash = 1469598103934665603ull;
    for (const char c : hlsl) hash = (hash ^ uint8_t(c)) * 1099511628211ull;
    hash = (hash ^ compileFlags()) * 1099511628211ull;
    char name[64];
    snprintf(name, sizeof(name), "%s_%016llX.dxbc", profile, (unsigned long long)hash);
    return directory() / name;
}

ID3DBlob* compile(const std::string& hlsl, const char* profile, ID3DBlob** errors, bool* loaded) {
    const auto path = file(hlsl, profile);
    ID3DBlob* code = nullptr;
    if (std::FILE* cached = _wfopen(path.c_str(), L"rb")) {
        std::fseek(cached, 0, SEEK_END);
        const long size = std::ftell(cached);
        std::fseek(cached, 0, SEEK_SET);
        if (size > 0 && SUCCEEDED(D3DCreateBlob(size_t(size), &code)) &&
            std::fread(code->GetBufferPointer(), 1, size_t(size), cached) != size_t(size)) {
            code->Release();
            code = nullptr;
        }
        std::fclose(cached);
    }
    if (loaded) *loaded = code != nullptr;
    if (!code && SUCCEEDED(D3DCompile(hlsl.data(), hlsl.size(), nullptr, nullptr, nullptr, "main", profile,
                                      compileFlags(), 0, &code, errors)))
        store(path, code);
    return code;
}

Prepared prepare(const std::function<bool(const std::string&, std::vector<uint8_t>&)>& read,
                 const std::function<void(int done, int total)>& progress) {
    struct Job {
        xenos::ShaderType type;
        std::vector<uint32_t> words;
    };
    std::vector<Job> jobs;
    std::set<uint64_t> known;
    Prepared result;
    for (const char* name : kEffects) {
        std::vector<uint8_t> bytes;
        const std::string path = std::string("DATA/") + name + ".FXO";
        if (!read(path, bytes)) {
            result.problem = path + " could not be read from the disc.";
            return result;
        }
        const auto shaders = readEffect(bytes);
        if (shaders.empty()) {
            result.problem = path + " holds no shaders this version knows.";
            return result;
        }
        const auto add = [&](xenos::ShaderType type, std::vector<uint32_t> words) {
            if (known.insert(microcodeHash(words)).second) jobs.push_back({type, std::move(words)});
        };
        for (const EffectShader& shader : shaders) {
            if (shader.type == xenos::ShaderType::Pixel) add(shader.type, shader.words);
            else
                for (const VertexLayout& layout : vertexLayouts())
                    if (layoutFits(shader, layout)) add(shader.type, bindLayout(shader, layout));
        }
    }
    result.total = int(jobs.size());

    std::atomic<size_t> next{0};
    std::atomic<int> compiled{0}, failed{0};
    std::mutex mutex;
    std::condition_variable changed;
    int done = 0;
    const auto work = [&] {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
        setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 5);
#endif
        for (size_t i; (i = next++) < jobs.size();) {
            const Job& job = jobs[i];
            const auto hlsl = xenos::translate(xenos::decode(job.type, job.words)).hlsl;
            const auto build = [&](const std::string& source) {
                ID3DBlob* errors = nullptr;
                bool loaded = false;
                ID3DBlob* code = compile(source, profileOf(job.type), &errors, &loaded);
                // Compiled, or found, and really on the disk.
                std::error_code error;
                if (!code || !std::filesystem::exists(file(source, profileOf(job.type)), error)) {
                    ++failed;
                    logf("[shaders] %016llX failed: %s", (unsigned long long)microcodeHash(job.words),
                         errors ? static_cast<const char*>(errors->GetBufferPointer()) : "cannot write the cache");
                } else if (!loaded) {
                    ++compiled;
                }
                if (code) code->Release();
                if (errors) errors->Release();
            };
            build(hlsl);
            if (microcodeHash(job.words) == kSceneComposite) {
                if (const std::string adjustable = adjustableComposite(hlsl); !adjustable.empty()) build(adjustable);
            } else if (job.type == xenos::ShaderType::Pixel) {
                if (const std::string smooth = withCoverage(hlsl); !smooth.empty()) build(smooth);
            }
            {
                std::lock_guard lock(mutex);
                ++done;
            }
            changed.notify_one();
        }
    };
    std::vector<std::thread> workers;
    const unsigned cores = (std::max)(2u, std::thread::hardware_concurrency());
    for (unsigned i = 0; i + 1 < cores; ++i) workers.emplace_back(work);
    for (int shown = -1; shown < result.total;) {
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return done != shown; });
            shown = done;
        }
        progress(shown, result.total);
    }
    for (auto& worker : workers) worker.join();
    result.compiled = compiled;
    result.failed = failed;
    return result;
}

}  // namespace tz::gpu::shader_cache
