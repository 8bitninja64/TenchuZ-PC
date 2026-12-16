// Motion substitution and variants (docs/ANIMATION_MODDING.md).
//
// Every motion a character plays is requested by a *logical* id (player/guard state handlers call
// sub_822CBAF8 / sub_822CBA98 with it). The character's remap table (*(chara+0x1240), u16 index +
// u16 set per id and stance variant) turns it into a clip: a runtime motion index in one loaded motion
// set (set objects at 0x833A2900[set]). Both paths end in sub_822CAA80(chara, index, set, logical id,
// blend, flag), which this module overrides: a rule can send a logical id to another clip. Nothing on
// the disc changes; with no rules the call passes through untouched.
//
// The core below (Rules) is plain C++ with no guest access, so tools/test_anim_variants.cpp can test it.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "kernel/anim_packs.h"

namespace tz::anim {

struct Clip {
    uint16_t index = 0;  // runtime motion index in the set (= motionCount - 1 - position in the .m file)
    uint16_t set = 0;    // motion set slot (0 COMMON, 1 PLAYER, 2 RK, ... as in the game's name table)
    bool original = false;  // "play the game's own clip" (a choice in a variant pool)
    bool operator==(const Clip& o) const { return index == o.index && set == o.set && original == o.original; }
    static Clip keepOriginal() {
        Clip c;
        c.original = true;
        return c;
    }
};

// One rule: requests for `logical` play one of `choices` instead of the original clip.
// `pairBase` ties attacker and victim of a synchronized pair: both use the same choice number
// (the attacker's even id picks, the victim's odd id = pairBase + 1 follows).
struct Rule {
    uint16_t logical = 0;
    std::vector<Clip> choices;
    std::vector<uint32_t> weights;     // per choice (empty: pick = request counter, as TENCHU_ANIM_SWAP)
    std::vector<std::string> labels;   // per choice, for the log (optional)
    int partner = -1;   // the other side's logical id (-1: kill-family parity, see partnerOf)
    int pairBase = -1;  // -1: not paired; else the lower id of the pair
};

// The synchronized partner of a kill logical id: even/odd in 324..387 except the door kill (340
// attacker / 339 victim), and the ceiling kill 388/389. -1 for other ids.
int partnerOf(uint16_t logical);

class Rules {
public:
    // "360=330@1,361=331@1" or "360=330@1|328@1" (alternatives, chosen in turn or at random).
    // Pairs: kill ids 324..387 (every stealth-kill family) pair even/odd automatically when both have rules.
    // Returns false and fills error on malformed text (no rule is kept then).
    bool parse(const std::string& text, std::string* error);
    void add(Rule rule);
    void clear() { rules_.clear(); }
    bool empty() const { return rules_.empty(); }
    const Rule* find(uint16_t logical) const;

    // Chooses a clip for a request. `pick` (a random or counting number) selects among alternatives,
    // by weight when the rule has weights, for unpaired rules and for the
    // side of a pair that asks first (the victim does in grabs and crouched kills, the attacker in the
    // standing finisher); the partner's next request takes that choice and ends the pairing. A side
    // asking again before its partner did starts a new pairing. Returns nothing when no rule applies.
    // The returned clip may be Clip::keepOriginal(). `chosen` (optional) receives the choice number.
    std::optional<Clip> choose(uint16_t logical, uint32_t pick, size_t* chosen = nullptr);

    const std::vector<Rule>& rules() const { return rules_; }

private:
    std::vector<Rule> rules_;
    // Open pairings: the first side's choice, waiting for its partner (one per pair base).
    struct PairChoice {
        uint16_t base;      // attacker id
        uint16_t chooser;   // the id that chose (base or base + 1)
        uint32_t choice;
    };
    std::vector<PairChoice> pairChoice_;
};

// Synchronized pairs the game uses for stealth kills (attacker id, victim id = attacker + 1).
// Verified 2026-12-16 by runtime trace (docs/ANIMATION_MODDING.md): standing and crouched kills.
bool isKillPairId(uint16_t logical);

// Rules for pack variants (anim_packs.h), set slot 1 (PLAYER): per context one attacker and one victim
// rule with the same choice order, paired with each other. Mixed: the original (weight 1) and every
// variant; Custom: the variants only; Original: no rules.
Rules rulesFromVariants(const std::vector<animpacks::BuiltVariant>& variants, animpacks::Mode mode);

// Runtime state (guest side): loads rules at the first request: TENCHU_ANIM_SWAP (developer switch,
// wins), else the active animation packs (anim_packs.h) under [animation] kill_animations.
void reloadRules();
std::string statusText();

}  // namespace tz::anim
