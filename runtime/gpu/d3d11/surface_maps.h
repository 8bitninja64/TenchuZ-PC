#pragma once
// Remastered surfaces ([graphics] remastered_surfaces): what the pixel shader variant made by
// shader_cache::remasteredSurface() reads besides the title's own textures.
//  - Detail maps: fine wood grain, plaster, stone and cloth, all worked out here from noise. No game art.
//  - Material maps: one small picture per color texture of the title, saying where it shows which
//    material and which way its grain runs. Most of the title's textures mix several (a plaster panel in
//    a wooden frame).
// Both are made on a thread of their own; a surface keeps its original look until they are ready.
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

namespace tz::gpu {

namespace surface_maps {
constexpr int kDetailSize = 512, kDetailLayers = 4;  // wood (grain along x), plaster, stone and earth, cloth
// RGBA8 texels: slope x and y (128 = flat), lighter or darker (128 = the same), shine.
std::vector<uint8_t> detailLayer(int layer);
// RGBA8 weights of a DXT1, 3 or 5 image (Xenos formats 18-20, linear blocks in host order): wood with its
// grain along u, along v, plaster, stone and earth. Empty for other formats.
std::vector<uint8_t> materials(uint32_t format, uint32_t width, uint32_t height, const std::vector<uint8_t>& blocks);
}  // namespace surface_maps

class SurfaceMaps {
public:
    ~SurfaceMaps();
    void initialize(ID3D11Device* device) { device_ = device; }
    // The detail maps, or null while they are being made (the first call starts that).
    ID3D11ShaderResourceView* detail();
    // The material map of a texture: null while unknown or in the making. `known` says whether request()
    // was called for it.
    ID3D11ShaderResourceView* material(uint64_t hash, bool& known);
    void request(uint64_t hash, uint32_t format, uint32_t width, uint32_t height, std::vector<uint8_t> blocks);

private:
    struct Job {
        uint64_t hash;
        uint32_t format, width, height;
        std::vector<uint8_t> blocks;
    };
    void work();
    void start();
    ID3D11ShaderResourceView* create(uint32_t width, uint32_t height, const std::vector<std::vector<uint8_t>>& layers);
    ID3D11Device* device_ = nullptr;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> jobs_;
    std::thread thread_;
    bool stop_ = false;
    ID3D11ShaderResourceView* detail_ = nullptr;
    std::unordered_map<uint64_t, ID3D11ShaderResourceView*> materials_;
};

}  // namespace tz::gpu
