// Animation packs, format tzanim version 1 (docs/ANIMATION_PACKS.md is the specification).
//
// A pack (mods/files/<pack>/tzanim.json + clips/*.m) adds stealth-kill variants: new attacker/victim
// clips for kill contexts the game already has. The core below is plain C++ with no guest access
// (tools/test_anim_packs.cpp tests it): it reads and checks a pack, then builds ONE extension motion
// file (+ event table) from every active pack for anim_sets.cpp to merge into player.m, and the list
// of variants with the runtime ids their clips get. anim_variants.cpp turns those into rules.
// The same checks are implemented offline by tools/tzanim.py: change both together.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tz::animpacks {

constexpr int kFormatVersion = 1;
constexpr const char* kTitleId = "465307D7";
constexpr uint16_t kBaseMotions = 441;   // player.m before packs
constexpr uint16_t kBones = 28;          // tenchuz.human28
constexpr uint16_t kRestPoseId = 409;    // runtime id of the standing idle: rest pose for empty tracks
constexpr float kTicksPerFrame = 160.0f;

// A kill context of the original game: its synchronized attacker/victim logical ids (spec section 4).
struct Context {
    const char* name;
    uint16_t attacker;
    uint16_t victim;
    int16_t attackerClip;  // the original runtime clip ids (-1: not recorded), for validator warnings
    int16_t victimClip;
    bool seen;  // triggered in game
};
const std::vector<Context>& contexts();
const Context* findContext(const std::string& name);
// The context whose attacker or victim logical id this is (nullptr: none).
const Context* contextOfLogical(uint16_t logical);

struct Event {
    int frame = 0;
    std::string type;
    std::string target;
    std::string style;  // blood: spray (default), drip, pool
    int cue = -1;       // sound: the N of "game:N"
};

// Game event records (PLAYER.squ blocks, played by the walker sub_82367BE0): u16 frame, u16 type, then
// type-specific data; the length depends on the type. Pack events become such records (section 6):
// blood = type 26 (effect, the game's kind 44 spray or 43, at the character's own blood point),
// sound = type 4 (sound table entry N). Returns the merged block, or empty when `block` cannot be
// parsed (then nothing is added). `played` counts the events turned into records.
std::vector<uint8_t> mergeEvents(const std::vector<uint8_t>& block, const std::vector<Event>& events, bool attackerClip,
                                 size_t* played);

struct ClipSpec {
    std::string id, file;
    uint32_t motion = 0;
    uint32_t frames = 0;
    bool attacker = true;
    std::string rootMotion;
    int copyEventsFrom = -1;  // nativeEvents.copyFrom
    std::vector<Event> events;
};

struct VariantSpec {
    std::string id, context, label;
    std::string attacker, victim;  // clip ids, or "original"
    int weight = 1;
};

struct Manifest {
    std::string id, name, version, license, description, minRuntime;
    std::vector<std::string> authors;
    std::vector<ClipSpec> clips;
    std::vector<VariantSpec> variants;
};

struct Issue {
    bool error = true;
    std::string where;  // "clips[1].frames"
    std::string message;
};
std::string describe(const std::vector<Issue>& issues, bool errorsOnly = true);
bool hasErrors(const std::vector<Issue>& issues);

// Structure, types, ranges, cross-references (spec sections 2, 4, 6). runtimeVersion "" skips minRuntime.
bool parseManifest(const std::string& json, Manifest* out, std::vector<Issue>* issues,
                   const std::string& runtimeVersion = "");

// One clip's motion, copied out of its .m file and checked (spec section 3).
struct ClipData {
    std::vector<uint8_t> motion;  // the motion's bytes: f32 length, u32 frames, per-bone tracks (may be empty)
    std::vector<uint8_t> events;  // an event block for it, or empty (from a .squ beside the .m)
};

// Reads a pack through `read` (path relative to the pack folder): manifest + clip data.
using ReadFile = std::function<bool(const std::string& relative, std::vector<uint8_t>& data)>;
struct Pack {
    Manifest manifest;
    std::vector<ClipData> clips;  // parallel to manifest.clips
    std::string source;           // mod name, for messages
};
bool loadPack(const ReadFile& read, Pack* out, std::vector<Issue>* issues, const std::string& runtimeVersion = "");

// Checks one motion's bytes (as stored in ClipData::motion) against the clip's declared frames.
bool checkMotion(const std::vector<uint8_t>& motion, uint32_t frames, uint16_t bones, std::string* why);

struct BuiltVariant {
    std::string pack, id, label;
    const Context* context = nullptr;
    int attackerClip = -1;  // runtime id in the merged set, -1 = original
    int victimClip = -1;
    int weight = 1;
};

struct BuildResult {
    std::vector<uint8_t> extensionM;    // .m with every clip (clip j of the build = runtime id base + j)
    std::vector<uint8_t> extensionSqu;  // its event table (one entry per clip)
    std::vector<BuiltVariant> variants;
    std::vector<std::string> notes;     // per pack: what was added, events not supported, ...
    size_t clips = 0;
    size_t unsupportedEvents = 0;
    size_t playedEvents = 0;
};

// Builds the extension from packs in order. A pack that fails here (rest pose missing, duplicate id,
// copyFrom without a block) is left out with an issue; the others still load. baseSqu may be empty.
bool build(const std::vector<Pack>& packs, const std::vector<uint8_t>& baseM, const std::vector<uint8_t>& baseSqu,
           BuildResult* out, std::vector<Issue>* issues);

// Kill-animation choice ([animation] kill_animations).
enum class Mode { Original, Mixed, Custom };
Mode parseMode(const std::string& text);
const char* modeName(Mode mode);

}  // namespace tz::animpacks
