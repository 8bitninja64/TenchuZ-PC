#pragma once
// Binary DirectX .X files (the "xof 0303bin 0032" meshes of Tenchu Z) as a tree that can be
// edited and written back byte-exact, plus the operations Extras > Play as needs: splitting a
// skinned NPC mesh into player-part pieces and moving them onto the player's skeleton.
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tz::xmesh {

enum : uint16_t { kName = 1, kString = 2, kInt = 3, kGuid = 5, kIntList = 6, kFloatList = 7,
                  kOpenBrace = 10, kCloseBrace = 11, kTemplate = 31 };

struct Token {
    uint16_t type = 0;
    std::string text;              // name / string contents (guid: its 16 bytes)
    std::string terminator;        // the two bytes after a string
    std::vector<uint32_t> words;   // int (one word), int list, float list (raw bits)
};

struct Object;
struct Item {
    enum Kind { kToken, kObject, kRaw } kind = kToken;
    Token token;                     // kToken
    std::shared_ptr<Object> object;  // kObject
    std::vector<Token> raw;          // kRaw: a template definition, kept as read
};

struct Object {
    std::vector<Token> head;  // "Frame" ["name"] [guid]
    std::vector<Item> body;
    std::string kind() const { return head.empty() ? std::string() : head[0].text; }
    std::string name() const { return head.size() > 1 && head[1].type == kName ? head[1].text : std::string(); }
    std::vector<std::shared_ptr<Object>> children(const std::string& kind = {}) const;
    std::vector<Token*> tokens(uint16_t type);  // this object's own data tokens of that type
};

struct File {
    std::string header;      // "xof 0303bin 0032"
    std::vector<Item> root;
};

std::optional<File> parse(const std::vector<uint8_t>& data, std::string* error = nullptr);
std::vector<uint8_t> write(const File& file);
File clone(const File& file);
std::shared_ptr<Object> find(const std::vector<Item>& items, const std::string& kind);

// Body regions of the player model and the part files that carry them.
enum Region { kHead, kArms, kTorso, kHips, kLegs, kRegionCount };
const char* regionName(Region region);

struct PieceInfo {
    size_t vertices = 0, faces = 0, bones = 0, materials = 0;
};

// An NPC mesh (CHAR.bin: one skinned Mesh under frame MD_MODEL) split by the bones each face
// follows, each piece placed in a copy of a player part file (`templatePart`, which gives the
// player's skeleton). Materials are named after their textures (as player parts are). Returns
// false with a reason when the mesh is not of that kind.
struct Split {
    File pieces[kRegionCount];
    PieceInfo info[kRegionCount];
};
bool split(const std::vector<uint8_t>& npcMesh, const std::vector<uint8_t>& templatePart, Split& out,
           std::string* error = nullptr);

// The piece written for one part file: its root frame renamed to the file's name.
std::vector<uint8_t> pieceFor(const File& piece, const std::string& partName);

// A part file whose mesh is one invisible triangle (slots Play as leaves empty).
std::optional<std::vector<uint8_t>> emptyPart(const std::vector<uint8_t>& part, const std::string& partName,
                                              std::string* error = nullptr);

}  // namespace tz::xmesh
