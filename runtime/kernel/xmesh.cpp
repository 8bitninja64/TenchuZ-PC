#include "xmesh.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>

namespace tz::xmesh {
namespace {

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
void put16(std::vector<uint8_t>& out, uint16_t v) { out.push_back(uint8_t(v)); out.push_back(uint8_t(v >> 8)); }
void put32(std::vector<uint8_t>& out, uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i))); }
uint32_t floatBits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
float bitsFloat(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

bool readTokens(const std::vector<uint8_t>& data, std::vector<Token>& out, std::string* error) {
    size_t i = 16;
    const size_t n = data.size();
    auto fail = [&](const char* what) { if (error) *error = what; return false; };
    while (i + 2 <= n) {
        Token t;
        t.type = le16(&data[i]);
        i += 2;
        if (t.type == 0) break;
        switch (t.type) {
        case kName:
        case kString: {
            if (i + 4 > n) return fail("truncated name");
            const uint32_t len = le32(&data[i]);
            i += 4;
            if (len > n - i) return fail("truncated name");
            t.text.assign(reinterpret_cast<const char*>(&data[i]), len);
            i += len;
            if (t.type == kString) {
                if (i + 2 > n) return fail("truncated string");
                t.terminator.assign(reinterpret_cast<const char*>(&data[i]), 2);
                i += 2;
            }
            break;
        }
        case kInt:
            if (i + 4 > n) return fail("truncated int");
            t.words = {le32(&data[i])};
            i += 4;
            break;
        case kGuid:
            if (i + 16 > n) return fail("truncated guid");
            t.text.assign(reinterpret_cast<const char*>(&data[i]), 16);
            i += 16;
            break;
        case kIntList:
        case kFloatList: {
            if (i + 4 > n) return fail("truncated list");
            const uint32_t count = le32(&data[i]);
            i += 4;
            if (count > (n - i) / 4) return fail("truncated list");
            t.words.resize(count);
            for (uint32_t k = 0; k < count; ++k) t.words[k] = le32(&data[i + 4 * k]);
            i += 4 * size_t(count);
            break;
        }
        default:
            break;  // punctuation and keywords carry no data
        }
        out.push_back(std::move(t));
    }
    return true;
}

void encode(const Token& t, std::vector<uint8_t>& out) {
    put16(out, t.type);
    switch (t.type) {
    case kName:
    case kString:
        put32(out, uint32_t(t.text.size()));
        out.insert(out.end(), t.text.begin(), t.text.end());
        if (t.type == kString) out.insert(out.end(), t.terminator.begin(), t.terminator.end());
        break;
    case kInt: put32(out, t.words.empty() ? 0 : t.words[0]); break;
    case kGuid: out.insert(out.end(), t.text.begin(), t.text.end()); break;
    case kIntList:
    case kFloatList:
        put32(out, uint32_t(t.words.size()));
        for (uint32_t w : t.words) put32(out, w);
        break;
    default: break;
    }
}

void encodeItems(const std::vector<Item>& items, std::vector<uint8_t>& out) {
    for (const auto& item : items) {
        if (item.kind == Item::kToken) encode(item.token, out);
        else if (item.kind == Item::kRaw) for (const auto& t : item.raw) encode(t, out);
        else {
            for (const auto& t : item.object->head) encode(t, out);
            put16(out, kOpenBrace);
            encodeItems(item.object->body, out);
            put16(out, kCloseBrace);
        }
    }
}

Token makeToken(uint16_t type, std::string text = {}) { Token t; t.type = type; t.text = std::move(text); return t; }
Item tokenItem(Token t) { Item i; i.kind = Item::kToken; i.token = std::move(t); return i; }

std::shared_ptr<Object> deepCopy(const std::shared_ptr<Object>& object);
std::vector<Item> deepCopy(const std::vector<Item>& items) {
    std::vector<Item> out = items;
    for (auto& item : out)
        if (item.kind == Item::kObject) item.object = deepCopy(item.object);
    return out;
}
std::shared_ptr<Object> deepCopy(const std::shared_ptr<Object>& object) {
    auto copy = std::make_shared<Object>();
    copy->head = object->head;
    copy->body = deepCopy(object->body);
    return copy;
}

std::vector<Token*> dataTokens(Object& object) {
    std::vector<Token*> out;
    for (auto& item : object.body)
        if (item.kind == Item::kToken && (item.token.type == kIntList || item.token.type == kFloatList ||
                                          item.token.type == kString || item.token.type == kInt))
            out.push_back(&item.token);
    return out;
}

void removeChildren(Object& object, const std::string& kind) {
    object.body.erase(std::remove_if(object.body.begin(), object.body.end(),
                                     [&](const Item& i) { return i.kind == Item::kObject && i.object->kind() == kind; }),
                      object.body.end());
}

std::shared_ptr<Object> rootFrame(std::vector<Item>& root) {
    for (auto& item : root)
        if (item.kind == Item::kObject && item.object->kind() == "Frame") return item.object;
    return nullptr;
}

std::vector<std::vector<uint32_t>> decodeFaces(const std::vector<uint32_t>& list, bool& ok) {
    std::vector<std::vector<uint32_t>> faces;
    ok = !list.empty();
    if (!ok) return faces;
    size_t i = 1;
    for (uint32_t f = 0; f < list[0]; ++f) {
        if (i >= list.size() || list[i] > list.size() - i - 1) { ok = false; return faces; }
        faces.emplace_back(list.begin() + std::ptrdiff_t(i + 1), list.begin() + std::ptrdiff_t(i + 1 + list[i]));
        i += 1 + list[i];
    }
    return faces;
}

std::vector<uint32_t> encodeFaces(const std::vector<std::vector<uint32_t>>& faces) {
    std::vector<uint32_t> out{uint32_t(faces.size())};
    for (const auto& f : faces) {
        out.push_back(uint32_t(f.size()));
        out.insert(out.end(), f.begin(), f.end());
    }
    return out;
}

Region regionOf(const std::string& bone) {
    static const std::map<std::string, Region> regions = {
        {"MD_ATAMA", kHead}, {"MD_KUBI", kHead},
        {"MD_KATA_L", kArms}, {"MD_UDE_U_L", kArms}, {"MD_UDE_D_L", kArms}, {"MD_TE_L", kArms},
        {"MD_SODE_U_L", kArms}, {"MD_SODE_D_L", kArms},
        {"MD_KATA_R", kArms}, {"MD_UDE_U_R", kArms}, {"MD_UDE_D_R", kArms}, {"MD_TE_R", kArms},
        {"MD_SODE_U_R", kArms}, {"MD_SODE_D_R", kArms},
        {"MD_MUNE", kTorso}, {"MD_HARA", kTorso},
        {"MD_KOSHI", kHips},
        {"MD_ASHI_U_L", kLegs}, {"MD_ASHI_D_L", kLegs}, {"MD_KAKATO_L", kLegs},
        {"MD_ASHI_U_R", kLegs}, {"MD_ASHI_D_R", kLegs}, {"MD_KAKATO_R", kLegs},
    };
    auto it = regions.find(bone);
    return it == regions.end() ? kRegionCount : it->second;
}

// The parts of an NPC mesh the split reads.
struct SourceMesh {
    uint32_t vertexCount = 0;
    std::vector<uint32_t> positions;  // 3 per vertex (float bits)
    std::vector<std::vector<uint32_t>> faces, normalFaces;
    std::vector<uint32_t> normals;    // 3 per normal
    std::vector<uint32_t> uvs;        // 2 per vertex
    std::vector<uint32_t> faceMaterial;
    std::vector<std::vector<Item>> materials;  // per material: "{ name }" tokens or an inline object
    std::vector<std::string> materialRefs;     // referenced top-level material name ("" for inline)
    struct Bone { std::string name; std::vector<uint32_t> vertices, weights, matrix; };
    std::vector<Bone> bones;
    std::vector<std::map<size_t, float>> vertexBones;  // bone index -> weight
};

bool readSource(Object& mesh, SourceMesh& s, std::string& error) {
    auto data = dataTokens(mesh);
    if (data.size() < 3 || data[0]->type != kIntList || data[1]->type != kFloatList || data[2]->type != kIntList ||
        data[0]->words.size() != 1) { error = "unexpected Mesh layout"; return false; }
    s.vertexCount = data[0]->words[0];
    s.positions = data[1]->words;
    bool ok = false;
    s.faces = decodeFaces(data[2]->words, ok);
    if (!ok || s.positions.size() != size_t(s.vertexCount) * 3) { error = "bad Mesh data"; return false; }
    for (const auto& f : s.faces)
        for (uint32_t v : f)
            if (v >= s.vertexCount) { error = "face index out of range"; return false; }
    auto normals = mesh.children("MeshNormals");
    auto materials = mesh.children("MeshMaterialList");
    auto uvs = mesh.children("MeshTextureCoords");
    if (normals.size() != 1 || materials.size() != 1 || uvs.size() != 1) { error = "mesh lacks normals, materials or uvs"; return false; }
    auto nd = dataTokens(*normals[0]);
    if (nd.size() < 3 || nd[0]->words.size() != 1) { error = "unexpected MeshNormals"; return false; }
    s.normals = nd[1]->words;
    s.normalFaces = decodeFaces(nd[2]->words, ok);
    if (!ok || s.normalFaces.size() != s.faces.size() || s.normals.size() != size_t(nd[0]->words[0]) * 3) {
        error = "bad MeshNormals"; return false;
    }
    auto md = dataTokens(*materials[0]);
    if (md.empty() || md[0]->words.size() < 2 || md[0]->words[1] != s.faces.size()) { error = "bad MeshMaterialList"; return false; }
    s.faceMaterial.assign(md[0]->words.begin() + 2, md[0]->words.end());
    if (s.faceMaterial.size() == 1 && s.faces.size() > 1) s.faceMaterial.resize(s.faces.size(), s.faceMaterial[0]);
    if (s.faceMaterial.size() != s.faces.size()) { error = "bad material indices"; return false; }
    const auto& mb = materials[0]->body;
    for (size_t i = 0; i < mb.size(); ++i) {
        if (mb[i].kind == Item::kObject) {
            s.materials.push_back({Item{Item::kObject, {}, deepCopy(mb[i].object), {}}});
            s.materialRefs.emplace_back();
        } else if (mb[i].kind == Item::kToken && mb[i].token.type == kOpenBrace && i + 2 < mb.size() &&
                   mb[i + 1].kind == Item::kToken && mb[i + 1].token.type == kName) {
            s.materials.push_back({mb[i], mb[i + 1], mb[i + 2]});
            s.materialRefs.push_back(mb[i + 1].token.text);
            i += 2;
        }
    }
    for (uint32_t m : s.faceMaterial)
        if (m >= s.materials.size()) { error = "material index out of range"; return false; }
    auto ud = dataTokens(*uvs[0]);
    if (ud.size() < 2 || ud[1]->words.size() != size_t(s.vertexCount) * 2) { error = "bad MeshTextureCoords"; return false; }
    s.uvs = ud[1]->words;
    s.vertexBones.resize(s.vertexCount);
    for (auto& sw : mesh.children("SkinWeights")) {
        auto d = dataTokens(*sw);
        if (d.size() < 3 || d[0]->type != kString || d[1]->words.empty()) { error = "bad SkinWeights"; return false; }
        const uint32_t n = d[1]->words[0];
        if (d[1]->words.size() != size_t(n) + 1 || d[2]->words.size() != size_t(n) + 16) { error = "bad SkinWeights"; return false; }
        SourceMesh::Bone bone;
        bone.name = d[0]->text;
        bone.vertices.assign(d[1]->words.begin() + 1, d[1]->words.end());
        bone.weights.assign(d[2]->words.begin(), d[2]->words.begin() + n);
        bone.matrix.assign(d[2]->words.begin() + n, d[2]->words.end());
        for (size_t k = 0; k < n; ++k) {
            if (bone.vertices[k] >= s.vertexCount) { error = "skin vertex out of range"; return false; }
            const float w = bitsFloat(bone.weights[k]);
            if (w > 0) s.vertexBones[bone.vertices[k]][s.bones.size()] = w;
        }
        s.bones.push_back(std::move(bone));
    }
    if (s.bones.empty()) { error = "mesh is not skinned"; return false; }
    return true;
}

// Names each top-level material after its texture (TA00_00_00) and gives texture file names
// the .tga ending player parts use; references follow the new names.
void nameMaterialsLikeParts(File& file) {
    std::map<std::string, std::string> renamed;
    auto fixTexture = [](Object& material) -> std::string {
        for (auto& tf : material.children("TextureFilename"))
            for (auto* t : tf->tokens(kString)) {
                const std::string base = t->text.substr(0, t->text.find('.'));
                if (t->text.find('.') == std::string::npos) t->text += ".tga";
                return base;
            }
        return {};
    };
    for (auto& item : file.root)
        if (item.kind == Item::kObject && item.object->kind() == "Material" && item.object->head.size() > 1) {
            const std::string base = fixTexture(*item.object);
            if (!base.empty()) {
                renamed[item.object->head[1].text] = base;
                item.object->head[1].text = base;
            }
        }
    std::function<void(std::vector<Item>&)> walk = [&](std::vector<Item>& items) {
        for (auto& item : items) {
            if (item.kind == Item::kObject) {
                if (item.object->kind() == "Material") fixTexture(*item.object);
                walk(item.object->body);
            } else if (item.kind == Item::kToken && item.token.type == kName) {
                if (auto it = renamed.find(item.token.text); it != renamed.end()) item.token.text = it->second;
            }
        }
    };
    walk(file.root);
}

}  // namespace

std::vector<std::shared_ptr<Object>> Object::children(const std::string& wanted) const {
    std::vector<std::shared_ptr<Object>> out;
    for (const auto& item : body)
        if (item.kind == Item::kObject && (wanted.empty() || item.object->kind() == wanted)) out.push_back(item.object);
    return out;
}

std::vector<Token*> Object::tokens(uint16_t type) {
    std::vector<Token*> out;
    for (auto& item : body)
        if (item.kind == Item::kToken && item.token.type == type) out.push_back(&item.token);
    return out;
}

std::optional<File> parse(const std::vector<uint8_t>& data, std::string* error) {
    if (data.size() < 16 || std::memcmp(data.data(), "xof 0303bin ", 12) != 0) {
        if (error) *error = "not a binary .X file";
        return std::nullopt;
    }
    std::vector<Token> toks;
    if (!readTokens(data, toks, error)) return std::nullopt;
    File file;
    file.header.assign(reinterpret_cast<const char*>(data.data()), 16);
    std::vector<std::vector<Item>*> stack{&file.root};
    auto openReference = [](const std::vector<Item>& body) {
        return body.size() >= 2 && body.back().kind == Item::kToken && body.back().token.type == kName &&
               body[body.size() - 2].kind == Item::kToken && body[body.size() - 2].token.type == kOpenBrace;
    };
    for (size_t i = 0; i < toks.size();) {
        const Token& t = toks[i];
        if (t.type == kTemplate) {
            size_t j = i;
            int depth = 0;
            for (; j < toks.size(); ++j) {
                if (toks[j].type == kOpenBrace) ++depth;
                else if (toks[j].type == kCloseBrace && --depth == 0) break;
            }
            if (j >= toks.size()) { if (error) *error = "unterminated template"; return std::nullopt; }
            Item raw;
            raw.kind = Item::kRaw;
            raw.raw.assign(toks.begin() + std::ptrdiff_t(i), toks.begin() + std::ptrdiff_t(j + 1));
            stack.back()->push_back(std::move(raw));
            i = j + 1;
            continue;
        }
        if (t.type == kName) {
            const bool reference = i > 0 && toks[i - 1].type == kOpenBrace && i + 1 < toks.size() &&
                                   toks[i + 1].type == kCloseBrace;
            size_t j = i + 1;
            while (j < toks.size() && (toks[j].type == kName || toks[j].type == kGuid)) ++j;
            if (!reference && j < toks.size() && toks[j].type == kOpenBrace) {
                auto object = std::make_shared<Object>();
                object->head.assign(toks.begin() + std::ptrdiff_t(i), toks.begin() + std::ptrdiff_t(j));
                Item item;
                item.kind = Item::kObject;
                item.object = object;
                stack.back()->push_back(item);
                stack.push_back(&object->body);
                i = j + 1;
                continue;
            }
        }
        if (t.type == kCloseBrace && stack.size() > 1 && !openReference(*stack.back())) {
            stack.pop_back();
            ++i;
            continue;
        }
        stack.back()->push_back(tokenItem(t));
        ++i;
    }
    if (stack.size() != 1) {
        if (error) *error = "unbalanced braces";
        return std::nullopt;
    }
    return file;
}

std::vector<uint8_t> write(const File& file) {
    std::vector<uint8_t> out(file.header.begin(), file.header.end());
    encodeItems(file.root, out);
    return out;
}

File clone(const File& file) { return File{file.header, deepCopy(file.root)}; }

std::shared_ptr<Object> find(const std::vector<Item>& items, const std::string& kind) {
    for (const auto& item : items)
        if (item.kind == Item::kObject) {
            if (item.object->kind() == kind) return item.object;
            if (auto found = find(item.object->body, kind)) return found;
        }
    return nullptr;
}

const char* regionName(Region region) {
    static const char* names[] = {"head", "arms", "torso", "hips", "legs"};
    return region < kRegionCount ? names[region] : "?";
}

bool split(const std::vector<uint8_t>& npcMesh, const std::vector<uint8_t>& templatePart, Split& out,
           std::string* error) {
    std::string why;
    auto fail = [&](const std::string& reason) { if (error) *error = reason; return false; };
    auto npc = parse(npcMesh, &why);
    if (!npc) return fail("NPC mesh: " + why);
    auto part = parse(templatePart, &why);
    if (!part) return fail("player part: " + why);
    auto npcMeshObject = find(npc->root, "Mesh");
    auto templateFrame = rootFrame(part->root);
    if (!npcMeshObject || !templateFrame || templateFrame->children("Mesh").empty()) return fail("no mesh");
    SourceMesh s;
    if (!readSource(*npcMeshObject, s, why)) return fail(why);
    // Every bone must exist in the player's skeleton: the game waits forever for a missing one.
    std::set<std::string> frames;
    std::function<void(const std::vector<Item>&)> collect = [&](const std::vector<Item>& items) {
        for (const auto& item : items)
            if (item.kind == Item::kObject) {
                if (item.object->kind() == "Frame") frames.insert(item.object->name());
                collect(item.object->body);
            }
    };
    collect(part->root);
    for (const auto& bone : s.bones)
        if (!frames.count(bone.name)) return fail("bone " + bone.name + " is not in the player's skeleton");

    // Each face goes to the region whose bones move it most.
    std::vector<std::vector<size_t>> regionFaces(kRegionCount);
    for (size_t f = 0; f < s.faces.size(); ++f) {
        float score[kRegionCount] = {};
        for (uint32_t v : s.faces[f])
            for (const auto& [bone, w] : s.vertexBones[v]) {
                const Region r = regionOf(s.bones[bone].name);
                if (r < kRegionCount) score[r] += w;
            }
        size_t best = kHips;
        float bestScore = 0;
        for (size_t r = 0; r < kRegionCount; ++r)
            if (score[r] > bestScore) { bestScore = score[r]; best = r; }
        regionFaces[best].push_back(f);
    }

    for (size_t r = 0; r < kRegionCount; ++r) {
        const auto& faces = regionFaces[r];
        File piece = clone(*npc);
        auto mesh = find(piece.root, "Mesh");
        std::map<uint32_t, uint32_t> vmap, nmap, mmap;
        std::vector<uint32_t> vorder, norder, morder;
        std::vector<std::vector<uint32_t>> newFaces, newNormalFaces;
        std::vector<uint32_t> newMaterials;
        auto index = [](std::map<uint32_t, uint32_t>& m, std::vector<uint32_t>& order, uint32_t key) {
            auto [it, added] = m.emplace(key, uint32_t(order.size()));
            if (added) order.push_back(key);
            return it->second;
        };
        for (size_t f : faces) {
            std::vector<uint32_t> face, nface;
            for (uint32_t v : s.faces[f]) face.push_back(index(vmap, vorder, v));
            for (uint32_t n : s.normalFaces[f]) nface.push_back(index(nmap, norder, n));
            newFaces.push_back(std::move(face));
            newNormalFaces.push_back(std::move(nface));
            newMaterials.push_back(index(mmap, morder, s.faceMaterial[f]));
        }
        if (faces.empty()) {
            // A region the NPC has nothing in: one invisible triangle on its first vertex.
            vorder = {0};
            vmap = {{0, 0}};
            norder = {0};
            newFaces = {{0, 0, 0}};
            newNormalFaces = {{0, 0, 0}};
            morder = {0};
            newMaterials = {0};
        }
        auto data = dataTokens(*mesh);
        data[0]->words = {uint32_t(vorder.size())};
        data[1]->words.clear();
        for (uint32_t v : vorder) data[1]->words.insert(data[1]->words.end(), s.positions.begin() + 3 * v, s.positions.begin() + 3 * v + 3);
        data[2]->words = encodeFaces(newFaces);
        auto nd = dataTokens(*mesh->children("MeshNormals")[0]);
        nd[0]->words = {uint32_t(norder.size())};
        nd[1]->words.clear();
        for (uint32_t n : norder) nd[1]->words.insert(nd[1]->words.end(), s.normals.begin() + 3 * n, s.normals.begin() + 3 * n + 3);
        nd[2]->words = encodeFaces(newNormalFaces);
        auto materialList = mesh->children("MeshMaterialList")[0];
        Token list;
        list.type = kIntList;
        list.words = {uint32_t(morder.size()), uint32_t(newMaterials.size())};
        list.words.insert(list.words.end(), newMaterials.begin(), newMaterials.end());
        materialList->body = {tokenItem(list)};
        for (uint32_t m : morder) {
            auto items = s.materials[m];
            for (auto& item : items)
                if (item.kind == Item::kObject) item.object = deepCopy(item.object);
            materialList->body.insert(materialList->body.end(), items.begin(), items.end());
        }
        auto ud = dataTokens(*mesh->children("MeshTextureCoords")[0]);
        ud[0]->words = {uint32_t(vorder.size())};
        ud[1]->words.clear();
        for (uint32_t v : vorder) ud[1]->words.insert(ud[1]->words.end(), s.uvs.begin() + 2 * v, s.uvs.begin() + 2 * v + 2);
        removeChildren(*mesh, "VertexDuplicationIndices");
        const auto skinTemplate = deepCopy(mesh->children("SkinWeights")[0]);
        removeChildren(*mesh, "SkinWeights");
        std::vector<uint32_t> perVertex(vorder.size());
        std::vector<std::set<size_t>> vertexBoneSets(vorder.size());
        size_t kept = 0;
        for (size_t b = 0; b < s.bones.size(); ++b) {
            const auto& bone = s.bones[b];
            std::vector<uint32_t> verts, weights;
            for (size_t k = 0; k < bone.vertices.size(); ++k) {
                auto it = vmap.find(bone.vertices[k]);
                if (it == vmap.end() || bitsFloat(bone.weights[k]) <= 0) continue;
                verts.push_back(it->second);
                weights.push_back(bone.weights[k]);
                ++perVertex[it->second];
                vertexBoneSets[it->second].insert(b);
            }
            if (faces.empty() && verts.empty() && kept == 0 && b + 1 == s.bones.size()) {
                verts = {0};
                weights = {floatBits(1.0f)};
                perVertex[0] = 1;
            }
            if (verts.empty()) continue;
            auto sw = deepCopy(skinTemplate);
            auto d = dataTokens(*sw);
            d[0]->text = bone.name;
            d[1]->words = {uint32_t(verts.size())};
            d[1]->words.insert(d[1]->words.end(), verts.begin(), verts.end());
            d[2]->words = weights;
            d[2]->words.insert(d[2]->words.end(), bone.matrix.begin(), bone.matrix.end());
            Item item;
            item.kind = Item::kObject;
            item.object = sw;
            mesh->body.push_back(item);
            ++kept;
        }
        uint32_t perFace = 0;
        for (const auto& face : newFaces) {
            std::set<size_t> bones;
            for (uint32_t v : face) bones.insert(vertexBoneSets[v].begin(), vertexBoneSets[v].end());
            perFace = std::max<uint32_t>(perFace, uint32_t(bones.size()));
        }
        auto header = mesh->children("XSkinMeshHeader");
        if (header.empty()) return fail("no XSkinMeshHeader");
        auto hd = dataTokens(*header[0]);
        if (hd.empty()) return fail("bad XSkinMeshHeader");
        hd[0]->words = {*std::max_element(perVertex.begin(), perVertex.end()), perFace, uint32_t(kept)};

        // Only the materials this piece uses stay at the top level.
        std::set<std::string> used;
        for (uint32_t m : morder)
            if (!s.materialRefs[m].empty()) used.insert(s.materialRefs[m]);
        std::vector<Item> materials;
        for (auto& item : piece.root)
            if (item.kind == Item::kObject && item.object->kind() == "Material" && used.count(item.object->name()))
                materials.push_back(item);
        File named{piece.header, materials};
        Item meshItem;
        meshItem.kind = Item::kObject;
        meshItem.object = mesh;
        named.root.push_back(meshItem);
        nameMaterialsLikeParts(named);

        // The player's part file with this mesh and these materials.
        File result = clone(*part);
        auto frame = rootFrame(result.root);
        for (auto& item : frame->body)
            if (item.kind == Item::kObject && item.object->kind() == "Mesh") { item.object = named.root.back().object; break; }
        result.root.erase(std::remove_if(result.root.begin(), result.root.end(),
                                         [](const Item& i) { return i.kind == Item::kObject && i.object->kind() == "Material"; }),
                          result.root.end());
        auto firstObject = std::find_if(result.root.begin(), result.root.end(), [](const Item& i) { return i.kind == Item::kObject; });
        result.root.insert(firstObject, named.root.begin(), named.root.end() - 1);
        out.pieces[r] = std::move(result);
        out.info[r] = {faces.empty() ? 0 : vorder.size(), faces.size(), kept, morder.size()};
    }
    return true;
}

std::vector<uint8_t> pieceFor(const File& piece, const std::string& partName) {
    File copy = clone(piece);
    if (auto frame = rootFrame(copy.root); frame && frame->head.size() > 1 && frame->head[1].type == kName)
        frame->head[1].text = partName;
    return write(copy);
}

std::optional<std::vector<uint8_t>> emptyPart(const std::vector<uint8_t>& data, const std::string& partName,
                                              std::string* error) {
    auto file = parse(data, error);
    if (!file) return std::nullopt;
    auto mesh = find(file->root, "Mesh");
    auto fail = [&](const char* reason) { if (error) *error = reason; return std::optional<std::vector<uint8_t>>(); };
    if (!mesh) return fail("no mesh");
    auto d = dataTokens(*mesh);
    auto normals = mesh->children("MeshNormals");
    auto materials = mesh->children("MeshMaterialList");
    auto uvs = mesh->children("MeshTextureCoords");
    auto skins = mesh->children("SkinWeights");
    auto header = mesh->children("XSkinMeshHeader");
    if (d.size() < 3 || normals.size() != 1 || materials.size() != 1 || uvs.size() != 1 || skins.empty() || header.empty())
        return fail("unexpected part layout");
    d[0]->words = {3};
    d[1]->words.assign(9, 0);
    d[2]->words = {1, 3, 0, 1, 2};
    auto nd = dataTokens(*normals[0]);
    if (nd.size() < 3) return fail("bad normals");
    nd[0]->words = {1};
    nd[1]->words = {0, floatBits(1.0f), 0};
    nd[2]->words = {1, 3, 0, 0, 0};
    auto md = dataTokens(*materials[0]);
    if (md.empty() || md[0]->words.empty()) return fail("bad materials");
    md[0]->words = {md[0]->words[0], 1, 0};
    auto ud = dataTokens(*uvs[0]);
    if (ud.size() < 2) return fail("bad uvs");
    ud[0]->words = {3};
    ud[1]->words.assign(6, 0);
    removeChildren(*mesh, "SkinWeights");
    mesh->body.push_back(Item{Item::kObject, {}, skins[0], {}});
    auto sd = dataTokens(*skins[0]);
    if (sd.size() < 3 || sd[2]->words.size() < 16) return fail("bad skin");
    std::vector<uint32_t> matrix(sd[2]->words.end() - 16, sd[2]->words.end());
    sd[1]->words = {3, 0, 1, 2};
    sd[2]->words = {floatBits(1.0f), floatBits(1.0f), floatBits(1.0f)};
    sd[2]->words.insert(sd[2]->words.end(), matrix.begin(), matrix.end());
    auto hd = dataTokens(*header[0]);
    if (hd.empty()) return fail("bad skin header");
    hd[0]->words = {1, 1, 1};
    removeChildren(*mesh, "VertexDuplicationIndices");
    return pieceFor(*file, partName);
}

}  // namespace tz::xmesh
