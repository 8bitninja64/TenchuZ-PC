// Extras > Play as (play_as.h).
#include "play_as.h"

#include "host/settings.h"
#include "kernel.h"
#include "mod_manager.h"
#include "xmesh.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace tz::playas {
namespace {

constexpr const char* kCharacters = "DATA/MODEL/BIN/CHAR.bin";
constexpr const char* kBodyTemplate = "DATA/MODEL/FRONT/PLAYER/FC_M_00_00_00.X";  // MD_* skeleton
constexpr const char* kEmptyTemplate = "DATA/MODEL/FRONT/PLAYER/HE_M_00_00.X";
constexpr const char* kPlayerFolder = "data/model/front/player/";
// Bump when the generated files change, so caches from older versions are rebuilt.
constexpr const char* kCacheVersion = "play-as 1";

std::mutex g_mutex;
std::string g_builtId;      // character whose pieces are in memory
bool g_built = false;
std::string g_error;        // why g_builtId could not be built
xmesh::Split g_split;
std::vector<uint8_t> g_emptyTemplate;
std::set<std::string> g_written;  // cache files written this session
Status g_status;
bool g_worker = false;
// The choice the player model was loaded with, fixed at the first player part file the game
// opens: it caches those files for the whole session, so later reads (another outfit chosen in
// the hideout) must keep serving the same character, or the model would be half one, half the
// other.
std::optional<std::string> g_loaded;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(tolower(c)); });
    return text;
}
std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(toupper(c)); });
    return text;
}

std::filesystem::path cacheDirectory(const std::string& id) { return userDataDirectory() / "play_as" / id; }

bool writeFile(const std::filesystem::path& path, const uint8_t* data, size_t size) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto temporary = std::filesystem::path(path).concat(".part");
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(data), std::streamsize(size));
        if (!file) return false;
    }
    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// CHAR.bin: consecutive [XPR2 texture bundle][binary .X mesh] pairs, padded. An entry is
// recognized by its textures' names (EV00_00_00, ...).
struct Entry { size_t textures = 0, texturesEnd = 0, mesh = 0, meshEnd = 0; };
bool findEntry(const std::vector<uint8_t>& data, const std::string& id, Entry& entry) {
    const auto find = [&](const char* what, size_t from) {
        const size_t n = std::strlen(what);
        auto it = std::search(data.begin() + std::ptrdiff_t(std::min(from, data.size())), data.end(), what, what + n);
        return it == data.end() ? std::string::npos : size_t(it - data.begin());
    };
    for (size_t o = find("XPR2", 0); o != std::string::npos && o + 16 <= data.size();) {
        const uint32_t headerSize = be32(&data[o + 4]), dataSize = be32(&data[o + 8]), count = be32(&data[o + 12]);
        const size_t end = o + 12 + size_t(headerSize) + dataSize;
        if (end > data.size() || headerSize < 16 * size_t(count)) return false;
        const size_t mesh = find("xof 0303bin", end);
        if (mesh == std::string::npos) return false;
        const size_t next = find("XPR2", mesh);
        bool match = false;
        for (uint32_t i = 0; i < count && !match; ++i) {
            const size_t e = o + 16 + 16 * size_t(i);
            const size_t name = o + 12 + be32(&data[e + 12]);
            if (name + id.size() <= end && std::memcmp(&data[name], id.data(), id.size()) == 0 && data[name + id.size()] == '_')
                match = true;
        }
        if (match) {
            entry = {o, end, mesh, next == std::string::npos ? data.size() : next};
            return true;
        }
        o = next;
    }
    return false;
}

// Builds g_split and the cached texture bundle for `id` (called with g_mutex held).
bool build(const std::string& id) {
    if (g_builtId == id) return g_built;
    g_builtId = id;
    g_built = false;
    g_error.clear();
    g_written.clear();
    const auto started = std::chrono::steady_clock::now();
    const auto game = mods::gameAccess();
    std::vector<uint8_t> characters, body;
    if (!game.read || !game.read(kCharacters, characters) || !game.read(kBodyTemplate, body) ||
        !game.read(kEmptyTemplate, g_emptyTemplate)) {
        g_error = "the game's model files could not be read";
    } else if (Entry entry; !findEntry(characters, id, entry)) {
        g_error = "CHAR.bin has no " + id;
    } else {
        std::vector<uint8_t> mesh(characters.begin() + std::ptrdiff_t(entry.mesh), characters.begin() + std::ptrdiff_t(entry.meshEnd));
        std::string why;
        if (!xmesh::split(mesh, body, g_split, &why)) {
            g_error = id + ": " + why;
        } else {
            const auto directory = cacheDirectory(id);
            const auto stamp = directory / "version.txt";
            std::ifstream in(stamp);
            std::string version;
            std::getline(in, version);
            in.close();
            if (version != kCacheVersion) {
                std::error_code ec;
                std::filesystem::remove_all(directory, ec);
                const std::string text = std::string(kCacheVersion) + "\n";
                if (!writeFile(directory / "textures.xpr", &characters[entry.textures], entry.texturesEnd - entry.textures) ||
                    !writeFile(stamp, reinterpret_cast<const uint8_t*>(text.data()), text.size()))
                    g_error = "cannot write " + utf8(directory);
            }
            if (g_error.empty()) g_built = true;
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (g_built) {
        std::string pieces;
        for (int r = 0; r < xmesh::kRegionCount; ++r)
            pieces += std::string(r ? ", " : "") + xmesh::regionName(xmesh::Region(r)) + " " +
                      std::to_string(g_split.info[r].vertices) + "v/" + std::to_string(g_split.info[r].bones) + "b";
        logf("[playas] %s (%s) ready in %.2f s: %s", id.c_str(), labelOf(id).c_str(), seconds, pieces.c_str());
    } else {
        logf("[playas] %s: %s", id.c_str(), g_error.c_str());
    }
    return g_built;
}

std::string chosen() {
    const std::string id = upper(host::settings().playAs);
    for (const auto& c : characters())
        if (c.id == id) return id;
    return {};
}

}  // namespace

const std::vector<Character>& characters() {
    static const std::vector<Character> list = [] {
        // Only characters built on exactly the player's skeleton: the same MD_* bones and parents,
        // and the same bind pose (SkinWeights offset matrices). Measured 2026-12-06 over CHAR.bin:
        // TA01 and TA09 have other bind poses (up to 1.2 and 3.4 units), EN15 another bone set, and
        // the animals (AN*) another skeleton altogether, so they are left out.
        static const std::set<std::string> kOtherSkeleton{"TA01", "TA09", "EN15"};
        std::vector<Character> out{{"EV00", "Rikimaru"}, {"EV02", "Rikimaru (cutscene look)"}, {"EV01", "Story character"}};
        const auto add = [&](const char* prefix, int last, const char* label) {
            char id[8];
            int shown = 0;
            for (int i = 0; i <= last; ++i) {
                snprintf(id, sizeof(id), "%s%02d", prefix, i);
                if (!kOtherSkeleton.count(id)) out.push_back({id, std::string(label) + " " + std::to_string(++shown)});
            }
        };
        add("TA", 12, "Mission target");
        add("EN", 16, "Enemy");
        add("NC", 5, "Villager");
        return out;
    }();
    return list;
}

std::string labelOf(const std::string& id) {
    for (const auto& c : characters())
        if (c.id == id) return c.label;
    return id;
}

std::optional<std::filesystem::path> redirect(const std::string& discPath) {
    if (discPath.compare(0, std::strlen(kPlayerFolder), kPlayerFolder) != 0) return std::nullopt;
    std::string id;
    {
        std::lock_guard lock(g_mutex);
        if (!g_loaded) {
            g_loaded = chosen();
            logf("[playas] player model loads as %s", g_loaded->empty() ? "your ninja" : labelOf(*g_loaded).c_str());
        }
        id = *g_loaded;
    }
    if (id.empty()) return std::nullopt;
    const std::string file = discPath.substr(std::strlen(kPlayerFolder));
    const size_t dot = file.rfind('.');
    if (dot == std::string::npos || file.size() < 4 || file[2] != '_') return std::nullopt;
    const std::string prefix = file.substr(0, 2), extension = file.substr(dot + 1), name = upper(file.substr(0, dot));
    int region = -1;
    bool empty = false;
    if (extension == "x") {
        if (prefix == "fc") region = xmesh::kHead;
        else if (prefix == "am") region = xmesh::kArms;
        else if (prefix == "bu") region = xmesh::kTorso;
        else if (prefix == "bs") region = xmesh::kHips;
        else if (prefix == "lg") region = xmesh::kLegs;
        else if (prefix == "he" || prefix == "hd") empty = true;
        else return std::nullopt;
    } else if (extension != "xpr" || prefix != "fc") {
        return std::nullopt;  // the other parts keep their own (small) texture bundles
    }
    std::lock_guard lock(g_mutex);
    if (!build(id)) return std::nullopt;
    const auto directory = cacheDirectory(id);
    if (extension == "xpr") return directory / "textures.xpr";
    const auto path = directory / (lower(name) + ".x");
    if (!g_written.count(path.filename().string())) {
        std::vector<uint8_t> data;
        if (empty) {
            std::string why;
            auto part = xmesh::emptyPart(g_emptyTemplate, name, &why);
            if (!part) {
                logf("[playas] %s: %s", name.c_str(), why.c_str());
                return std::nullopt;
            }
            data = std::move(*part);
        } else {
            data = xmesh::pieceFor(g_split.pieces[region], name);
        }
        if (!writeFile(path, data.data(), data.size())) return std::nullopt;
        g_written.insert(path.filename().string());
    }
    TZ_TRACE("playas", "[playas] %s -> %s", discPath.c_str(), utf8(path).c_str());
    return path;
}

void prepare() {
    const std::string id = chosen();
    std::lock_guard lock(g_mutex);
    if (id.empty()) {
        g_status = {};
        return;
    }
    if (g_worker) return;
    g_worker = true;
    g_status = {true, "Preparing " + labelOf(id) + "...", false};
    std::thread([id] {
        std::lock_guard lock(g_mutex);
        const bool ok = build(id);
        g_status = {false, ok ? labelOf(id) + " is ready." : "Could not prepare " + labelOf(id) + ": " + g_error, !ok};
        g_worker = false;
    }).detach();
}

bool restartNeeded() {
    const std::string id = chosen();
    std::lock_guard lock(g_mutex);
    return g_loaded && *g_loaded != id;
}

Status status() {
    std::lock_guard lock(g_mutex);
    return g_status;
}

}  // namespace tz::playas
