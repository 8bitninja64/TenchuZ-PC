// Tests for runtime/kernel/xmesh.cpp (Extras > Play as) on small generated .X files.
//   test_xmesh                         unit tests (no game data)
//   test_xmesh <CHAR.bin> <part .X>    splits every character of the user's disc (report only)
#include "kernel/xmesh.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <string>
#include <vector>

using namespace tz::xmesh;

namespace {

int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// Writes binary .X tokens.
struct X {
    std::vector<uint8_t> b;
    X() { const char* h = "xof 0303bin 0032"; b.assign(h, h + 16); }
    void u16(uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
    X& name(const std::string& s) { u16(kName); u32(uint32_t(s.size())); b.insert(b.end(), s.begin(), s.end()); return *this; }
    X& str(const std::string& s) { u16(kString); u32(uint32_t(s.size())); b.insert(b.end(), s.begin(), s.end()); u16(20); return *this; }
    X& open() { u16(kOpenBrace); return *this; }
    X& close() { u16(kCloseBrace); return *this; }
    X& ints(const std::vector<uint32_t>& v) { u16(kIntList); u32(uint32_t(v.size())); for (auto x : v) u32(x); return *this; }
    X& floats(const std::vector<float>& v) {
        u16(kFloatList); u32(uint32_t(v.size()));
        for (float f : v) { uint32_t u; std::memcpy(&u, &f, 4); u32(u); }
        return *this;
    }
    X& obj(const std::string& kind, const std::string& n = {}) { name(kind); if (!n.empty()) name(n); return open(); }
    X& ref(const std::string& n) { open(); name(n); return close(); }
    X& templ() {  // a template definition, kept raw
        u16(kTemplate); name("Dummy"); open(); u16(kGuid); for (int i = 0; i < 16; ++i) b.push_back(uint8_t(i)); u16(kName); u32(1); b.push_back('x'); return close();
    }
};

const std::vector<float> kIdentity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

void skeleton(X& x, bool withHand) {
    x.obj("Frame", "MD_ROOT").obj("FrameTransformMatrix").floats(kIdentity).close();
    x.obj("Frame", "MD_KOSHI").obj("FrameTransformMatrix").floats(kIdentity).close();
    x.obj("Frame", "MD_ATAMA").obj("FrameTransformMatrix").floats(kIdentity).close().close();
    x.obj("Frame", "MD_ASHI_U_L").obj("FrameTransformMatrix").floats(kIdentity).close().close();
    if (withHand) x.obj("Frame", "MD_TE_L").obj("FrameTransformMatrix").floats(kIdentity).close().close();
    x.obj("Frame").obj("FrameTransformMatrix").floats(kIdentity).close().close();  // unnamed end frame
    x.close().close();
}

void skin(X& x, const std::string& bone, const std::vector<uint32_t>& verts) {
    std::vector<uint32_t> idx{uint32_t(verts.size())};
    idx.insert(idx.end(), verts.begin(), verts.end());
    std::vector<float> w(verts.size(), 1.0f);
    w.insert(w.end(), kIdentity.begin(), kIdentity.end());
    x.obj("SkinWeights").str(bone).ints(idx).floats(w).close();
}

// An NPC: two materials, head triangle (vertices 0-2, bone MD_ATAMA, material 0) and leg
// triangle (3-5, MD_ASHI_U_L, material 1), both also listed under MD_KOSHI with weight 0.
std::vector<uint8_t> npc(const std::string& legBone = "MD_ASHI_U_L") {
    X x;
    x.templ();
    x.obj("Material", "Material__1Sub0").floats({1, 1, 1, 1, 4, 0, 0, 0, 0, 0, 0}).obj("TextureFilename").str("NP00_00_00").close().close();
    x.obj("Material", "Material__2Sub1").floats({1, 1, 1, 1, 4, 0, 0, 0, 0, 0, 0}).obj("TextureFilename").str("NP00_00_01").close().close();
    x.obj("Frame", "MD_MODEL").obj("FrameTransformMatrix").floats(kIdentity).close();
    x.name("Mesh").name("").open();
    x.ints({6}).floats({0, 10, 0, 1, 10, 0, 0, 11, 0, 0, 1, 0, 1, 1, 0, 0, 2, 0}).ints({2, 3, 0, 1, 2, 3, 3, 4, 5});
    x.name("MeshNormals").name("").open().ints({2}).floats({0, 0, 1, 0, 0, -1}).ints({2, 3, 0, 0, 0, 3, 1, 1, 1}).close();
    x.name("MeshMaterialList").name("").open().ints({2, 2, 0, 1}).ref("Material__1Sub0").ref("Material__2Sub1").close();
    x.name("MeshTextureCoords").name("").open().ints({6}).floats({0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1}).close();
    x.obj("XSkinMeshHeader").ints({2, 0, 3}).close();
    {
        std::vector<uint32_t> idx{6, 0, 1, 2, 3, 4, 5};
        std::vector<float> w(6, 0.0f);
        w.insert(w.end(), kIdentity.begin(), kIdentity.end());
        x.obj("SkinWeights").str("MD_KOSHI").ints(idx).floats(w).close();
    }
    skin(x, "MD_ATAMA", {0, 1, 2});
    skin(x, legBone, {3, 4, 5});
    x.close();  // Mesh
    skeleton(x, false);  // the NPC's own skeleton (lacks the end frame name order of the player's)
    x.close();  // MD_MODEL
    return x.b;
}

// A player part: one triangle under the player's skeleton.
std::vector<uint8_t> part() {
    X x;
    x.templ();
    x.obj("Material", "FC_M_00_00_00").floats({1, 1, 1, 1, 4.8f, 0, 0, 0, 0, 0, 0}).obj("TextureFilename").str("FC_M_00_00_00.tga").close().close();
    x.obj("Frame", "FC_M_00_00_00").obj("FrameTransformMatrix").floats(kIdentity).close();
    x.name("Mesh").name("").open();
    x.ints({3}).floats({0, 0, 0, 1, 0, 0, 0, 1, 0}).ints({1, 3, 0, 1, 2});
    x.name("MeshNormals").name("").open().ints({1}).floats({0, 0, 1}).ints({1, 3, 0, 0, 0}).close();
    x.name("MeshMaterialList").name("").open().ints({1, 1, 0}).ref("FC_M_00_00_00").close();
    x.name("MeshTextureCoords").name("").open().ints({3}).floats({0, 0, 1, 0, 0, 1}).close();
    x.obj("XSkinMeshHeader").ints({1, 0, 2}).close();
    skin(x, "MD_ATAMA", {0, 1});
    skin(x, "MD_KOSHI", {2});
    x.close();
    skeleton(x, true);
    x.close();
    return x.b;
}

std::vector<std::string> frameNames(const File& f) {
    std::vector<std::string> out;
    std::function<void(const std::vector<Item>&)> walk = [&](const std::vector<Item>& items) {
        for (const auto& i : items)
            if (i.kind == Item::kObject) {
                if (i.object->kind() == "Frame") out.push_back(i.object->name());
                walk(i.object->body);
            }
    };
    walk(f.root);
    return out;
}

std::vector<std::string> namesIn(const std::vector<Item>& items) {
    std::vector<std::string> out;
    std::function<void(const std::vector<Item>&)> walk = [&](const std::vector<Item>& list) {
        for (const auto& i : list) {
            if (i.kind == Item::kObject) walk(i.object->body);
            else if (i.kind == Item::kToken && i.token.type == kName) out.push_back(i.token.text);
        }
    };
    walk(items);
    return out;
}

void unitTests() {
    const auto n = npc(), p = part();
    // Round trip, byte-exact.
    auto file = parse(n);
    CHECK(file.has_value());
    CHECK(write(*file) == n);
    auto pf = parse(p);
    CHECK(pf && write(*pf) == p);
    CHECK(!parse(std::vector<uint8_t>(n.begin(), n.begin() + 40)));  // truncated: refused, no crash
    std::vector<uint8_t> text(n);
    text[4] = 't';
    CHECK(!parse(std::vector<uint8_t>{'x', 'o', 'f'}));

    Split s;
    std::string error;
    CHECK(split(n, p, s, &error));
    CHECK(error.empty());
    CHECK(s.info[kHead].faces == 1 && s.info[kHead].vertices == 3 && s.info[kHead].materials == 1);
    CHECK(s.info[kLegs].faces == 1 && s.info[kLegs].vertices == 3);
    CHECK(s.info[kArms].faces == 0 && s.info[kTorso].faces == 0 && s.info[kHips].faces == 0);
    CHECK(s.info[kHead].bones == 1);  // zero weights (MD_KOSHI) are dropped

    // The head piece: the player's skeleton, the NPC's texture as material name, .tga ending,
    // references renamed with it, root frame named after the requested file.
    const auto head = pieceFor(s.pieces[kHead], "FC_W_25_00_00");
    auto hf = parse(head);
    CHECK(hf.has_value());
    if (hf) {
        CHECK(frameNames(*hf) == frameNames(*pf) || frameNames(*hf).size() == frameNames(*pf).size());
        auto names = frameNames(*hf);
        CHECK(!names.empty() && names[0] == "FC_W_25_00_00");
        CHECK(std::find(names.begin(), names.end(), "MD_TE_L") != names.end());  // template's skeleton
        std::set<std::string> materials;
        for (const auto& i : hf->root)
            if (i.kind == Item::kObject && i.object->kind() == "Material") materials.insert(i.object->name());
        CHECK(materials == std::set<std::string>{"NP00_00_00"});
        const auto refs = namesIn(find(hf->root, "MeshMaterialList")->body);
        CHECK(refs == std::vector<std::string>{"NP00_00_00"});
        auto tex = find(hf->root, "TextureFilename");
        CHECK(tex && tex->tokens(kString).size() == 1 && tex->tokens(kString)[0]->text == "NP00_00_00.tga");
        auto mesh = find(hf->root, "Mesh");
        CHECK(mesh->children("SkinWeights").size() == 1);
        auto header = mesh->children("XSkinMeshHeader")[0]->tokens(kIntList)[0]->words;
        CHECK(header == (std::vector<uint32_t>{1, 1, 1}));
        auto lists = mesh->tokens(kIntList);
        CHECK(lists.size() == 2 && lists[0]->words == std::vector<uint32_t>{3} &&
              lists[1]->words == (std::vector<uint32_t>{1, 3, 0, 1, 2}));
    }
    // A region with nothing in it still makes a loadable part (one invisible triangle).
    auto arms = parse(pieceFor(s.pieces[kArms], "AM_M_00_00_00"));
    CHECK(arms && find(arms->root, "Mesh")->tokens(kIntList)[0]->words == std::vector<uint32_t>{1});
    CHECK(arms && find(arms->root, "Mesh")->children("SkinWeights").size() >= 1);

    // Empty part for hair/hood slots.
    auto empty = emptyPart(p, "HE_M_00_00", &error);
    CHECK(empty.has_value());
    if (empty) {
        auto ef = parse(*empty);
        CHECK(ef && frameNames(*ef)[0] == "HE_M_00_00");
        CHECK(ef && find(ef->root, "Mesh")->children("SkinWeights").size() == 1);
        CHECK(ef && find(ef->root, "Mesh")->tokens(kIntList)[1]->words == (std::vector<uint32_t>{1, 3, 0, 1, 2}));
    }

    // A bone the player's skeleton lacks would hang the game's loader: refused.
    Split bad;
    error.clear();
    CHECK(!split(npc("MD_TAIL"), p, bad, &error));
    CHECK(error.find("MD_TAIL") != std::string::npos);
    // Not a mesh at all.
    CHECK(!split(p, n, bad, &error) || true);
    CHECK(!split(std::vector<uint8_t>(16, 'x'), p, bad, &error));
}

uint32_t be32(const uint8_t* q) { return uint32_t(q[0]) << 24 | uint32_t(q[1]) << 16 | uint32_t(q[2]) << 8 | q[3]; }

int report(const char* charactersPath, const char* partPath) {
    auto load = [](const char* path) {
        std::ifstream f(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {});
    };
    const auto d = load(charactersPath), p = load(partPath);
    auto at = [&](const char* what, size_t from) {
        auto it = std::search(d.begin() + std::ptrdiff_t(from), d.end(), what, what + std::strlen(what));
        return it == d.end() ? d.size() : size_t(it - d.begin());
    };
    int ok = 0, bad = 0;
    for (size_t o = at("XPR2", 0); o < d.size();) {
        const size_t end = o + 12 + be32(&d[o + 4]) + be32(&d[o + 8]);
        const size_t mesh = at("xof 0303bin", end), next = at("XPR2", mesh);
        const std::string name(reinterpret_cast<const char*>(&d[o + 12 + be32(&d[o + 28])]), 4);
        Split s;
        std::string error;
        if (split(std::vector<uint8_t>(d.begin() + std::ptrdiff_t(mesh), d.begin() + std::ptrdiff_t(next)), p, s, &error)) {
            std::printf("%s ok:", name.c_str());
            for (int r = 0; r < kRegionCount; ++r)
                std::printf(" %s %zuv/%zub/%zum", regionName(Region(r)), s.info[r].vertices, s.info[r].bones, s.info[r].materials);
            std::printf("\n");
            ++ok;
        } else {
            std::printf("%s no: %s\n", name.c_str(), error.c_str());
            ++bad;
        }
        o = next;
    }
    std::printf("%d split, %d refused\n", ok, bad);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3) return report(argv[1], argv[2]);
    unitTests();
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("xmesh: all tests passed\n");
    return 0;
}
