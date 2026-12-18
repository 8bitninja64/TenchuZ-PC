// Animation packs (anim_packs.h, docs/ANIMATION_PACKS.md).
#include "kernel/anim_packs.h"

#include "kernel/anim_sets.h"
#include "kernel/json_lite.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <regex>
#include <set>

namespace tz::animpacks {

const std::vector<Context>& contexts() {
    // Spec section 4. Clip ids: the original runtime clips of player.m (ANIMATION_MODDING.md tables).
    static const std::vector<Context> table = {
        {"crouch-front", 324, 325, 149, 150, true},
        {"crouch-rear", 326, 327, 145, 146, true},
        {"crouch-side-right", 328, 329, 153, 154, true},
        {"crouch-side-left", 330, 331, 155, 156, true},
        {"height", 332, 333, 147, 148, true},
        {"drop", 334, 335, 151, 152, true},
        {"crouch-rb", 336, 337, 157, 158, true},
        {"door", 340, 339, 159, 161, true},
        {"wall-a", 342, 343, 133, 134, true},
        {"wall-b", 344, 345, 135, 136, true},
        {"ledge-hang", 346, 347, 131, 132, true},
        {"chain-1", 348, 349, -1, -1, true},
        {"chain-2", 350, 351, -1, -1, true},
        {"chain-3", 352, 353, -1, -1, true},
        {"chain-4", 354, 355, -1, -1, false},
        {"ceiling-hang", 388, 389, 162, 164, true},
        {"standing-grab", 360, 361, 328, 329, true},
        {"standing-grab-front", 358, 359, 330, 331, true},
        {"standing-hold", 356, 357, 403, 404, true},
        {"standing-hold-moving", 362, 363, 379, 380, true},
        {"standing-finisher", 384, 385, 362, 363, true},
        {"standing-release", 364, 365, 304, 305, true},
        {"standing-b", 386, 387, 281, 282, true},
        {"standing-a", 374, 375, 302, 303, true},
        {"standing-rb", 376, 377, 300, 301, true},
        {"standing-rb-hold", 378, 379, 401, 402, true},
        {"standing-rb-finisher", 380, 381, 360, 361, true},
        {"standing-366", 366, 367, 306, 307, false},
        {"standing-368", 368, 369, 405, 406, false},
        {"standing-370", 370, 371, 283, 284, false},
        {"standing-372", 372, 373, 364, 365, false},
        {"standing-382", 382, 383, 279, 280, false},
    };
    return table;
}

const Context* findContext(const std::string& name) {
    for (const Context& c : contexts())
        if (name == c.name) return &c;
    return nullptr;
}

const Context* contextOfLogical(uint16_t logical) {
    for (const Context& c : contexts())
        if (c.attacker == logical || c.victim == logical) return &c;
    return nullptr;
}

Mode parseMode(const std::string& text) {
    if (text == "original") return Mode::Original;
    if (text == "custom") return Mode::Custom;
    return Mode::Mixed;
}

const char* modeName(Mode mode) {
    switch (mode) {
        case Mode::Original: return "original";
        case Mode::Custom: return "custom";
        default: return "mixed";
    }
}

bool hasErrors(const std::vector<Issue>& issues) {
    return std::any_of(issues.begin(), issues.end(), [](const Issue& i) { return i.error; });
}

std::string describe(const std::vector<Issue>& issues, bool errorsOnly) {
    std::string text;
    for (const Issue& i : issues) {
        if (errorsOnly && !i.error) continue;
        if (!text.empty()) text += "; ";
        text += (i.where.empty() ? "" : i.where + ": ") + i.message;
    }
    return text;
}

namespace {
using json::Value;

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
float bef(const uint8_t* p) {
    const uint32_t v = be32(p);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}
void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}
void set32(std::vector<uint8_t>& out, size_t at, uint32_t v) {
    for (int k = 0; k < 4; ++k) out[at + k] = uint8_t(v >> (24 - 8 * k));
}

struct Checker {
    std::vector<Issue>* issues;
    void error(const std::string& where, const std::string& message) { issues->push_back({true, where, message}); }
    void warn(const std::string& where, const std::string& message) { issues->push_back({false, where, message}); }

    // Unknown keys: an error unless allowed or (when vendor keys are allowed) starting with "x-".
    void keys(const Value& object, const std::string& where, std::initializer_list<const char*> allowed, bool vendor) {
        for (const auto& [key, unused] : object.object) {
            if (vendor && key.rfind("x-", 0) == 0) continue;
            if (std::none_of(allowed.begin(), allowed.end(), [&](const char* a) { return key == a; }))
                error(where.empty() ? key : where + "." + key, "unknown field");
        }
    }
    const Value* field(const Value& object, const std::string& where, const char* key, Value::Type type, bool required) {
        const Value* v = object.find(key);
        const std::string path = where.empty() ? key : where + "." + key;
        if (!v) {
            if (required) error(path, "missing");
            return nullptr;
        }
        if (v->type != type) {
            error(path, std::string("must be a ") + json::typeName(type) + ", not " + json::typeName(v->type));
            return nullptr;
        }
        return v;
    }
    bool string(const Value& object, const std::string& where, const char* key, bool required, size_t minLen,
                size_t maxLen, std::string* out, const std::regex* pattern = nullptr) {
        const Value* v = field(object, where, key, Value::Type::String, required);
        if (!v) return false;
        const std::string path = where.empty() ? key : where + "." + key;
        if (v->string.size() < minLen || v->string.size() > maxLen) {
            error(path, "length must be " + std::to_string(minLen) + "-" + std::to_string(maxLen));
            return false;
        }
        if (pattern && !std::regex_match(v->string, *pattern)) {
            error(path, "\"" + v->string + "\" has characters or a form that is not allowed");
            return false;
        }
        if (out) *out = v->string;
        return true;
    }
    bool integer(const Value& object, const std::string& where, const char* key, bool required, long long lo,
                 long long hi, long long* out) {
        const Value* v = field(object, where, key, Value::Type::Number, required);
        if (!v) return false;
        const std::string path = where.empty() ? key : where + "." + key;
        if (!v->integer || v->number != std::floor(v->number)) {
            error(path, "must be a whole number");
            return false;
        }
        if (v->number < double(lo) || v->number > double(hi)) {
            error(path, "must be " + std::to_string(lo) + "-" + std::to_string(hi));
            return false;
        }
        if (out) *out = (long long)v->number;
        return true;
    }
    bool number(const Value& object, const std::string& where, const char* key, double lo, double hi) {
        const Value* v = field(object, where, key, Value::Type::Number, false);
        if (!v) return false;
        if (v->number < lo || v->number > hi) {
            char range[64];
            std::snprintf(range, sizeof range, "must be %g-%g", lo, hi);
            error(where + "." + key, range);
            return false;
        }
        return true;
    }
    void oneOf(const Value& object, const std::string& where, const char* key, bool required,
               std::initializer_list<const char*> values, std::string* out = nullptr) {
        const Value* v = field(object, where, key, Value::Type::String, required);
        if (!v) return;
        if (std::none_of(values.begin(), values.end(), [&](const char* a) { return v->string == a; })) {
            std::string list;
            for (const char* a : values) list += std::string(list.empty() ? "" : ", ") + a;
            error(where.empty() ? key : where + "." + key, "\"" + v->string + "\" is not one of " + list);
            return;
        }
        if (out) *out = v->string;
    }
};

const std::regex& packIdPattern() {
    static const std::regex r("[a-z0-9][a-z0-9._-]{2,63}");
    return r;
}
const std::regex& localIdPattern() {
    static const std::regex r("[A-Za-z0-9_.-]{1,64}");
    return r;
}
const std::regex& semverPattern() {
    static const std::regex r("[0-9]+\\.[0-9]+\\.[0-9]+");
    return r;
}

// "a.b.c" compare; -1/0/1. Non-numbers compare as 0.
int compareVersions(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& s) {
        std::vector<long> v;
        size_t i = 0;
        while (i <= s.size()) {
            const size_t dot = s.find('.', i);
            v.push_back(std::strtol(s.substr(i, dot == std::string::npos ? std::string::npos : dot - i).c_str(), nullptr, 10));
            if (dot == std::string::npos) break;
            i = dot + 1;
        }
        while (v.size() < 3) v.push_back(0);
        return v;
    };
    const auto x = parts(a), y = parts(b);
    for (size_t k = 0; k < 3; ++k)
        if (x[k] != y[k]) return x[k] < y[k] ? -1 : 1;
    return 0;
}

// Relative '/' path inside the pack, not naming a game motion set file.
std::string pathProblem(const std::string& path) {
    if (path.empty() || path.size() > 200) return "length must be 1-200";
    if (path.find('\\') != std::string::npos) return "use '/' between folders";
    if (path.find(':') != std::string::npos || path[0] == '/') return "must be a path inside the pack";
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == "..") return "must be a path inside the pack (no empty, '.' or '..' parts)";
        if (slash == std::string::npos) {
            // The zip installer takes game file names for file mods.
            static const std::set<std::string> sets = {"PLAYER", "COMMON", "RK", "NK", "KN", "AC", "AD", "AH", "AN", "AB", "GC"};
            const size_t dot = part.rfind('.');
            if (dot != std::string::npos) {
                std::string stem = part.substr(0, dot), ext = part.substr(dot + 1);
                std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return char(toupper(c)); });
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(tolower(c)); });
                if ((ext == "m" || ext == "squ") && sets.count(stem)) return "\"" + part + "\" is a game file name; rename it";
            }
            break;
        }
        start = slash + 1;
    }
    return "";
}

void checkEvent(Checker& c, const Value& e, const std::string& where, uint32_t frames, Event* out) {
    if (!e.isObject()) {
        c.error(where, "must be an object");
        return;
    }
    long long frame = 0;
    if (c.integer(e, where, "frame", true, 0, frames ? frames - 1 : 0, &frame)) out->frame = int(frame);
    c.oneOf(e, where, "target", false, {"attacker", "victim"}, &out->target);
    c.string(e, where, "id", false, 1, 64, nullptr, &localIdPattern());
    const Value* type = c.field(e, where, "type", Value::Type::String, true);
    if (!type) return;
    out->type = type->string;
    const std::string& t = type->string;
    auto bone = [&] { c.integer(e, where, "bone", false, 0, kBones - 1, nullptr); };
    if (t == "sound") {
        c.keys(e, where, {"frame", "type", "target", "id", "cue", "volume"}, false);
        static const std::regex cue("game:[0-9]{1,5}");
        if (const Value* v = e.find("cue"); v && v->isString() && v->string.rfind("sounds/", 0) == 0)
            c.error(where + ".cue", "pack sound files are reserved for a later format version; use game:<id>");
        else
            c.string(e, where, "cue", true, 1, 200, nullptr, &cue);
        if (const Value* v = e.find("cue"); v && v->isString() && std::regex_match(v->string, cue))
            out->cue = std::stoi(v->string.substr(5));
        c.number(e, where, "volume", 0, 1);
    } else if (t == "blood") {
        c.keys(e, where, {"frame", "type", "target", "id", "bone", "amount", "direction", "style"}, false);
        bone();
        c.number(e, where, "amount", 0, 1);
        if (const Value* d = e.find("direction")) {
            if (!d->isArray() || d->array.size() != 3 ||
                std::any_of(d->array.begin(), d->array.end(), [](const Value& v) { return !v.isNumber(); }))
                c.error(where + ".direction", "must be [x, y, z]");
        }
        c.oneOf(e, where, "style", false, {"spray", "drip", "pool"}, &out->style);
    } else if (t == "impact") {
        c.keys(e, where, {"frame", "type", "target", "id", "bone", "strength"}, false);
        bone();
        c.number(e, where, "strength", 0, 1);
    } else if (t == "camera") {
        c.keys(e, where, {"frame", "type", "target", "id", "shot", "duration", "blend"}, false);
        c.oneOf(e, where, "shot", false, {"default", "close", "orbit", "attacker-eyes", "victim-eyes"});
        c.integer(e, where, "duration", false, 1, 600, nullptr);
        c.integer(e, where, "blend", false, 0, 600, nullptr);
    } else if (t == "dismember") {
        c.keys(e, where, {"frame", "type", "target", "id", "part", "bone"}, false);
        c.oneOf(e, where, "part", true, {"head", "arm-left", "arm-right", "leg-left", "leg-right"});
        bone();
    } else {
        static const std::regex vendor("x-[a-z0-9]+-[a-z0-9-]+");
        if (!std::regex_match(t, vendor))
            c.error(where + ".type", "\"" + t + "\" is not an event type (sound, blood, impact, camera, dismember, x-<vendor>-<name>)");
    }
}
}  // namespace

bool parseManifest(const std::string& text, Manifest* out, std::vector<Issue>* issues, const std::string& runtimeVersion) {
    std::vector<Issue> local;
    if (!issues) issues = &local;
    const size_t before = issues->size();
    Checker c{issues};
    Value root;
    std::string why;
    if (!json::parse(text, &root, &why)) {
        c.error("tzanim.json", why);
        return false;
    }
    if (!root.isObject()) {
        c.error("tzanim.json", "must be a JSON object");
        return false;
    }
    Manifest m;
    // Version first: a newer format is refused before anything else is judged.
    if (const Value* f = root.find("format"); !f || !f->isString() || f->string != "tzanim") {
        c.error("format", "must be \"tzanim\"");
        return false;
    }
    long long version = 0;
    if (const Value* v = root.find("formatVersion"); v && v->isNumber() && v->integer && v->number > kFormatVersion) {
        c.error("formatVersion", "format version " + std::to_string((long long)v->number) +
                                     " needs a newer Tenchu Z PC (this one reads version " + std::to_string(kFormatVersion) + ")");
        return false;
    }
    c.integer(root, "", "formatVersion", true, kFormatVersion, kFormatVersion, &version);
    c.keys(root, "", {"$schema", "format", "formatVersion", "id", "name", "version", "authors", "license", "description",
                      "homepage", "minRuntime", "createdWith", "game", "skeleton", "frameRate", "clips", "variants"},
           true);
    c.string(root, "", "$schema", false, 0, 300, nullptr);
    c.string(root, "", "id", true, 3, 64, &m.id, &packIdPattern());
    c.string(root, "", "name", true, 1, 80, &m.name);
    c.string(root, "", "version", true, 5, 40, &m.version, &semverPattern());
    c.string(root, "", "license", true, 1, 200, &m.license);
    c.string(root, "", "description", false, 0, 1000, &m.description);
    c.string(root, "", "homepage", false, 0, 300, nullptr);
    if (c.string(root, "", "minRuntime", false, 5, 40, &m.minRuntime, &semverPattern()) && !runtimeVersion.empty() &&
        std::regex_match(runtimeVersion, semverPattern()) && compareVersions(runtimeVersion, m.minRuntime) < 0)
        c.error("minRuntime", "needs Tenchu Z PC " + m.minRuntime + " or newer (this is " + runtimeVersion + ")");
    if (const Value* a = c.field(root, "", "authors", Value::Type::Array, true)) {
        if (a->array.empty()) c.error("authors", "must name at least one author");
        for (size_t i = 0; i < a->array.size(); ++i) {
            const std::string where = "authors[" + std::to_string(i) + "]";
            const Value& author = a->array[i];
            if (!author.isObject()) {
                c.error(where, "must be an object with a name");
                continue;
            }
            c.keys(author, where, {"name", "role", "url"}, false);
            std::string name;
            if (c.string(author, where, "name", true, 1, 80, &name)) m.authors.push_back(name);
            c.string(author, where, "role", false, 0, 80, nullptr);
            c.string(author, where, "url", false, 0, 300, nullptr);
        }
    }
    if (const Value* w = c.field(root, "", "createdWith", Value::Type::Object, false)) {
        c.keys(*w, "createdWith", {"tool", "version"}, false);
        c.string(*w, "createdWith", "tool", true, 1, 80, nullptr);
        c.string(*w, "createdWith", "version", false, 0, 40, nullptr);
    }
    if (const Value* g = c.field(root, "", "game", Value::Type::Object, true)) {
        c.keys(*g, "game", {"titleId", "motionSet", "baseMotions"}, false);
        c.oneOf(*g, "game", "titleId", true, {kTitleId});
        c.oneOf(*g, "game", "motionSet", true, {"player"});
        c.integer(*g, "game", "baseMotions", true, kBaseMotions, kBaseMotions, nullptr);
    }
    if (const Value* s = c.field(root, "", "skeleton", Value::Type::Object, true)) {
        c.keys(*s, "skeleton", {"id", "bones"}, false);
        c.oneOf(*s, "skeleton", "id", true, {"tenchuz.human28"});
        c.integer(*s, "skeleton", "bones", true, kBones, kBones, nullptr);
    }
    c.integer(root, "", "frameRate", true, 30, 30, nullptr);

    std::map<std::string, size_t> clipIndex;
    if (const Value* clips = c.field(root, "", "clips", Value::Type::Array, true)) {
        if (clips->array.empty() || clips->array.size() > 256) c.error("clips", "must hold 1-256 clips");
        for (size_t i = 0; i < clips->array.size() && i < 256; ++i) {
            const std::string where = "clips[" + std::to_string(i) + "]";
            const Value& v = clips->array[i];
            ClipSpec clip;
            if (!v.isObject()) {
                c.error(where, "must be an object");
                m.clips.push_back(clip);
                continue;
            }
            c.keys(v, where, {"id", "file", "motion", "frames", "role", "rootMotion", "nativeEvents", "events"}, true);
            if (c.string(v, where, "id", true, 1, 64, &clip.id, &localIdPattern())) {
                if (clip.id == "original") c.error(where + ".id", "\"original\" is reserved");
                else if (!clipIndex.emplace(clip.id, i).second) c.error(where + ".id", "\"" + clip.id + "\" is used by another clip");
            }
            if (c.string(v, where, "file", true, 1, 200, &clip.file)) {
                const std::string problem = pathProblem(clip.file);
                if (!problem.empty()) c.error(where + ".file", problem);
            }
            long long n = 0;
            if (c.integer(v, where, "motion", true, 0, 65535, &n)) clip.motion = uint32_t(n);
            if (c.integer(v, where, "frames", true, 1, 3600, &n)) clip.frames = uint32_t(n);
            std::string role;
            c.oneOf(v, where, "role", true, {"attacker", "victim"}, &role);
            clip.attacker = role != "victim";
            c.oneOf(v, where, "rootMotion", true, {"none", "in-place", "translates"}, &clip.rootMotion);
            if (const Value* ne = c.field(v, where, "nativeEvents", Value::Type::Object, false)) {
                c.keys(*ne, where + ".nativeEvents", {"copyFrom"}, false);
                if (c.integer(*ne, where + ".nativeEvents", "copyFrom", true, 0, kBaseMotions - 1, &n)) clip.copyEventsFrom = int(n);
            }
            if (const Value* ev = c.field(v, where, "events", Value::Type::Array, false)) {
                if (ev->array.size() > 1024) c.error(where + ".events", "at most 1024 events");
                for (size_t k = 0; k < ev->array.size() && k < 1024; ++k) {
                    Event e;
                    checkEvent(c, ev->array[k], where + ".events[" + std::to_string(k) + "]", clip.frames, &e);
                    if (e.target.empty()) e.target = role.empty() ? "attacker" : role;
                    clip.events.push_back(e);
                }
                std::stable_sort(clip.events.begin(), clip.events.end(), [](const Event& a, const Event& b) { return a.frame < b.frame; });
            }
            m.clips.push_back(clip);
        }
    }

    std::set<std::string> variantIds, usedClips;
    if (const Value* variants = c.field(root, "", "variants", Value::Type::Array, true)) {
        if (variants->array.empty() || variants->array.size() > 256) c.error("variants", "must hold 1-256 variants");
        for (size_t i = 0; i < variants->array.size() && i < 256; ++i) {
            const std::string where = "variants[" + std::to_string(i) + "]";
            const Value& v = variants->array[i];
            VariantSpec variant;
            if (!v.isObject()) {
                c.error(where, "must be an object");
                continue;
            }
            c.keys(v, where, {"id", "context", "attacker", "victim", "weight", "label"}, true);
            if (c.string(v, where, "id", true, 1, 64, &variant.id, &localIdPattern()) && !variantIds.insert(variant.id).second)
                c.error(where + ".id", "\"" + variant.id + "\" is used by another variant");
            const Context* context = nullptr;
            if (c.string(v, where, "context", true, 1, 64, &variant.context)) {
                context = findContext(variant.context);
                if (!context) c.error(where + ".context", "\"" + variant.context + "\" is not a kill context (spec section 4)");
            }
            long long weight = 1;
            if (c.integer(v, where, "weight", false, 1, 100, &weight)) variant.weight = int(weight);
            c.string(v, where, "label", false, 0, 80, &variant.label);
            const ClipSpec* sides[2] = {nullptr, nullptr};
            for (int side = 0; side < 2; ++side) {
                const char* key = side == 0 ? "attacker" : "victim";
                std::string& ref = side == 0 ? variant.attacker : variant.victim;
                if (!c.string(v, where, key, true, 1, 64, &ref, &localIdPattern())) continue;
                if (ref == "original") continue;
                const auto it = clipIndex.find(ref);
                if (it == clipIndex.end()) {
                    c.error(where + "." + key, "no clip \"" + ref + "\"");
                    continue;
                }
                const ClipSpec& clip = m.clips[it->second];
                if (clip.attacker != (side == 0))
                    c.error(where + "." + key, "clip \"" + ref + "\" has role " + (clip.attacker ? "attacker" : "victim"));
                sides[side] = &clip;
                usedClips.insert(ref);
            }
            if (variant.attacker == "original" && variant.victim == "original")
                c.error(where, "attacker and victim are both \"original\": the variant changes nothing");
            if (sides[0] && sides[1] && sides[0]->frames && sides[1]->frames) {
                const double a = sides[0]->frames, b = sides[1]->frames;
                if (std::max(a, b) > 1.5 * std::min(a, b))
                    c.warn(where, "attacker (" + std::to_string(sides[0]->frames) + " frames) and victim (" +
                                      std::to_string(sides[1]->frames) + ") lengths differ a lot; the kill ends with the attacker's clip");
            }
            if (context) {
                if (sides[0] && variant.context.rfind("chain-", 0) == 0 && sides[0]->copyEventsFrom < 0)
                    c.warn(where, "a chain attacker clip without nativeEvents opens no window for the next kill");
                for (int side = 0; side < 2; ++side) {
                    const int original = side == 0 ? context->attackerClip : context->victimClip;
                    if (sides[side] && sides[side]->copyEventsFrom >= 0 && original >= 0 && sides[side]->copyEventsFrom != original)
                        c.warn(where, std::string(side == 0 ? "attacker" : "victim") + " clip copies the events of motion " +
                                          std::to_string(sides[side]->copyEventsFrom) + ", not of this context's original clip " +
                                          std::to_string(original));
                }
            }
            m.variants.push_back(variant);
        }
    }
    size_t eventCount = 0;
    for (size_t i = 0; i < m.clips.size(); ++i) {
        for (const Event& e : m.clips[i].events) {
            const bool own = e.target.empty() || e.target == (m.clips[i].attacker ? "attacker" : "victim");
            const bool playable = e.type == "blood" || (e.type == "sound" && e.cue >= 0);
            if (!own || !playable) ++eventCount;
        }
        if (!m.clips[i].id.empty() && !usedClips.count(m.clips[i].id))
            c.warn("clips[" + std::to_string(i) + "]", "clip \"" + m.clips[i].id + "\" is not used by any variant");
    }
    if (eventCount)
        c.warn("clips", std::to_string(eventCount) + " events are validated but not played by this version (it plays blood and "
                        "sound events on the clip's own character)");
    const bool ok = !std::any_of(issues->begin() + std::ptrdiff_t(before), issues->end(), [](const Issue& i) { return i.error; });
    if (ok && out) *out = std::move(m);
    return ok;
}

bool checkMotion(const std::vector<uint8_t>& motion, uint32_t frames, uint16_t bones, std::string* why) {
    auto fail = [&](const std::string& text) {
        if (why) *why = text;
        return false;
    };
    if (motion.size() < 8) return fail("truncated");
    const float length = bef(&motion[0]);
    const uint32_t count = be32(&motion[4]);
    if (count != frames) return fail("the motion has " + std::to_string(count) + " frames, the manifest says " + std::to_string(frames));
    if (!std::isfinite(length) || std::fabs(length - float(frames) * kTicksPerFrame) > 0.001f)
        return fail("length " + std::to_string(length) + " ticks; must be frames x 160 = " + std::to_string(frames * 160));
    size_t off = 8;
    for (uint16_t b = 0; b < bones; ++b) {
        if (motion.size() - off < 4) return fail("truncated at bone " + std::to_string(b));
        const uint16_t rot = be16(&motion[off]), pos = be16(&motion[off + 2]);
        off += 4;
        for (int kind = 0; kind < 2; ++kind) {
            const uint16_t keys = kind == 0 ? rot : pos;
            const size_t size = kind == 0 ? 20 : 16;
            float last = -1;
            for (uint16_t k = 0; k < keys; ++k) {
                if (motion.size() - off < size) return fail("truncated keys at bone " + std::to_string(b));
                const float t = bef(&motion[off]);
                const std::string where = "bone " + std::to_string(b) + (kind == 0 ? " rotation" : " position") + " key " + std::to_string(k);
                if (!std::isfinite(t)) return fail(where + ": time is not a number");
                if (k == 0 && t != 0.0f) return fail(where + ": the first key must be at time 0");
                if (k > 0 && !(t > last)) return fail(where + ": times must increase");
                if (t > length + 0.001f) return fail(where + ": after the end of the clip");
                last = t;
                double norm = 0;
                for (size_t c = 1; c < size / 4; ++c) {
                    const float v = bef(&motion[off + 4 * c]);
                    if (!std::isfinite(v)) return fail(where + ": value is not a number");
                    if (kind == 1 && std::fabs(v) > 10000.0f) return fail(where + ": position beyond 10000 units");
                    norm += double(v) * v;
                }
                if (kind == 0 && (std::sqrt(norm) < 0.99 || std::sqrt(norm) > 1.01))
                    return fail(where + ": quaternion is not unit length (" + std::to_string(std::sqrt(norm)) + ")");
                off += size;
            }
        }
    }
    if (off != motion.size()) return fail(std::to_string(motion.size() - off) + " bytes after the last bone");
    return true;
}

namespace {
// The event block starting at `offset` in a .squ: up to the next block (or the end of the file).
// Record length by type (the walker's per-case step, sub_82367BE0; checked against every disc .squ).
constexpr uint8_t kRecordLength[36] = {12, 8, 8, 8, 8, 8, 40, 12, 8, 8, 8, 8, 8, 8, 40, 8, 8, 44,
                                       16, 12, 16, 12, 8, 16, 16, 8, 8, 12, 8, 8, 8, 8, 8, 8, 8, 8};
constexpr uint16_t kRecordSound = 4, kRecordEffect = 26;
constexpr uint16_t kEffectBloodSpray = 44, kEffectBloodDrip = 43;  // effect kinds of the kill clips' blood

std::vector<uint8_t> eventBlock(const std::vector<uint8_t>& squ, size_t entries, uint32_t offset) {
    if (!offset || offset >= squ.size()) return {};
    size_t end = squ.size();
    for (size_t i = 0; i < entries; ++i) {
        const uint32_t o = be32(&squ[i * 4]);
        if (o > offset && o < end) end = o;
    }
    return std::vector<uint8_t>(squ.begin() + offset, squ.begin() + std::ptrdiff_t(end));
}
}  // namespace

std::vector<uint8_t> mergeEvents(const std::vector<uint8_t>& block, const std::vector<Event>& events, bool attackerClip,
                                 size_t* played) {
    if (played) *played = 0;
    struct Record {
        int frame;
        std::vector<uint8_t> bytes;
    };
    std::vector<Record> records;
    std::vector<uint8_t> header(32, 0);
    std::fill(header.begin(), header.begin() + 8, uint8_t(0xFF));
    if (!block.empty()) {
        if (block.size() < 36) return {};
        header.assign(block.begin(), block.begin() + 32);
        size_t p = 32;
        for (;;) {
            if (p + 4 > block.size()) return {};
            const int16_t frame = int16_t(be16(&block[p]));
            const uint16_t type = be16(&block[p + 2]);
            if (frame == -1) break;
            if (type >= 36 || p + kRecordLength[type] > block.size()) return {};
            records.push_back({frame, std::vector<uint8_t>(block.begin() + std::ptrdiff_t(p),
                                                           block.begin() + std::ptrdiff_t(p + kRecordLength[type]))});
            p += kRecordLength[type];
        }
    }
    size_t added = 0;
    for (const Event& e : events) {
        const bool own = e.target.empty() || e.target == (attackerClip ? "attacker" : "victim");
        if (!own) continue;  // the other character's clip would have to carry it
        std::vector<uint8_t> r;
        put16(r, uint16_t(e.frame));
        if (e.type == "blood") {
            put16(r, kRecordEffect);
            put16(r, e.style.empty() || e.style == "spray" ? kEffectBloodSpray : kEffectBloodDrip);
            put16(r, 0);
        } else if (e.type == "sound" && e.cue >= 0) {
            put16(r, kRecordSound);
            put32(r, uint32_t(e.cue));
        } else {
            continue;
        }
        // After the records already at that frame, so a copied block keeps its order.
        auto at = std::upper_bound(records.begin(), records.end(), e.frame,
                                   [](int frame, const Record& rec) { return frame < rec.frame; });
        records.insert(at, {e.frame, std::move(r)});
        ++added;
    }
    if (played) *played = added;
    std::vector<uint8_t> out = header;
    for (const Record& rec : records) out.insert(out.end(), rec.bytes.begin(), rec.bytes.end());
    put32(out, 0xFFFFFFFFu);
    while (out.size() % 16) out.push_back(0);
    return out;
}

bool loadPack(const ReadFile& read, Pack* out, std::vector<Issue>* issues, const std::string& runtimeVersion) {
    std::vector<Issue> local;
    if (!issues) issues = &local;
    const size_t before = issues->size();
    auto failed = [&] {
        return std::any_of(issues->begin() + std::ptrdiff_t(before), issues->end(), [](const Issue& i) { return i.error; });
    };
    std::vector<uint8_t> text;
    if (!read("tzanim.json", text)) {
        issues->push_back({true, "tzanim.json", "cannot be read"});
        return false;
    }
    Pack pack;
    if (!parseManifest(std::string(text.begin(), text.end()), &pack.manifest, issues, runtimeVersion)) return false;
    struct File {
        bool ok = false;
        std::vector<uint8_t> data;
        animsets::MotionFileInfo info;
        std::vector<uint8_t> squ;
        size_t squEntries = 0;
    };
    std::map<std::string, File> files;
    for (size_t i = 0; i < pack.manifest.clips.size(); ++i) {
        const ClipSpec& clip = pack.manifest.clips[i];
        const std::string where = "clips[" + std::to_string(i) + "]";
        ClipData data;
        auto [it, added] = files.try_emplace(clip.file);
        File& f = it->second;
        if (added) {
            std::string why;
            if (!read(clip.file, f.data)) {
                issues->push_back({true, where + ".file", "\"" + clip.file + "\" cannot be read"});
            } else if (auto info = animsets::inspect(f.data, &why); !info) {
                issues->push_back({true, where + ".file", clip.file + ": " + why});
            } else if (info->bones != kBones) {
                issues->push_back({true, where + ".file", clip.file + " has " + std::to_string(info->bones) + " bones, the skeleton 28"});
            } else {
                f.info = *info;
                f.ok = true;
                std::string squPath = clip.file;
                squPath.replace(squPath.size() - (squPath.size() >= 2 && squPath.compare(squPath.size() - 2, 2, ".m") == 0 ? 2 : 0), std::string::npos, ".squ");
                if (squPath != clip.file && read(squPath, f.squ)) {
                    auto entries = animsets::eventEntries(f.squ, &why);
                    if (!entries || *entries != info->motions) {
                        issues->push_back({true, where + ".file", squPath + ": " + (entries ? "has " + std::to_string(*entries) +
                                                                       " entries for " + std::to_string(info->motions) + " motions" : why)});
                        f.squ.clear();
                    } else {
                        f.squEntries = *entries;
                    }
                }
            }
        }
        if (!f.ok) {
            pack.clips.push_back(std::move(data));
            continue;
        }
        if (clip.motion >= f.info.motions) {
            issues->push_back({true, where + ".motion", clip.file + " has " + std::to_string(f.info.motions) + " motions"});
            pack.clips.push_back(std::move(data));
            continue;
        }
        data.motion.assign(f.data.begin() + std::ptrdiff_t(f.info.offsets[clip.motion]),
                           f.data.begin() + std::ptrdiff_t(f.info.offsets[clip.motion + 1]));
        std::string why;
        if (!checkMotion(data.motion, clip.frames, kBones, &why)) issues->push_back({true, where, clip.file + " motion " + std::to_string(clip.motion) + ": " + why});
        if (!f.squ.empty()) data.events = eventBlock(f.squ, f.squEntries, be32(&f.squ[clip.motion * 4]));
        pack.clips.push_back(std::move(data));
    }
    if (failed()) return false;
    if (out) *out = std::move(pack);
    return true;
}

bool build(const std::vector<Pack>& packs, const std::vector<uint8_t>& baseM, const std::vector<uint8_t>& baseSqu,
           BuildResult* out, std::vector<Issue>* issues) {
    std::vector<Issue> local;
    if (!issues) issues = &local;
    *out = BuildResult{};
    std::string why;
    const auto base = animsets::inspect(baseM, &why);
    if (!base) {
        issues->push_back({true, "player.m", why});
        return false;
    }
    if (base->motions != kBaseMotions || base->bones != kBones) {
        issues->push_back({true, "player.m", "has " + std::to_string(base->motions) + " motions and " + std::to_string(base->bones) +
                                                 " bones; animation packs need the game's 441 and 28 (another mod changed it)"});
        return false;
    }
    // Rest pose: the first rotation and position key of every bone of the standing idle.
    std::vector<std::vector<uint8_t>> restRot(kBones), restPos(kBones);
    {
        const size_t pos = size_t(base->motions - 1 - kRestPoseId);
        size_t off = base->offsets[pos] + 8;
        for (uint16_t b = 0; b < kBones; ++b) {
            const uint16_t rot = be16(&baseM[off]), p = be16(&baseM[off + 2]);
            off += 4;
            if (!rot || !p) {
                issues->push_back({true, "player.m", "the rest pose (motion 409) has an empty track"});
                return false;
            }
            restRot[b].assign(baseM.begin() + std::ptrdiff_t(off), baseM.begin() + std::ptrdiff_t(off + 20));
            off += size_t(rot) * 20;
            restPos[b].assign(baseM.begin() + std::ptrdiff_t(off), baseM.begin() + std::ptrdiff_t(off + 16));
            off += size_t(p) * 16;
            // Keys of the rest pose are written at time 0.
            std::fill(restRot[b].begin(), restRot[b].begin() + 4, 0);
            std::fill(restPos[b].begin(), restPos[b].begin() + 4, 0);
        }
    }
    size_t baseSquEntries = 0;
    if (!baseSqu.empty()) {
        if (auto n = animsets::eventEntries(baseSqu, &why); n && *n == base->motions) baseSquEntries = *n;
    }

    std::vector<std::vector<uint8_t>> motions, blocks;
    std::set<std::string> ids;
    for (const Pack& pack : packs) {
        const Manifest& m = pack.manifest;
        const std::string name = "pack " + m.id + (pack.source.empty() ? "" : " (" + pack.source + ")");
        if (!ids.insert(m.id).second) {
            issues->push_back({true, name, "another active pack has the same id; this one is left out"});
            continue;
        }
        if (base->motions + motions.size() + m.clips.size() > 0xFFFF) {
            issues->push_back({true, name, "too many clips in all; left out"});
            continue;
        }
        std::vector<std::vector<uint8_t>> packMotions, packBlocks;
        std::map<std::string, int> runtimeId;
        bool ok = true;
        size_t events = 0, played = 0;
        for (size_t i = 0; i < m.clips.size() && ok; ++i) {
            const ClipSpec& clip = m.clips[i];
            const bool used = std::any_of(m.variants.begin(), m.variants.end(),
                                          [&](const VariantSpec& v) { return v.attacker == clip.id || v.victim == clip.id; });
            if (!used) continue;
            const std::vector<uint8_t>& src = pack.clips[i].motion;
            std::vector<uint8_t> motion(src.begin(), src.begin() + 8);
            size_t off = 8;
            for (uint16_t b = 0; b < kBones; ++b) {
                const uint16_t rot = be16(&src[off]), p = be16(&src[off + 2]);
                off += 4;
                put16(motion, rot ? rot : 1);
                put16(motion, p ? p : 1);
                if (rot) motion.insert(motion.end(), src.begin() + std::ptrdiff_t(off), src.begin() + std::ptrdiff_t(off + size_t(rot) * 20));
                else motion.insert(motion.end(), restRot[b].begin(), restRot[b].end());
                off += size_t(rot) * 20;
                if (p) motion.insert(motion.end(), src.begin() + std::ptrdiff_t(off), src.begin() + std::ptrdiff_t(off + size_t(p) * 16));
                else motion.insert(motion.end(), restPos[b].begin(), restPos[b].end());
                off += size_t(p) * 16;
            }
            std::vector<uint8_t> block;
            if (clip.copyEventsFrom >= 0) {
                if (!baseSquEntries) {
                    issues->push_back({true, name, "clip " + clip.id + " copies game events, but PLAYER.squ could not be read"});
                    ok = false;
                    break;
                }
                block = eventBlock(baseSqu, baseSquEntries, be32(&baseSqu[size_t(clip.copyEventsFrom) * 4]));
                if (block.empty())
                    issues->push_back({false, name, "clip " + clip.id + ": motion " + std::to_string(clip.copyEventsFrom) + " has no game events to copy"});
            } else {
                block = pack.clips[i].events;
            }
            if (!clip.events.empty()) {
                size_t n = 0;
                std::vector<uint8_t> merged = mergeEvents(block, clip.events, clip.attacker, &n);
                if (merged.empty()) {
                    issues->push_back({false, name, "clip " + clip.id + ": its game events could not be read, so its events are not played"});
                    n = 0;
                } else if (n) {
                    block = std::move(merged);
                }
                played += n;
                events += clip.events.size() - n;
            }
            runtimeId[clip.id] = int(base->motions + motions.size() + packMotions.size());
            packMotions.push_back(std::move(motion));
            packBlocks.push_back(std::move(block));
        }
        if (!ok) continue;
        for (auto& motion : packMotions) motions.push_back(std::move(motion));
        for (auto& block : packBlocks) blocks.push_back(std::move(block));
        std::map<std::string, int> perContext;
        for (const VariantSpec& v : m.variants) {
            BuiltVariant b;
            b.pack = m.id;
            b.id = v.id;
            b.label = v.label.empty() ? m.name + " / " + v.id : v.label;
            b.context = findContext(v.context);
            b.attackerClip = v.attacker == "original" ? -1 : runtimeId[v.attacker];
            b.victimClip = v.victim == "original" ? -1 : runtimeId[v.victim];
            b.weight = v.weight;
            ++perContext[v.context];
            out->variants.push_back(b);
        }
        std::string contextsText;
        for (const auto& [context, n] : perContext) contextsText += (contextsText.empty() ? "" : ", ") + context + (n > 1 ? " x" + std::to_string(n) : "");
        std::string authors;
        for (const auto& a : m.authors) authors += (authors.empty() ? "" : ", ") + a;
        out->notes.push_back(m.name + " " + m.version + " by " + authors + ": " + std::to_string(m.variants.size()) + " variants (" +
                             contextsText + "), " + std::to_string(packMotions.size()) + " clips" +
                             (played ? ", " + std::to_string(played) + " events" : "") +
                             (events ? ", " + std::to_string(events) + " events not supported by this version" : ""));
        out->unsupportedEvents += events;
        out->playedEvents += played;
    }
    out->clips = motions.size();
    if (motions.empty()) return true;
    // Extension .m: clip j in file position j (anim_sets merges it so that j = runtime id 441 + j).
    std::vector<uint8_t>& em = out->extensionM;
    em = {'m', 'O', 'T', 0};
    put16(em, uint16_t(motions.size()));
    put16(em, kBones);
    for (const auto& motion : motions) em.insert(em.end(), motion.begin(), motion.end());
    // Event table: one entry per clip (0 = none), end marker, then the blocks.
    std::vector<uint8_t>& es = out->extensionSqu;
    es.assign((blocks.size() + 1) * 4, 0);
    set32(es, blocks.size() * 4, 0xFFFFFFFFu);
    for (size_t j = 0; j < blocks.size(); ++j) {
        if (blocks[j].empty()) continue;
        set32(es, j * 4, uint32_t(es.size()));
        es.insert(es.end(), blocks[j].begin(), blocks[j].end());
    }
    return true;
}

}  // namespace tz::animpacks
