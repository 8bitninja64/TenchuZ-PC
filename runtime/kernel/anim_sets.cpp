// Extra motion clips for a motion set (anim_sets.h).
#include "kernel/anim_sets.h"

#include <cstring>

#ifndef TZ_ANIM_CORE_ONLY
#include "host/settings.h"
#include "kernel/kernel.h"
#include "kernel/mod_manager.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#endif

namespace tz::animsets {
namespace {
uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
void put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}
constexpr uint32_t kEnd = 0xFFFFFFFFu;
}  // namespace

std::optional<MotionFileInfo> inspect(const std::vector<uint8_t>& data, std::string* error) {
    auto fail = [&](const std::string& why) -> std::optional<MotionFileInfo> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (data.size() < 8 || std::memcmp(data.data(), "mOT\0", 4) != 0) return fail("not a motion file (no 'mOT' header)");
    MotionFileInfo info;
    info.motions = be16(&data[4]);
    info.bones = be16(&data[6]);
    if (info.bones == 0 || info.bones > 256) return fail("implausible bone count " + std::to_string(info.bones));
    size_t off = 8;
    for (uint32_t m = 0; m < info.motions; ++m) {
        info.offsets.push_back(off);
        if (data.size() - off < 8) return fail("truncated at motion " + std::to_string(m));
        off += 8;
        for (uint32_t b = 0; b < info.bones; ++b) {
            if (data.size() - off < 4) return fail("truncated at motion " + std::to_string(m) + " bone " + std::to_string(b));
            const size_t keys = size_t(be16(&data[off])) * 20 + size_t(be16(&data[off + 2])) * 16;
            off += 4;
            if (data.size() - off < keys) return fail("truncated keys at motion " + std::to_string(m));
            off += keys;
        }
    }
    if (off != data.size()) return fail(std::to_string(data.size() - off) + " trailing bytes");
    info.offsets.push_back(off);
    return info;
}

bool mergeMotions(const std::vector<uint8_t>& base, const std::vector<uint8_t>& extension, std::vector<uint8_t>* out,
                  std::string* error) {
    std::string why;
    const auto a = inspect(base, &why);
    if (!a) {
        if (error) *error = "base: " + why;
        return false;
    }
    const auto b = inspect(extension, &why);
    if (!b) {
        if (error) *error = "extension: " + why;
        return false;
    }
    if (a->bones != b->bones) {
        if (error) *error = "extension has " + std::to_string(b->bones) + " bones, the set " + std::to_string(a->bones);
        return false;
    }
    if (size_t(a->motions) + b->motions > 0xFFFF) {
        if (error) *error = "too many motions";
        return false;
    }
    out->clear();
    out->reserve(base.size() + extension.size() - 8);
    out->insert(out->end(), base.begin(), base.begin() + 8);
    put16(out->data() + 4, uint16_t(a->motions + b->motions));
    // Extension motions in reverse file order: the last one first, so motion j lands on runtime id
    // a->motions + j (ids count down from the end of the file).
    for (size_t j = b->motions; j-- > 0;)
        out->insert(out->end(), extension.begin() + b->offsets[j], extension.begin() + b->offsets[j + 1]);
    out->insert(out->end(), base.begin() + 8, base.end());
    return true;
}

std::optional<size_t> eventEntries(const std::vector<uint8_t>& squ, std::string* error) {
    for (size_t i = 0; i + 4 <= squ.size(); i += 4) {
        const uint32_t v = be32(&squ[i]);
        if (v == kEnd) return i / 4;
        if (v >= squ.size()) {
            if (error) *error = "entry " + std::to_string(i / 4) + " points past the end";
            return std::nullopt;
        }
    }
    if (error) *error = "no end marker";
    return std::nullopt;
}

bool mergeEvents(const std::vector<uint8_t>& base, size_t baseMotions, const std::vector<uint8_t>& extension,
                 size_t extensionMotions, std::vector<uint8_t>* out, std::string* error) {
    std::string why;
    const auto n = eventEntries(base, &why);
    if (!n || *n != baseMotions) {
        if (error) *error = n ? "base table has " + std::to_string(*n) + " entries for " + std::to_string(baseMotions) + " motions"
                              : "base: " + why;
        return false;
    }
    size_t m = 0;
    if (!extension.empty()) {
        const auto e = eventEntries(extension, &why);
        if (!e || *e != extensionMotions) {
            if (error) *error = e ? "extension table has " + std::to_string(*e) + " entries for " +
                                        std::to_string(extensionMotions) + " motions"
                                  : "extension: " + why;
            return false;
        }
        m = *e;
    }
    // New layout: (baseMotions + extensionMotions) offsets + end marker, base data, extension data.
    const size_t tableBytes = (baseMotions + extensionMotions + 1) * 4;
    const size_t baseData = (baseMotions + 1) * 4, extData = (m + 1) * 4;
    out->assign(tableBytes, 0);
    const size_t baseShift = tableBytes - baseData;
    for (size_t i = 0; i < baseMotions; ++i) {
        const uint32_t o = be32(&base[i * 4]);
        put32(out->data() + i * 4, o ? uint32_t(o + baseShift) : 0);
    }
    out->insert(out->end(), base.begin() + baseData, base.end());
    const size_t extStart = out->size();
    for (size_t j = 0; j < extensionMotions; ++j) {
        const uint32_t o = j < m ? be32(&extension[j * 4]) : 0;
        put32(out->data() + (baseMotions + j) * 4, o ? uint32_t(o - extData + extStart) : 0);
    }
    put32(out->data() + (baseMotions + extensionMotions) * 4, kEnd);
    if (m) out->insert(out->end(), extension.begin() + extData, extension.end());
    return true;
}

#ifndef TZ_ANIM_CORE_ONLY
namespace {
std::mutex g_mutex;
std::string g_status = "no extension";
struct Built {
    bool tried = false;
    bool ok = false;
    std::filesystem::path motions, events;
};
std::map<std::string, Built> g_built;  // by set name ("player")

bool readFile(const std::filesystem::path& path, std::vector<uint8_t>* data) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    data->assign(std::istreambuf_iterator<char>(file), {});
    return true;
}
bool writeFile(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    return bool(file);
}

// Developer switch until packs exist: TENCHU_ANIM_EXTRA=<set>:<extension.m> (its events, if any, in
// <extension>.squ beside it). Only the PLAYER set is handled for now.
std::optional<std::filesystem::path> extensionFor(const std::string& set) {
    const char* env = std::getenv("TENCHU_ANIM_EXTRA");
    if (!env || !*env) return std::nullopt;
    const std::string text = env;
    const size_t colon = text.find(':');
    if (colon == std::string::npos || text.substr(0, colon) != set) return std::nullopt;
    return std::filesystem::u8path(text.substr(colon + 1));
}

bool readBase(const std::string& discPath, const std::filesystem::path* modded, std::vector<uint8_t>* data) {
    if (modded) return readFile(*modded, data);
    return mods::gameAccess().read(discPath, *data);
}

const Built& build(const std::string& set, const std::string& folder, const std::filesystem::path* modM,
                   const std::filesystem::path* modSqu) {
    Built& b = g_built[set];
    if (b.tried) return b;
    b.tried = true;
    const auto extension = extensionFor(set);
    if (!extension) return b;
    auto fail = [&](const std::string& why) -> const Built& {
        g_status = set + " extension refused: " + why + " (original motions kept)";
        logf("[anim] %s", g_status.c_str());
        return b;
    };
    std::vector<uint8_t> baseM, baseSqu, extM, extSqu, outM, outSqu;
    if (!readBase(folder + set + ".m", modM, &baseM)) return fail("cannot read " + set + ".m");
    if (!readBase(folder + set + ".squ", modSqu, &baseSqu)) return fail("cannot read " + set + ".squ");
    if (!readFile(*extension, &extM)) return fail("cannot read " + utf8(*extension));
    auto squPath = *extension;
    squPath.replace_extension(".squ");
    if (std::filesystem::exists(squPath) && !readFile(squPath, &extSqu)) return fail("cannot read " + utf8(squPath));
    std::string why;
    const auto baseInfo = inspect(baseM, &why);
    if (!baseInfo) return fail(set + ".m: " + why);
    const auto extInfo = inspect(extM, &why);
    if (!extInfo) return fail(utf8(extension->filename()) + ": " + why);
    if (!mergeMotions(baseM, extM, &outM, &why)) return fail(why);
    if (!mergeEvents(baseSqu, baseInfo->motions, extSqu, extInfo->motions, &outSqu, &why)) return fail(why);
    const auto dir = userDataDirectory() / "anim_sets";
    b.motions = dir / (set + ".m");
    b.events = dir / (set + ".squ");
    if (!writeFile(b.motions, outM) || !writeFile(b.events, outSqu)) return fail("cannot write " + utf8(dir));
    b.ok = true;
    g_status = set + ": " + std::to_string(extInfo->motions) + " extra clips as runtime ids " +
               std::to_string(baseInfo->motions) + "-" + std::to_string(baseInfo->motions + extInfo->motions - 1) +
               (modM ? " (on a file mod's motions)" : "");
    logf("[anim] %s", g_status.c_str());
    return b;
}
}  // namespace

std::optional<std::filesystem::path> redirect(const std::string& discPath) {
    static const std::string folder = "data/motion/";
    if (discPath.compare(0, folder.size(), folder) != 0) return std::nullopt;
    const std::string file = discPath.substr(folder.size());
    const size_t dot = file.rfind('.');
    if (dot == std::string::npos) return std::nullopt;
    const std::string set = file.substr(0, dot), ext = file.substr(dot + 1);
    if (set != "player" || (ext != "m" && ext != "squ")) return std::nullopt;
    if (!extensionFor(set)) return std::nullopt;
    std::lock_guard lock(g_mutex);
    // Both files must come from the same source: a file mod's pair if it replaces either.
    const auto& active = mods::activeFiles();
    const auto mIt = active.find(folder + set + ".m"), sIt = active.find(folder + set + ".squ");
    const std::filesystem::path* modM = mIt != active.end() ? &mIt->second : nullptr;
    const std::filesystem::path* modS = sIt != active.end() ? &sIt->second : nullptr;
    const Built& b = build(set, folder, modM, modS);
    if (!b.ok) return std::nullopt;
    return ext == "m" ? b.motions : b.events;
}

std::string statusText() {
    std::lock_guard lock(g_mutex);
    return g_status;
}
#endif

}  // namespace tz::animsets
