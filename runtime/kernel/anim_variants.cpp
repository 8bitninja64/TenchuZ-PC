// Motion substitution and variants (anim_variants.h, docs/ANIMATION_MODDING.md).
#include "kernel/anim_variants.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <sstream>

#ifndef TZ_ANIM_CORE_ONLY
#include "kernel/kernel.h"
#include "guest/host.h"
#include "host/settings.h"
#include "kernel/anim_sets.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#endif

namespace tz::anim {

bool isKillPairId(uint16_t logical) {
    // Stealth kills: attacker = even id, victim = the next odd id (the game's own kind table at
    // 0x82A15008 pairs them that way). 324..355: crouched/front/side/drop/wall kills (launcher
    // sub_8233F730, kinds 0-12); 356..387: the standing kill (sub_823564F0 / victim sub_823023F0).
    return logical >= 324 && logical <= 387;
}

int partnerOf(uint16_t logical) {
    if (logical == 339) return 340;
    if (logical == 340) return 339;
    if (logical == 388) return 389;
    if (logical == 389) return 388;
    if (isKillPairId(logical)) return logical ^ 1;
    return -1;
}

namespace {
bool parseClip(const std::string& text, Clip* clip) {
    // "<index>[@<set>]" (set defaults to 1 = PLAYER.M)
    char* end = nullptr;
    const unsigned long index = std::strtoul(text.c_str(), &end, 10);
    if (end == text.c_str() || index > 0xFFFF) return false;
    unsigned long set = 1;
    if (*end == '@') {
        const char* s = end + 1;
        set = std::strtoul(s, &end, 10);
        if (end == s || set > 0xFFFF) return false;
    }
    if (*end) return false;
    clip->index = uint16_t(index);
    clip->set = uint16_t(set);
    return true;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}
}  // namespace

bool Rules::parse(const std::string& text, std::string* error) {
    std::vector<Rule> parsed;
    std::stringstream items(text);
    for (std::string item; std::getline(items, item, ',');) {
        item = trim(item);
        if (item.empty()) continue;
        const size_t eq = item.find('=');
        char* end = nullptr;
        const unsigned long logical = std::strtoul(item.c_str(), &end, 10);
        if (eq == std::string::npos || eq == 0 || end != item.c_str() + eq || logical > 0xFFFF) {
            if (error) *error = "bad rule '" + item + "' (want <logical id>=<index>[@<set>][|...])";
            return false;
        }
        Rule rule;
        rule.logical = uint16_t(logical);
        const std::string clips = item.substr(eq + 1);
        if (clips.empty() || clips.back() == '|' || clips.front() == '|') {
            if (error) *error = "rule '" + item + "' has an empty clip";
            return false;
        }
        std::stringstream alts(clips);
        for (std::string alt; std::getline(alts, alt, '|');) {
            Clip clip;
            if (!parseClip(trim(alt), &clip)) {
                if (error) *error = "bad clip '" + alt + "' in rule '" + item + "'";
                return false;
            }
            rule.choices.push_back(clip);
        }
        if (rule.choices.empty()) {
            if (error) *error = "rule '" + item + "' has no clip";
            return false;
        }
        parsed.push_back(std::move(rule));
    }
    for (Rule& rule : parsed) add(std::move(rule));
    return true;
}

void Rules::add(Rule rule) {
    rules_.erase(std::remove_if(rules_.begin(), rules_.end(), [&](const Rule& r) { return r.logical == rule.logical; }),
                 rules_.end());
    rules_.push_back(std::move(rule));
    // Pair the two sides of a synchronized kill when both have rules.
    for (Rule& r : rules_) {
        r.pairBase = -1;
        const int partner = r.partner >= 0 ? r.partner : partnerOf(r.logical);
        if (partner < 0 || !find(uint16_t(partner))) continue;
        r.pairBase = std::min<int>(r.logical, partner);
    }
}

const Rule* Rules::find(uint16_t logical) const {
    for (const Rule& r : rules_)
        if (r.logical == logical) return &r;
    return nullptr;
}

std::optional<Clip> Rules::choose(uint16_t logical, uint32_t pick, size_t* chosen) {
    const Rule* rule = find(logical);
    if (!rule) return std::nullopt;
    uint32_t choice = pick;
    if (!rule->weights.empty() && rule->weights.size() == rule->choices.size()) {
        uint64_t total = 0;
        for (uint32_t w : rule->weights) total += w;
        if (total) {
            uint64_t at = pick % total;
            choice = 0;
            while (choice + 1 < rule->weights.size() && at >= rule->weights[choice]) at -= rule->weights[choice++];
        }
    }
    if (rule->pairBase >= 0) {
        const uint16_t base = uint16_t(rule->pairBase);
        auto it = std::find_if(pairChoice_.begin(), pairChoice_.end(), [&](const PairChoice& p) { return p.base == base; });
        if (it != pairChoice_.end() && it->chooser != logical) {
            // The partner already chose for this kill: follow it, and close the pairing.
            choice = it->choice;
            pairChoice_.erase(it);
        } else if (it != pairChoice_.end()) {
            it->choice = choice;  // the same side again (its partner never asked): a new kill
        } else {
            pairChoice_.push_back({base, logical, choice});
        }
    }
    const size_t index = choice % rule->choices.size();
    if (chosen) *chosen = index;
    return rule->choices[index];
}

Rules rulesFromVariants(const std::vector<animpacks::BuiltVariant>& variants, animpacks::Mode mode) {
    Rules rules;
    if (mode == animpacks::Mode::Original) return rules;
    std::vector<const animpacks::Context*> order;  // contexts in the order their first variant came
    for (const auto& v : variants)
        if (v.context && std::find(order.begin(), order.end(), v.context) == order.end()) order.push_back(v.context);
    for (const animpacks::Context* context : order) {
        Rule attacker, victim;
        attacker.logical = context->attacker;
        victim.logical = context->victim;
        attacker.partner = context->victim;
        victim.partner = context->attacker;
        if (mode == animpacks::Mode::Mixed) {
            for (Rule* r : {&attacker, &victim}) {
                r->choices.push_back(Clip::keepOriginal());
                r->weights.push_back(1);
                r->labels.push_back("original");
            }
        }
        for (const auto& v : variants) {
            if (v.context != context) continue;
            auto clip = [](int id) {
                if (id < 0) return Clip::keepOriginal();
                Clip c;
                c.index = uint16_t(id);
                c.set = 1;
                return c;
            };
            attacker.choices.push_back(clip(v.attackerClip));
            victim.choices.push_back(clip(v.victimClip));
            for (Rule* r : {&attacker, &victim}) {
                r->weights.push_back(uint32_t(v.weight));
                r->labels.push_back(v.label);
            }
        }
        rules.add(std::move(attacker));
        rules.add(std::move(victim));
    }
    return rules;
}

#ifndef TZ_ANIM_CORE_ONLY
namespace {
constexpr uint32_t kSetTable = 0x833A2900;  // motion set objects, one per name-table slot
constexpr uint32_t kSetSlots = 45;
constexpr uint32_t kPlayerPointer = 0x82B58A58;

std::mutex g_mutex;
Rules g_rules;
bool g_loaded = false;
std::string g_status = "no rules";
std::atomic<uint32_t> g_requests{0}, g_substituted{0}, g_rejected{0};

std::mt19937 g_random;
bool g_packRules = false;

void loadLocked() {
    g_rules.clear();
    g_loaded = true;
    g_packRules = false;
    // TENCHU_ANIM_SEED fixes the random variant choice (tests); otherwise it differs every run.
    const char* seed = std::getenv("TENCHU_ANIM_SEED");
    g_random.seed(seed && *seed ? uint32_t(std::strtoul(seed, nullptr, 10)) : std::random_device{}());
    const char* env = std::getenv("TENCHU_ANIM_SWAP");
    if (!env || !*env) {
        const auto mode = animpacks::Mode(std::clamp(host::settings().killAnimations, 0, 2));
        if (mode == animpacks::Mode::Original) {
            g_status = "kill animations: original only";
            return;
        }
        const auto& variants = animsets::packVariants();
        if (variants.empty()) {
            g_status = "no animation packs";
            return;
        }
        g_rules = rulesFromVariants(variants, mode);
        g_packRules = true;
        g_status = std::to_string(variants.size()) + " pack variants (" + animpacks::modeName(mode) + ")";
        logf("[animpack] %s", g_status.c_str());
        for (const Rule& r : g_rules.rules()) {
            const auto* context = animpacks::contextOfLogical(r.logical);
            std::string alts;
            for (size_t i = 0; i < r.choices.size(); ++i)
                alts += " " + (r.choices[i].original ? std::string("original") : std::to_string(r.choices[i].index)) + "x" +
                        std::to_string(r.weights[i]);
            logf("[animpack]   %s logical %u ->%s%s", context ? context->name : "?", r.logical, alts.c_str(),
                 r.pairBase >= 0 ? " (paired)" : "");
        }
        return;
    }
    std::string error;
    if (!g_rules.parse(env, &error)) {
        g_status = "TENCHU_ANIM_SWAP rejected: " + error;
        logf("[anim] %s", g_status.c_str());
        return;
    }
    g_status = std::to_string(g_rules.rules().size()) + " rules from TENCHU_ANIM_SWAP";
    logf("[anim] %s", g_status.c_str());
    for (const Rule& r : g_rules.rules()) {
        std::string alts;
        for (const Clip& c : r.choices) alts += " " + std::to_string(c.index) + "@" + std::to_string(c.set);
        logf("[anim]   logical %u ->%s%s", r.logical, alts.c_str(), r.pairBase >= 0 ? " (paired)" : "");
    }
}

// A clip is playable when its set is loaded and the index is inside it.
bool clipLoaded(const Clip& clip, uint32_t* frames) {
    if (clip.set >= kSetSlots) return false;
    const uint32_t set = load32(kSetTable + clip.set * 4);
    if (!set) return false;
    const uint32_t motions = load32(set + 4);
    const uint32_t count = load16(set + 22);
    if (!motions || clip.index >= count) return false;
    if (frames) *frames = load32(motions + clip.index * 12);
    return true;
}

// Milliseconds since the first request (orders and times a kill's requests in the trace).
double sinceStart() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

const char* role(uint32_t chara) {
    if (chara == load32(kPlayerPointer)) return "player";
    return (load32(chara + 0xA0) & 0x1000) ? "player" : "npc";
}
}  // namespace

void reloadRules() {
    std::lock_guard lock(g_mutex);
    loadLocked();
}

std::string statusText() {
    std::lock_guard lock(g_mutex);
    return g_status + ", " + std::to_string(g_substituted.load()) + " substituted, " +
           std::to_string(g_rejected.load()) + " rejected";
}

}  // namespace tz::anim

using namespace tz;

// sub_822CAA80(r3 chara, r4 motion index, r5 set, r6 logical id, f1 blend, r8 flag): requests a clip.
// It stores index/set at +0xE24/+0xE28 and the logical id at +0xE34; the per-character animation
// update (sub_823425A8) starts it when they differ from the applied +0xE2C/+0xE30.
TZ_OVERRIDE(822CAA80) {
    const uint32_t chara = ctx.r3.u32;
    const uint16_t logical = uint16_t(ctx.r6.u32);
    const anim::Clip original{uint16_t(ctx.r4.u32), uint16_t(ctx.r5.u32)};
    anim::g_requests.fetch_add(1, std::memory_order_relaxed);
    std::optional<anim::Clip> chosen;
    std::string label;
    {
        std::lock_guard lock(anim::g_mutex);
        if (!anim::g_loaded) anim::loadLocked();
        if (!anim::g_rules.empty() && anim::g_rules.find(logical)) {
            size_t index = 0;
            // Pack variants pick at random (by weight); TENCHU_ANIM_SWAP alternatives in turn.
            chosen = anim::g_rules.choose(logical, anim::g_packRules ? anim::g_random() : anim::g_requests.load(), &index);
            if (const anim::Rule* rule = anim::g_rules.find(logical); chosen && rule && index < rule->labels.size())
                label = rule->labels[index];
        }
    }
    if (chosen && chosen->original) {
        if (!label.empty())
            logf("[anim] %s %08X logical %u: %s (clip %u@%u)", anim::role(chara), chara, logical, label.c_str(), original.index, original.set);
        chosen.reset();
    }
    if (chosen && !(*chosen == original)) {
        uint32_t frames = 0;
        if (anim::clipLoaded(*chosen, &frames)) {
            anim::g_substituted.fetch_add(1, std::memory_order_relaxed);
            logf("[anim] %s %08X state %u/%u logical %u: clip %u@%u -> %u@%u (%u frames)%s%s", anim::role(chara), chara,
                 load32(chara + 0x1220), load32(chara + 0x1224), logical, original.index, original.set, chosen->index,
                 chosen->set, frames, label.empty() ? "" : ", ", label.c_str());
            ctx.r4.u64 = chosen->index;
            ctx.r5.u64 = chosen->set;
        } else {
            anim::g_rejected.fetch_add(1, std::memory_order_relaxed);
            logf("[anim] %s logical %u: clip %u@%u is not loaded; original %u@%u kept", anim::role(chara), logical,
                 chosen->index, chosen->set, original.index, original.set);
        }
    }
    TZ_TRACE("anim", "[anim] %9.0f ms %s %08X state %u/%u stance %u logical %u -> clip %u@%u (blend %.2f flag %u)",
             anim::sinceStart(), anim::role(chara), chara, load32(chara + 0x1220), load32(chara + 0x1224), load16(chara + 0xE1E), logical,
             ctx.r4.u32, ctx.r5.u32, ctx.f1.f64, ctx.r8.u32 & 0xFF);
    __imp__sub_822CAA80(ctx, base);
}

// sub_822CB9B8(r3 chara, r4 effect kind, r5 flag): starts one of the character's effects (blood kinds
// 43/44 from event type 26, PLAYER.squ). Pass-through; TENCHU_TRACE=anim logs it with the clip playing,
// which is how pack event tracks (blood) were checked in game.
TZ_OVERRIDE(822CB9B8) {
    const uint32_t chara = ctx.r3.u32;
    TZ_TRACE("anim", "[anim] %9.0f ms %s %08X effect %u (clip %u@%u)", anim::sinceStart(), anim::role(chara), chara,
             ctx.r4.u32, load32(chara + 0xE2C), load32(chara + 0xE30));
    __imp__sub_822CB9B8(ctx, base);
}
#else
}  // namespace tz::anim
#endif
