// Motion substitution rules (runtime/kernel/anim_variants.*): parsing, validation, alternatives and
// attacker/victim pairing. No game data.
#define TZ_ANIM_CORE_ONLY
#include "kernel/anim_variants.cpp"

#include <cstdio>

using tz::anim::Clip;
using tz::anim::Rules;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

int main() {
    {  // the proof-of-concept swap: rear-kill grab 360/361 -> the other grab pair 330/331
        Rules r;
        std::string error;
        expect(r.parse("360=330@1, 361=331@1", &error), "PoC rules parse");
        expect(r.rules().size() == 2, "two rules");
        auto a = r.choose(360, 7), v = r.choose(361, 3);
        expect(a && *a == Clip{330, 1}, "attacker clip");
        expect(v && *v == Clip{331, 1}, "victim clip");
        expect(!r.choose(356, 0), "ids without a rule pass through");
        expect(r.find(360)->pairBase == 360 && r.find(361)->pairBase == 360, "kill ids pair up");
    }
    {  // default set is PLAYER.M (1); explicit sets kept
        Rules r;
        expect(r.parse("100=5", nullptr) && r.choose(100, 0) == Clip{5, 1}, "default set 1");
        expect(r.parse("100=5@44", nullptr) && r.choose(100, 0) == Clip{5, 44}, "later rule replaces");
        expect(r.rules().size() == 1, "one rule per id");
    }
    {  // alternatives: unpaired ids follow the pick; a pair's victim follows its attacker's choice
        Rules r;
        expect(r.parse("360=328|330, 361=329|331, 50=1|2|3", nullptr), "alternatives parse");
        for (uint32_t pick = 0; pick < 6; ++pick) {
            auto a = r.choose(360, pick);
            auto v = r.choose(361, pick + 1);  // a different pick must not split the pair
            expect(a && v && v->index == a->index + 1, "victim matches attacker");
        }
        expect(r.choose(50, 4) == Clip{2, 1}, "unpaired alternative by pick");
    }
    {  // only kill-family ids pair; an odd id alone is unpaired
        Rules r;
        expect(r.parse("361=331", nullptr) && r.find(361)->pairBase == -1, "lone victim id unpaired");
        expect(r.parse("40=1,41=2", nullptr) && r.find(41)->pairBase == -1, "non-kill ids never pair");
    }
    {  // crouched/front/side kills (324..355) pair like the standing kill; the range ends at 324 and 387
        Rules r;
        expect(r.parse("326=149|145,327=150|146", nullptr), "crouched rules parse");
        expect(r.find(326)->pairBase == 326 && r.find(327)->pairBase == 326, "crouched rear kill pairs");
        for (uint32_t pick = 0; pick < 4; ++pick) {
            auto a = r.choose(326, pick);
            auto v = r.choose(327, pick + 3);
            expect(a && v && v->index == a->index + 1, "crouched victim matches attacker");
        }
        expect(tz::anim::isKillPairId(324) && tz::anim::isKillPairId(387), "kill range ends");
        // The victim asks first in crouched kills: the attacker must follow it (found in game).
        for (uint32_t pick = 0; pick < 4; ++pick) {
            auto v = r.choose(327, pick);
            auto a = r.choose(326, pick + 1);
            expect(a && v && v->index == a->index + 1, "victim first: attacker follows");
        }
        // A side asking twice (its partner never did) starts over; the partner then follows the latest.
        auto first = r.choose(327, 0), again = r.choose(327, 1), a = r.choose(326, 0);
        expect(first && again && a && again->index == a->index + 1 && *first != *again, "repeat restarts pairing");
        expect(!tz::anim::isKillPairId(323) && !tz::anim::isKillPairId(388), "outside the kill range");
    }
    {  // malformed text is rejected whole, nothing kept
        const char* bad[] = {"360", "=5", "360=", "360=abc", "360=5@", "360=5@x", "360=70000", "x=5", "360=5|"};
        for (const char* text : bad) {
            Rules r;
            std::string error;
            expect(!r.parse(text, &error) && !error.empty(), text);
            expect(r.empty(), "nothing kept after an error");
        }
        Rules r;
        expect(r.parse("", nullptr) && r.empty(), "empty text = no rules");
    }
    if (failures) return 1;
    std::printf("anim variants: all tests passed\n");
    return 0;
}
