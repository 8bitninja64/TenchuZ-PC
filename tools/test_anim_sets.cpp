// Extra motion clips (runtime/kernel/anim_sets.*): merging an extension into a set keeps every
// original runtime id, gives extension motion j the id base + j, and rebases the event table.
// Synthetic data only.
#define TZ_ANIM_CORE_ONLY
#include "kernel/anim_sets.cpp"

#include <cstdio>

using namespace tz::animsets;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static void be16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(uint8_t(x >> 8)); v.push_back(uint8_t(x)); }
static void be32(std::vector<uint8_t>& v, uint32_t x) { for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s)); }
static uint32_t rd32(const std::vector<uint8_t>& v, size_t o) {
    return uint32_t(v[o]) << 24 | uint32_t(v[o + 1]) << 16 | uint32_t(v[o + 2]) << 8 | v[o + 3];
}

// A motion file whose motion at file position p has `frames` = tag + p and one rot key per bone.
static std::vector<uint8_t> motionFile(uint16_t motions, uint16_t bones, uint32_t tag) {
    std::vector<uint8_t> v = {'m', 'O', 'T', 0};
    be16(v, motions);
    be16(v, bones);
    for (uint32_t m = 0; m < motions; ++m) {
        be32(v, 0x43200000);  // 160.0f
        be32(v, tag + m);
        for (uint16_t b = 0; b < bones; ++b) {
            be16(v, 1 + (m + b) % 2);
            be16(v, b % 2);
            for (int k = 0; k < 1 + (m + b) % 2; ++k) for (int f = 0; f < 5; ++f) be32(v, tag + m * 100 + b * 10 + k);
            if (b % 2) for (int f = 0; f < 4; ++f) be32(v, 7);
        }
    }
    return v;
}

// Runtime id -> frames field, as the game would see it (ids count down from the end of the file).
static uint32_t framesOfId(const std::vector<uint8_t>& file, uint32_t id) {
    std::string e;
    auto info = inspect(file, &e);
    const size_t pos = info->motions - 1 - id;
    return rd32(file, info->offsets[pos] + 4);
}

// A .squ with one 36-byte block per entry whose first word is `tag + entry` (entry 1 empty).
static std::vector<uint8_t> squFile(size_t entries, uint32_t tag) {
    std::vector<uint8_t> v;
    const size_t table = (entries + 1) * 4;
    size_t next = table;
    for (size_t i = 0; i < entries; ++i) {
        be32(v, i == 1 ? 0 : uint32_t(next));
        if (i != 1) next += 36;
    }
    be32(v, 0xFFFFFFFF);
    for (size_t i = 0; i < entries; ++i) {
        if (i == 1) continue;
        be32(v, tag + uint32_t(i));
        for (int k = 0; k < 7; ++k) be32(v, 0);
        be32(v, 0xFFFFFFFF);
    }
    return v;
}

int main() {
    const auto base = motionFile(5, 3, 1000), ext = motionFile(3, 3, 9000);
    std::string error;
    expect(inspect(base, &error) && inspect(ext, &error), "synthetic files walk");
    std::vector<uint8_t> merged;
    expect(mergeMotions(base, ext, &merged, &error), "merge");
    auto info = inspect(merged, &error);
    expect(info && info->motions == 8 && info->bones == 3, "merged header");
    bool idsKept = true;
    for (uint32_t id = 0; id < 5; ++id) idsKept &= framesOfId(merged, id) == framesOfId(base, id);
    expect(idsKept, "every original runtime id plays the same motion");
    bool newIds = true;
    for (uint32_t j = 0; j < 3; ++j) newIds &= framesOfId(merged, 5 + j) == 9000 + j;
    expect(newIds, "extension motion j is runtime id base + j");
    expect(merged.size() == base.size() + ext.size() - 8, "no bytes lost");

    expect(!mergeMotions(base, motionFile(2, 4, 0), &merged, &error) && !error.empty(), "bone count mismatch refused");
    auto broken = ext;
    broken.pop_back();
    expect(!mergeMotions(base, broken, &merged, &error), "truncated extension refused");
    expect(!mergeMotions(std::vector<uint8_t>(base.begin(), base.begin() + 6), ext, &merged, &error), "short base refused");

    // Events: base 5 entries + extension 3 -> 8; offsets rebased, old blocks and new blocks intact.
    const auto bs = squFile(5, 100), es = squFile(3, 900);
    std::vector<uint8_t> ms;
    expect(eventEntries(bs, &error) == 5u && eventEntries(es, &error) == 3u, "event tables walk");
    expect(mergeEvents(bs, 5, es, 3, &ms, &error), "event merge");
    expect(eventEntries(ms, &error) == 8u, "merged table has 8 entries");
    bool blocks = true;
    for (uint32_t id = 0; id < 8; ++id) {
        const uint32_t o = rd32(ms, id * 4);
        const bool empty = id == 1 || id == 6;
        if (empty) blocks &= o == 0;
        else blocks &= o < ms.size() && rd32(ms, o) == (id < 5 ? 100 + id : 900 + (id - 5));
    }
    expect(blocks, "every entry points at its own block");
    expect(mergeEvents(bs, 5, {}, 3, &ms, &error) && eventEntries(ms, &error) == 8u && rd32(ms, 5 * 4) == 0,
           "extension without events: empty entries");
    expect(!mergeEvents(bs, 6, es, 3, &ms, &error), "table/motion count mismatch refused");
    auto badSqu = bs;
    badSqu[3] = 0xF0;  // first offset past the end
    expect(!mergeEvents(badSqu, 5, es, 3, &ms, &error), "offset past the end refused");
    if (failures) return 1;
    std::printf("anim sets: all tests passed\n");
    return 0;
}
