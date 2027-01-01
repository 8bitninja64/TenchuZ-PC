#include "gpu/d3d11/round_outline.h"

#include <array>
#include <cstring>
#include <map>
#include <regex>
#include <thread>

namespace tz::gpu {
namespace {

const char* kCommon = R"(
cbuffer FloatConstants : register(b0) { float4 c[256]; };
cbuffer SharedConstants : register(b1) {
    uint4 g_bools[2], g_loops[8], g_vertexEndian[4], g_vertexBase[4];
    float4 g_textureSize[16];
    uint4 g_textureSwizzle[4];
    float4 g_positionScale, g_positionOffset, g_alphaTest, g_textureScale[8];
    uint4 g_draw;
    float4 g_lighting, g_pictureFade, g_detail;
};
struct Vertex {
    float4 position : SV_Position;
    float4 t[16] : TEXCOORD0;
    float4 place : PLACE;    // in the world; 1: on a seam
    float3 normal : NORMAL;
};
struct Parts {
    float edge[3] : SV_TessFactor;
    float inside : SV_InsideTessFactor;
};
)";

const char* kHull = R"(
// The same from either end, so both triangles at an edge agree.
float Split(Vertex a, Vertex b) {
    if (a.place.w > 0.5 || b.place.w > 0.5) return 1.0;
    float bend = length(a.normal - b.normal), size = distance(a.place.xyz, b.place.xyz), away = max(min(a.position.w, b.position.w), 1.0);
    // How many pixels the curve is off the straight edge; a split halves each part's bend twice.
    float pixels = size * bend * 0.125 * length(float3(c[0].y, c[1].y, c[2].y)) / (away * max(g_detail.z, 1e-5));
    return clamp(sqrt(pixels * 4.0), 1.0, 6.0);
}
Parts parts(InputPatch<Vertex, 3> p) {
    Parts o;
    o.edge[0] = Split(p[1], p[2]), o.edge[1] = Split(p[2], p[0]), o.edge[2] = Split(p[0], p[1]);
    o.inside = max(o.edge[0], max(o.edge[1], o.edge[2]));
    return o;
}
[domain("tri")]
[partitioning("fractional_odd")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("parts")]
[maxtessfactor(6.0)]
Vertex main(InputPatch<Vertex, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }
)";

const char* kDomain = R"(
struct Drawn {
    float4 position : SV_Position;
    float4 t[16] : TEXCOORD0;
};
// The curve's handle next to a, on the way to b: in the plane of a's surface.
float3 Handle(Vertex a, Vertex b) {
    float3 way = b.place.xyz - a.place.xyz;
    float much = a.place.w > 0.5 || b.place.w > 0.5 ? 0.0 : saturate((dot(a.normal, b.normal) - 0.1) * 2.5);
    return a.place.xyz + (way - dot(way, a.normal) * much * a.normal) / 3.0;
}
[domain("tri")]
Drawn main(Parts parts, float3 b : SV_DomainLocation, const OutputPatch<Vertex, 3> p) {
    float3 p0 = p[0].place.xyz, p1 = p[1].place.xyz, p2 = p[2].place.xyz;
    float3 h01 = Handle(p[0], p[1]), h10 = Handle(p[1], p[0]), h12 = Handle(p[1], p[2]), h21 = Handle(p[2], p[1]), h20 = Handle(p[2], p[0]), h02 = Handle(p[0], p[2]);
    float3 mean = (h01 + h10 + h12 + h21 + h20 + h02) / 6.0, middle = mean + (mean - (p0 + p1 + p2) / 3.0) * 0.5;
    float u = b.x, v = b.y, w = b.z;
    // Each edge in the same order from both of its triangles, to the last bit, or pixels between them stay open.
    precise float3 P = p0 * (u * u * u) + p1 * (v * v * v) + p2 * (w * w * w) +
                       3.0 * ((h01 * (u * u * v) + h10 * (v * v * u)) + (h12 * (v * v * w) + h21 * (w * w * v)) + (h20 * (w * w * u) + h02 * (u * u * w))) +
                       6.0 * middle * (u * v * w);
    Drawn o;
    float4 clip = P.x * c[0] + P.y * c[1] + P.z * c[2] + c[3];
    o.position = float4(clip.xyz * g_positionScale.xyz + g_positionOffset.xyz * clip.w, clip.w);
    [unroll] for (int i = 0; i < 16; ++i) o.t[i] = p[0].t[i] * u + p[1].t[i] * v + p[2].t[i] * w;
    return o;
}
)";

}  // namespace

std::string RoundOutline::hull() { return std::string(kCommon) + kHull; }
std::string RoundOutline::domain() { return std::string(kCommon) + kDomain; }

int RoundOutline::vertexWords(const std::string& hlsl) {
    const size_t at = hlsl.find("uint(vfIndex * ");
    return at == std::string::npos ? 0 : atoi(hlsl.c_str() + at + 15);
}

std::string RoundOutline::vertex(const std::string& hlsl) {
    std::string source = hlsl;
    // The place: x, y and z are multiplied by the columns c0, c1 and c2, each in a statement of its own.
    for (int column = 0; column < 3; ++column) {
        const std::regex times("float4 v = XMul\\(\\(r\\[(\\d+)\\]\\)\\.([xyzw])[xyzw]{3}, \\(c\\[" + std::to_string(column) + "\\]\\)\\.[xyzw]{4}\\)");
        std::smatch found;
        if (!std::regex_search(source, found, times)) return {};
        const std::string taken = std::string("g_place.") + "xyz"[column] + " = r[" + found[1].str() + "]." + found[2].str() + "; ";
        const size_t at = size_t(found.position(0));
        const std::string rest = source.substr(at + found.length(0));
        if (std::regex_search(rest, times)) return {};  // which of them?
        source.insert(at, taken);
    }
    // The normal: what the main light (c10) shines on.
    const std::regex lit("float4 v = XDot3\\(\\(r\\[(\\d+)\\]\\)\\.([xyzw]{3})[xyzw], \\(-c\\[10\\]\\)\\.([xyzw]{3})[xyzw]\\)");
    std::smatch found;
    if (!std::regex_search(source, found, lit)) return {};
    std::string taken;
    for (int i = 0; i < 3; ++i)
        taken += std::string("g_normal.") + found[3].str()[size_t(i)] + " = r[" + found[1].str() + "]." + found[2].str()[size_t(i)] + "; ";
    source.insert(size_t(found.position(0)), taken);

    const std::string clip = "    float2 clip1 : SV_ClipDistance1;\n", begin = "VertexOutput main(", end = "    output.t = o;\n";
    for (const std::string* part : {&clip, &begin, &end})
        if (source.find(*part) == std::string::npos) return {};
    source.insert(source.find(clip) + clip.size(), "    float4 place : PLACE;\n    float3 normal : NORMAL;\n");
    // No clip distances: hull shaders take none, and draws with clip planes stay as they are.
    for (const char* name : {"    float4 clip0 : SV_ClipDistance0;\n", "    float2 clip1 : SV_ClipDistance1;\n"}) {
        const size_t at = source.find(name);
        if (at == std::string::npos) return {};
        source.erase(at, std::strlen(name));
    }
    for (const char* name : {"    output.clip0 = ", "    output.clip1 = "}) {
        const size_t at = source.find(name);
        if (at == std::string::npos) return {};
        source.erase(at, source.find('\n', at) + 1 - at);
    }
    source.insert(source.find(begin), "Buffer<uint> g_seams : register(t2);\nstatic float3 g_place = 0.0, g_normal = 0.0;\n");
    source.insert(source.find(end) + end.size(),
                  "    output.place = float4(g_place, g_seams.Load(vertexIndex + g_draw.y) ? 1.0 : 0.0);\n    output.normal = g_normal;\n");
    return source;
}

std::vector<uint8_t> RoundOutline::findSeams(const std::vector<uint32_t>& vertices, int words, const std::vector<uint32_t>& indices) {
    const size_t count = words >= 9 ? vertices.size() / size_t(words) : 0;
    std::vector<uint8_t> seam(count, 0);
    // Vertices at one place: split for their texture, or for a hard edge.
    const auto word = [&](size_t v, int i) { return vertices[v * size_t(words) + size_t(i)]; };
    const auto number = [&](size_t v, int i) { float f; const uint32_t w = word(v, i); std::memcpy(&f, &w, 4); return f; };
    std::map<std::array<uint32_t, 3>, uint32_t> places;
    std::vector<uint32_t> first(count, 0);
    std::vector<uint8_t> hard(count, 0);
    const int normal = words - 5;  // three floats before the two of the texture
    for (const uint32_t v : indices) {
        if (v >= count) continue;
        first[v] = places.try_emplace({word(v, 0), word(v, 1), word(v, 2)}, v).first->second;
        const uint32_t f = first[v];
        for (int i = 0; i < 3; ++i)
            if (!(number(v, normal + i) == number(f, normal + i))) hard[f] = 1;
    }
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    for (size_t i = 0; i + 2 < indices.size(); i += 3)
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = indices[i + size_t(k)], b = indices[i + size_t((k + 1) % 3)];
            if (a >= count || b >= count || first[a] == first[b]) continue;
            ++edges[std::minmax(first[a], first[b])];
        }
    for (const auto& [edge, uses] : edges)
        if (uses != 2) hard[edge.first] = hard[edge.second] = 1;  // the mesh ends here, or branches
    for (const uint32_t v : indices)
        if (v < count) seam[v] = hard[first[v]];
    return seam;
}

ID3D11ShaderResourceView* RoundOutline::known(uint64_t key) const {
    const auto found = seams_.find(key);
    return found == seams_.end() ? nullptr : found->second->view.load();
}

ID3D11ShaderResourceView* RoundOutline::seams(ID3D11Device* device, const Mesh& mesh, const std::vector<uint32_t>& indices) {
    auto& entry = seams_[mesh.key];
    if (entry) return entry->view;
    entry = std::make_shared<Seams>();
    std::vector<uint32_t> vertices(mesh.bytes / 4);
    std::memcpy(vertices.data(), mesh.vertices, vertices.size() * 4);
    std::thread([device, entry, vertices = std::move(vertices), indices, words = mesh.words, endian = mesh.endian]() mutable {
        for (uint32_t& w : vertices) {
            if (endian == 2) w = (w << 24) | ((w & 0xFF00u) << 8) | ((w >> 8) & 0xFF00u) | (w >> 24);
            else if (endian == 1) w = ((w & 0x00FF00FFu) << 8) | ((w >> 8) & 0x00FF00FFu);
            else if (endian == 3) w = (w << 16) | (w >> 16);
        }
        const std::vector<uint8_t> seam = findSeams(vertices, words, indices);
        if (seam.empty()) return;
        D3D11_BUFFER_DESC desc{UINT(seam.size()), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA data{seam.data(), 0, 0};
        ID3D11Buffer* buffer = nullptr;
        if (FAILED(device->CreateBuffer(&desc, &data, &buffer))) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC about{};
        about.Format = DXGI_FORMAT_R8_UINT;
        about.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        about.Buffer.NumElements = UINT(seam.size());
        ID3D11ShaderResourceView* view = nullptr;
        device->CreateShaderResourceView(buffer, &about, &view);
        buffer->Release();
        entry->view = view;
    }).detach();
    return nullptr;
}

}  // namespace tz::gpu
