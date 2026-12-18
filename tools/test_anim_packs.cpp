// Animation packs (runtime/kernel/anim_packs.*, json_lite.*, docs/ANIMATION_PACKS.md): manifest rules,
// clip data checks, the extension build (rest-pose filling, event copies, runtime ids) and the rules the
// variants become (pairing, weights, modes). Synthetic data only: no game files.
#define TZ_ANIM_CORE_ONLY
#include "kernel/anim_packs.cpp"
#include "kernel/anim_sets.cpp"
#include "kernel/anim_variants.cpp"
#include "kernel/json_lite.cpp"

#include <cstdio>
#include <map>

using namespace tz;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

namespace {
void w16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x)); }
void w32(std::vector<uint8_t>& v, uint32_t x) { for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s)); }
void wf(std::vector<uint8_t>& v, float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    w32(v, x);
}

// One motion: `frames`, every bone with `rot` rotation keys and `pos` position keys (0 = empty track).
// `tag` goes into the position values so motions can be told apart.
std::vector<uint8_t> motion(uint32_t frames, uint16_t rot, uint16_t pos, float tag, uint16_t bones = 28) {
    std::vector<uint8_t> m;
    const float length = float(frames) * 160.0f;
    wf(m, length);
    w32(m, frames);
    for (uint16_t b = 0; b < bones; ++b) {
        w16(m, rot);
        w16(m, pos);
        for (uint16_t k = 0; k < rot; ++k) {
            wf(m, rot > 1 ? length * float(k) / float(rot - 1) : 0.0f);
            wf(m, 0), wf(m, 0), wf(m, 0), wf(m, 1);
        }
        for (uint16_t k = 0; k < pos; ++k) {
            wf(m, pos > 1 ? length * float(k) / float(pos - 1) : 0.0f);
            wf(m, tag), wf(m, float(b)), wf(m, 0);
        }
    }
    return m;
}

std::vector<uint8_t> motionFile(const std::vector<std::vector<uint8_t>>& motions, uint16_t bones = 28) {
    std::vector<uint8_t> f = {'m', 'O', 'T', 0};
    w16(f, uint16_t(motions.size()));
    w16(f, bones);
    for (const auto& m : motions) f.insert(f.end(), m.begin(), m.end());
    return f;
}

// A .squ for `count` motions: entry i has a block "i" (8 bytes) when has(i).
template <typename F>
std::vector<uint8_t> squFile(size_t count, F has) {
    std::vector<uint8_t> s((count + 1) * 4, 0);
    s[count * 4] = s[count * 4 + 1] = s[count * 4 + 2] = s[count * 4 + 3] = 0xFF;
    for (size_t i = 0; i < count; ++i) {
        if (!has(i)) continue;
        const uint32_t at = uint32_t(s.size());
        s[i * 4] = uint8_t(at >> 24), s[i * 4 + 1] = uint8_t(at >> 16), s[i * 4 + 2] = uint8_t(at >> 8), s[i * 4 + 3] = uint8_t(at);
        w32(s, uint32_t(i));
        w32(s, 0xFFFFFFFFu);
    }
    return s;
}

// The base player set: 441 motions of 2 frames; runtime id r has tag r in its positions.
std::vector<uint8_t> baseSet() {
    std::vector<std::vector<uint8_t>> motions;
    for (int pos = 0; pos < 441; ++pos) motions.push_back(motion(2, 1, 1, float(440 - pos)));
    return motionFile(motions);
}
std::vector<uint8_t> baseSqu() {
    // .squ is indexed by runtime id; ids 145 and 362 have blocks.
    return squFile(441, [](size_t id) { return id == 145 || id == 362; });
}

std::string manifest(const std::string& clips, const std::string& variants, const std::string& extra = "") {
    return R"({"format":"tzanim","formatVersion":1,"id":"test.pack","name":"Test","version":"1.0.0",)"
           R"("authors":[{"name":"Tester"}],"license":"CC0-1.0",)"
           R"("game":{"titleId":"465307D7","motionSet":"player","baseMotions":441},)"
           R"("skeleton":{"id":"tenchuz.human28","bones":28},"frameRate":30,)" +
           extra + R"("clips":[)" + clips + R"(],"variants":[)" + variants + "]}";
}
const std::string kClips =
    R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none","nativeEvents":{"copyFrom":145}},)"
    R"({"id":"v","file":"clips/k.m","motion":1,"frames":12,"role":"victim","rootMotion":"in-place"})";
const std::string kVariant = R"({"id":"rear","context":"crouch-rear","attacker":"a","victim":"v","weight":3})";

bool parses(const std::string& json, std::vector<animpacks::Issue>* issues = nullptr) {
    animpacks::Manifest m;
    std::vector<animpacks::Issue> local;
    return animpacks::parseManifest(json, &m, issues ? issues : &local);
}
bool mentions(const std::vector<animpacks::Issue>& issues, const std::string& text) {
    for (const auto& i : issues)
        if ((i.where + ": " + i.message).find(text) != std::string::npos) return true;
    return false;
}

struct Files {
    std::map<std::string, std::vector<uint8_t>> files;
    animpacks::ReadFile reader() {
        return [this](const std::string& path, std::vector<uint8_t>& data) {
            auto it = files.find(path);
            if (it == files.end()) return false;
            data = it->second;
            return true;
        };
    }
};
}  // namespace

static void testJson() {
    json::Value v;
    std::string why;
    expect(json::parse(R"({"a":[1,2.5,-3e2,true,false,null],"b":"x\u00e9\ud83d\ude00\n"})", &v, &why), "valid JSON parses");
    expect(v.find("a") && v.find("a")->array.size() == 6 && v.find("a")->array[0].integer && !v.find("a")->array[1].integer,
           "numbers keep integer-ness");
    expect(v.find("b") && v.find("b")->string == "x\xC3\xA9\xF0\x9F\x98\x80\n", "escapes decode to UTF-8");
    expect(!json::parse(R"({"a":1,"a":2})", &v, &why) && why.find("duplicate") != std::string::npos, "duplicate keys refused");
    expect(!json::parse(R"({"a":1,})", &v, &why), "trailing comma refused");
    expect(!json::parse("{\"a\":1} x", &v, &why), "text after the document refused");
    expect(!json::parse("[01]", &v, &why), "leading zero refused");
    expect(!json::parse("\"\\ud800\"", &v, &why), "lone surrogate refused");
    expect(!json::parse(std::string(100, '[') + std::string(100, ']'), &v, &why), "deep nesting refused");
    expect(!json::parse("{\"a\":1\n,\"b\" 2}", &v, &why) && why.rfind("line 2", 0) == 0, "errors give the line");
}

static void testManifest() {
    std::vector<animpacks::Issue> issues;
    expect(parses(manifest(kClips, kVariant), &issues), "valid manifest parses");
    expect(!animpacks::hasErrors(issues), "valid manifest has no errors");
    auto refused = [&](const std::string& json, const std::string& text, const char* what) {
        std::vector<animpacks::Issue> is;
        const bool ok = parses(json, &is);
        expect(!ok && mentions(is, text), what);
        if (ok || !mentions(is, text)) std::printf("  issues: %s\n", animpacks::describe(is).c_str());
    };
    std::string newer = manifest(kClips, kVariant);
    newer.replace(newer.find("\"formatVersion\":1"), 17, "\"formatVersion\":2");
    refused(newer, "newer Tenchu Z PC", "a newer format version is refused with a reason");
    refused(manifest(kClips, kVariant, R"("bogus":1,)"), "bogus: unknown field", "unknown top-level field refused");
    expect(parses(manifest(kClips, kVariant, R"("x-studio":{"anything":[1]},)")), "x- vendor field allowed");
    std::string wrongTitle = manifest(kClips, kVariant);
    wrongTitle.replace(wrongTitle.find("465307D7"), 8, "41560817");
    refused(wrongTitle, "titleId", "other title id refused");
    refused(manifest(kClips, R"({"id":"x","context":"nowhere","attacker":"a","victim":"v"})"), "not a kill context", "unknown context refused");
    refused(manifest(kClips, R"({"id":"x","context":"crouch-rear","attacker":"v","victim":"v"})"), "has role victim", "role mismatch refused");
    refused(manifest(kClips, R"({"id":"x","context":"crouch-rear","attacker":"original","victim":"original"})"), "both",
            "both sides original refused");
    refused(manifest(kClips, R"({"id":"x","context":"crouch-rear","attacker":"zz","victim":"v"})"), "no clip", "missing clip refused");
    refused(manifest(R"({"id":"a","file":"../k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none"})",
                     R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
            "inside the pack", "path escaping the pack refused");
    refused(manifest(R"({"id":"a","file":"clips/Player.M","motion":0,"frames":10,"role":"attacker","rootMotion":"none"})",
                     R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
            "game file name", "game file names refused");
    refused(manifest(kClips + R"(,{"id":"a","file":"clips/k.m","motion":2,"frames":10,"role":"attacker","rootMotion":"none"})", kVariant),
            "used by another clip", "duplicate clip id refused");
    refused(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none",)"
                     R"("events":[{"frame":10,"type":"blood"}]})",
                     R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
            "frame", "event frame past the clip refused");
    refused(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none",)"
                     R"("events":[{"frame":1,"type":"explode"}]})",
                     R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
            "not an event type", "unknown event type refused");
    refused(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none",)"
                     R"("events":[{"frame":1,"type":"sound","cue":"sounds/x.wav"}]})",
                     R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
            "reserved", "pack sound files are reserved");
    issues.clear();
    expect(parses(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none","events":[)"
                           R"({"frame":3,"type":"blood","bone":3,"amount":0.5,"direction":[0,1,0],"style":"spray"},)"
                           R"({"frame":1,"type":"sound","cue":"game:211","volume":1},{"frame":2,"type":"camera","shot":"close","duration":30},)"
                           R"({"frame":4,"type":"dismember","part":"head"},{"frame":5,"type":"impact","strength":1},)"
                           R"({"frame":6,"type":"x-studio-note","text":"anything"}]})",
                           R"({"id":"x","context":"chain-1","attacker":"a","victim":"original"})"),
                  &issues),
           "every event type and an x- event parse");
    expect(mentions(issues, "not played by this version"), "events give a not-supported warning");
    expect(mentions(issues, "window"), "chain attacker without nativeEvents warns");
    issues.clear();
    expect(parses(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none","events":[)"
                           R"({"frame":3,"type":"blood","style":"drip"},{"frame":1,"type":"sound","cue":"game:25"}]})",
                           R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
                  &issues) &&
               !mentions(issues, "not played by this version"),
           "blood and sound on the clip's own character are played: no warning");
    issues.clear();
    expect(parses(manifest(R"({"id":"a","file":"clips/k.m","motion":0,"frames":10,"role":"attacker","rootMotion":"none","events":[)"
                           R"({"frame":3,"type":"blood","target":"victim"}]})",
                           R"({"id":"x","context":"crouch-rear","attacker":"a","victim":"original"})"),
                  &issues) &&
               mentions(issues, "not played by this version"),
           "blood for the other character warns");
    {
        // Merging into the game's own records (runtime id 146's block: effect 44 at 39, voice and sound at 55,
        // the chain-window flags at 60, then end).
        const std::vector<uint8_t> head(8, 0xFF);
        auto hex = [](const char* text) {
            std::vector<uint8_t> out;
            for (size_t i = 0; text[i] && text[i + 1]; i += 2) out.push_back(uint8_t(std::stoi(std::string(text + i, 2), nullptr, 16)));
            return out;
        };
        std::vector<uint8_t> block = head;
        block.resize(32, 0);
        const auto recs = hex("0027001a002c00000037000a000000170037000400000034003c0000ffffffff00010000ffffffff00000000");
        block.insert(block.end(), recs.begin(), recs.end());
        std::vector<animpacks::Event> ev(3);
        ev[0].frame = 50; ev[0].type = "blood";
        ev[1].frame = 55; ev[1].type = "sound"; ev[1].cue = 7;
        ev[2].frame = 2; ev[2].type = "blood"; ev[2].target = "attacker";  // a victim clip: not its own
        size_t played = 0;
        const auto merged = animpacks::mergeEvents(block, ev, false, &played);
        const auto want = hex("0027001a002c00000032001a002c00000037000a000000170037000400000034003700040000000"
                              "7003c0000ffffffff00010000ffffffff");
        expect(played == 2 && merged.size() >= 32 + want.size() &&
                   std::equal(want.begin(), want.end(), merged.begin() + 32) && merged.size() % 16 == 0,
               "pack events merge into a game block in frame order (after records of the same frame)");
        expect(std::equal(block.begin(), block.begin() + 32, merged.begin()), "the block header is kept");
        std::vector<animpacks::Event> one(1);
        one[0].frame = 4; one[0].type = "blood"; one[0].style = "pool";
        const auto fresh = animpacks::mergeEvents({}, one, true, &played);
        const auto wantFresh = hex("ffffffffffffffff000000000000000000000000000000000000000000000000""0004001a002b0000ffffffff");
        expect(played == 1 && fresh.size() == 48 && std::equal(wantFresh.begin(), wantFresh.end(), fresh.begin()),
               "a clip without a block gets a new one (drip/pool = kind 43)");
        std::vector<uint8_t> broken = block;
        broken[32 + 3] = 99;  // an event type the game does not have
        expect(animpacks::mergeEvents(broken, one, true, &played).empty() && played == 0, "an unreadable block is left alone");
    }
    std::string later = manifest(kClips, kVariant, R"("minRuntime":"9.0.0",)");
    std::vector<animpacks::Issue> is;
    animpacks::Manifest m;
    expect(!animpacks::parseManifest(later, &m, &is, "0.5.3") && mentions(is, "9.0.0 or newer"), "minRuntime above this version refused");
    expect(animpacks::parseManifest(later, &m, &is, "dev"), "minRuntime not checked in dev builds");
    for (const auto& c : animpacks::contexts()) {
        expect(animpacks::contextOfLogical(c.attacker) == &c && animpacks::contextOfLogical(c.victim) == &c, "contexts map both logical ids");
        expect(anim::partnerOf(c.attacker) == c.victim && anim::partnerOf(c.victim) == c.attacker, "partnerOf agrees with the contexts");
    }
}

static void testLoadAndBuild() {
    Files files;
    files.files["tzanim.json"] = [] {
        const std::string s = manifest(kClips, kVariant);
        return std::vector<uint8_t>(s.begin(), s.end());
    }();
    // Attacker: 3 rotation keys per bone, NO position keys (rest pose). Victim: full tracks.
    files.files["clips/k.m"] = motionFile({motion(10, 3, 0, 0), motion(12, 2, 2, 777)});
    animpacks::Pack pack;
    std::vector<animpacks::Issue> issues;
    expect(animpacks::loadPack(files.reader(), &pack, &issues), "pack loads");
    if (animpacks::hasErrors(issues)) std::printf("  issues: %s\n", animpacks::describe(issues).c_str());

    auto loadFails = [&](Files f, const std::string& text, const char* what) {
        animpacks::Pack p;
        std::vector<animpacks::Issue> is;
        const bool ok = animpacks::loadPack(f.reader(), &p, &is);
        expect(!ok && mentions(is, text), what);
        if (ok || !mentions(is, text)) std::printf("  issues: %s\n", animpacks::describe(is).c_str());
    };
    {
        Files f = files;
        f.files["clips/k.m"] = motionFile({motion(11, 3, 0, 0), motion(12, 2, 2, 777)});
        loadFails(f, "manifest says", "frame count mismatch refused");
    }
    {
        Files f = files;
        f.files["clips/k.m"] = motionFile({motion(10, 3, 0, 0, 27), motion(12, 2, 2, 777, 27)}, 27);
        loadFails(f, "bones", "wrong bone count refused");
    }
    {
        Files f = files;
        auto m = motion(10, 1, 1, 0);
        m[0] = 0x45;  // length no longer frames x 160
        f.files["clips/k.m"] = motionFile({m, motion(12, 2, 2, 777)});
        loadFails(f, "frames x 160", "length mismatch refused");
    }
    {
        Files f = files;
        auto m = motion(10, 2, 1, 0);
        // bone 0, second rotation key: w = 3 (not unit)
        const size_t at = 8 + 4 + 20 + 16;
        m[at] = 0x40, m[at + 1] = 0x40, m[at + 2] = 0, m[at + 3] = 0;
        f.files["clips/k.m"] = motionFile({m, motion(12, 2, 2, 777)});
        loadFails(f, "unit length", "non-unit quaternion refused");
    }
    {
        Files f = files;
        auto m = motion(10, 2, 1, 0);
        const size_t at = 8 + 4;  // bone 0, first rotation key time: 5 instead of 0
        m[at] = 0x40, m[at + 1] = 0xA0;
        f.files["clips/k.m"] = motionFile({m, motion(12, 2, 2, 777)});
        loadFails(f, "time 0", "first key after 0 refused");
    }
    {
        Files f = files;
        f.files["clips/k.m"] = motionFile({motion(10, 3, 0, 0)});
        loadFails(f, "motions", "motion index past the file refused");
    }
    {
        Files f = files;
        f.files.erase("clips/k.m");
        loadFails(f, "cannot be read", "missing clip file refused");
    }

    // Build onto a synthetic base set.
    const auto base = baseSet();
    const auto squ = baseSqu();
    animpacks::BuildResult result;
    issues.clear();
    expect(animpacks::build({pack}, base, squ, &result, &issues) && result.clips == 2, "build adds both clips");
    expect(result.variants.size() == 1 && result.variants[0].attackerClip == 441 && result.variants[0].victimClip == 442,
           "clips get runtime ids 441 and 442 in clip order");
    expect(result.variants[0].weight == 3 && result.variants[0].context && result.variants[0].context->attacker == 326,
           "variant keeps its weight and context");
    // Merge exactly as the game does and read the new motions back.
    std::vector<uint8_t> merged, mergedSqu;
    std::string why;
    expect(animsets::mergeMotions(base, result.extensionM, &merged, &why), "extension merges into the set");
    expect(animsets::mergeEvents(squ, 441, result.extensionSqu, 2, &mergedSqu, &why), "events merge into the table");
    const auto info = animsets::inspect(merged, &why);
    expect(info && info->motions == 443, "merged set has 443 motions");
    if (info) {
        auto byId = [&](int id) {
            const size_t pos = size_t(info->motions - 1 - id);
            return std::vector<uint8_t>(merged.begin() + std::ptrdiff_t(info->offsets[pos]), merged.begin() + std::ptrdiff_t(info->offsets[pos + 1]));
        };
        expect(animpacks::checkMotion(byId(441), 10, 28, &why), "filled attacker clip is a valid motion");
        // Rest pose: attacker positions come from motion 409 (tag 409), one key at time 0.
        const auto a = byId(441);
        const size_t bone0 = 8;
        expect(animpacks::be16(&a[bone0]) == 3 && animpacks::be16(&a[bone0 + 2]) == 1, "empty position track filled with one key");
        const size_t posKey = bone0 + 4 + 3 * 20;
        expect(animpacks::bef(&a[posKey]) == 0.0f && animpacks::bef(&a[posKey + 4]) == 409.0f, "filled key is the rest pose (motion 409) at time 0");
        expect(animpacks::bef(&byId(442)[8 + 4 + 2 * 20 + 4]) == 777.0f, "full tracks are copied unchanged");
        expect(byId(100) == motion(2, 1, 1, 100.0f), "original ids keep their motions");
        // Events: clip 441 copies motion 145's block, 442 has none.
        const auto entries = animsets::eventEntries(mergedSqu, &why);
        expect(entries && *entries == 443, "merged table has 443 entries");
        const uint32_t e441 = animpacks::be32(&mergedSqu[441 * 4]), e442 = animpacks::be32(&mergedSqu[442 * 4]);
        expect(e441 && animpacks::be32(&mergedSqu[e441]) == 145, "copyFrom gives the original block");
        expect(e442 == 0, "a clip without events has none");
    }
    // A second pack with the same id is left out; the first stays.
    animpacks::BuildResult twice;
    issues.clear();
    expect(animpacks::build({pack, pack}, base, squ, &twice, &issues) && twice.clips == 2 && mentions(issues, "same id"),
           "duplicate pack id: the second is left out");
    // A modded set with another motion count: packs refused, nothing built.
    issues.clear();
    animpacks::BuildResult modded;
    expect(!animpacks::build({pack}, motionFile({motion(2, 1, 1, 0)}), {}, &modded, &issues) && mentions(issues, "441"),
           "a set with another motion count is refused");
    // copyFrom of a motion without a block: a warning, the clip has no events.
    Files noEvents = files;
    std::string text = manifest(kClips, kVariant);
    text.replace(text.find("\"copyFrom\":145"), 14, "\"copyFrom\":146");
    noEvents.files["tzanim.json"] = std::vector<uint8_t>(text.begin(), text.end());
    animpacks::Pack p2;
    issues.clear();
    expect(animpacks::loadPack(noEvents.reader(), &p2, &issues), "pack copying from 146 loads");
    animpacks::BuildResult r2;
    expect(animpacks::build({p2}, base, squ, &r2, &issues) && mentions(issues, "no game events"), "copyFrom without a block warns");
    // A .squ beside the .m (file order) gives the clip its own block.
    Files own = files;
    std::string t3 = manifest(kClips, kVariant);
    {
        const std::string cut = ",\"nativeEvents\":{\"copyFrom\":145}";
        t3.erase(t3.find(cut), cut.size());
    }
    own.files["tzanim.json"] = std::vector<uint8_t>(t3.begin(), t3.end());
    own.files["clips/k.squ"] = squFile(2, [](size_t i) { return i == 1; });
    animpacks::Pack p3;
    issues.clear();
    expect(animpacks::loadPack(own.reader(), &p3, &issues), "pack with its own .squ loads");
    expect(p3.clips.size() == 2 && p3.clips[0].events.empty() && p3.clips[1].events.size() == 8, "own .squ blocks by file order");
}

static void testRules() {
    animpacks::BuiltVariant v1, v2, door;
    v1.context = animpacks::findContext("crouch-rear");
    v1.attackerClip = 441, v1.victimClip = 442, v1.weight = 3, v1.label = "one";
    v2.context = v1.context;
    v2.attackerClip = 443, v2.victimClip = -1, v2.weight = 1, v2.label = "two";
    door.context = animpacks::findContext("door");
    door.attackerClip = 444, door.victimClip = 445, door.weight = 1;
    expect(anim::rulesFromVariants({v1, v2}, animpacks::Mode::Original).empty(), "original mode: no rules");
    auto mixed = anim::rulesFromVariants({v1, v2, door}, animpacks::Mode::Mixed);
    const anim::Rule* a = mixed.find(326);
    const anim::Rule* vic = mixed.find(327);
    expect(a && vic && a->choices.size() == 3 && a->choices[0].original && a->weights[0] == 1 && a->weights[1] == 3,
           "mixed: original first with weight 1, then the variants");
    expect(a && a->pairBase == 326 && vic && vic->pairBase == 326, "attacker and victim rules are paired");
    expect(vic && vic->choices[2].original, "a variant keeping the victim original plays the original there");
    // Pairing: victim asks first (sword-drawn kills); the attacker follows its choice.
    for (uint32_t pick = 0; pick < 10; ++pick) {
        size_t first = 99, second = 98;
        mixed.choose(327, pick, &first);
        mixed.choose(326, 12345, &second);
        expect(first == second, "the partner follows the first side's choice");
    }
    // Weights: picks 0..4 of total 5 -> original (1), one (3), two (1).
    auto custom = anim::rulesFromVariants({v1, v2}, animpacks::Mode::Custom);
    std::map<size_t, int> counts;
    for (uint32_t pick = 0; pick < 400; ++pick) {
        size_t index = 0;
        custom.choose(326, pick, &index);
        custom.choose(327, pick, nullptr);
        ++counts[index];
    }
    expect(counts[0] == 300 && counts[1] == 100, "custom: choices by weight (3:1), no original");
    // The door kill pairs 340 (attacker) with 339 (victim), not 341.
    const anim::Rule* d = mixed.find(340);
    expect(d && d->pairBase == 339 && mixed.find(339) && mixed.find(339)->pairBase == 339, "door kill pairs 340 with 339");
    size_t di = 0, dv = 0;
    mixed.choose(340, 1, &di);
    mixed.choose(339, 0, &dv);
    expect(di == dv, "door attacker first: victim follows");
}

int main() {
    testJson();
    testManifest();
    testLoadAndBuild();
    testRules();
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("animation pack tests passed\n");
    return 0;
}
