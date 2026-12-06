// Zip file mods: inflate (stored, fixed and dynamic Huffman blocks), zip reading, mapping of
// ISO-layout paths onto game paths, and installing only the files that differ from the game.
//   test_zip_mods <scratch dir>
#include "kernel/zip_mods.h"
#include "test_zip_mods_data.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using namespace tz::zipmods;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

static std::string lower(std::string s) {
    for (auto& c : s) c = char(tolower((unsigned char)c));
    return s;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: test_zip_mods <scratch dir>\n"); return 2; }
    const std::filesystem::path scratch = argv[1];
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch);

    // Raw deflate streams.
    struct Case { const uint8_t* packed; size_t packedSize; const uint8_t* raw; size_t rawSize; };
    const Case cases[] = {{kDeflate0, sizeof(kDeflate0), kRaw0, sizeof(kRaw0)},
                          {kDeflate1, sizeof(kDeflate1), kRaw1, sizeof(kRaw1)},
                          {kDeflate2, sizeof(kDeflate2), kRaw2, sizeof(kRaw2)}};
    for (const auto& c : cases) {
        std::vector<uint8_t> out;
        CHECK(inflate(c.packed, c.packedSize, out, c.rawSize));
        CHECK(out == std::vector<uint8_t>(c.raw, c.raw + c.rawSize));
        CHECK(!inflate(c.packed, c.packedSize, out, c.rawSize - 1));   // wrong expected size
        CHECK(!inflate(c.packed, c.packedSize / 2, out, c.rawSize));   // truncated
    }
    CHECK(crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u);

    // The player's game: disc paths in their own case.
    std::map<std::string, std::vector<uint8_t>> game = {
        {"default.xex", {1}},
        {"DATA/MODEL/FRONT/PLAYER/AM_W_00.X", {2, 3}},
        {"DATA/MOTION/player.m", {4}},
        {"DATA/MOTION/PLAYER.squ", {5}},
        {"DATA/MODEL/BIN/same.bin", std::vector<uint8_t>(kSame, kSame + sizeof(kSame))},
    };
    auto find = [&](const std::string& path) {
        for (auto it = game.begin(); it != game.end(); ++it)
            if (lower(it->first) == lower(path)) return it;
        return game.end();
    };
    GameAccess access;
    access.isFile = [&](const std::string& path) { return find(path) != game.end(); };
    access.read = [&](const std::string& path, std::vector<uint8_t>& data) {
        auto it = find(path);
        if (it == game.end()) return false;
        data = it->second;
        return true;
    };

    CHECK(gamePathFor("My Mod/MODEL/FRONT/PLAYER/AM_W_00.X", access.isFile) == "DATA/MODEL/FRONT/PLAYER/AM_W_00.X");
    CHECK(gamePathFor("My Mod/DATA/MOTION/PLAYER.squ", access.isFile) == "DATA/MOTION/PLAYER.squ");
    CHECK(gamePathFor("DATA/MOTION/player.m", access.isFile) == "DATA/MOTION/player.m");
    CHECK(gamePathFor("MOTION/player.m", access.isFile) == "DATA/MOTION/player.m");
    CHECK(gamePathFor("player.m", access.isFile).empty());               // too short to place
    CHECK(gamePathFor("My Mod/instructions.txt", access.isFile).empty());
    CHECK(gamePathFor("../DATA/MOTION/player.m", access.isFile).empty());  // never outside
    std::string root = "x";
    CHECK(gamePathFor("A/B/MOTION/player.m", access.isFile, &root) == "DATA/MOTION/player.m" && root == "A/B");
    CHECK(gamePathFor("DATA/MOTION/player.m", access.isFile, &root) == "DATA/MOTION/player.m" && root.empty());

    const auto zip = scratch / "My Mod.zip";
    std::ofstream(zip, std::ios::binary).write(reinterpret_cast<const char*>(kZip), sizeof(kZip));
    Archive archive;
    std::string error;
    CHECK(archive.open(zip, error));
    CHECK(archive.entries().size() == 7);
    CHECK(archive.entries().back().name == "Optional/MODEL/FRONT/PLAYER/am_w_00.x");  // backslashes

    const auto cache = scratch / "cache" / "My Mod";
    auto result = install(zip, cache, access);
    CHECK(result.ok);
    CHECK(!result.cached);
    CHECK(result.gameFiles == 5);   // the .X, player.m, PLAYER.squ, same.bin + Optional's .X
    CHECK(result.changed == 4);     // same.bin equals the game's
    CHECK(result.duplicates == 0);
    CHECK((result.roots == std::vector<std::string>{"My Mod", "Optional"}));
    std::vector<uint8_t> extracted;
    {
        std::ifstream x(cache / "0/DATA/MODEL/FRONT/PLAYER/AM_W_00.X", std::ios::binary);
        extracted.assign(std::istreambuf_iterator<char>(x), {});
    }
    CHECK(extracted == std::vector<uint8_t>(kDyn, kDyn + sizeof(kDyn)));
    CHECK(std::filesystem::exists(cache / "0/DATA/MOTION/player.m"));
    CHECK(std::filesystem::exists(cache / "0/DATA/MOTION/PLAYER.squ"));
    CHECK(!std::filesystem::exists(cache / "0/DATA/MODEL/BIN/same.bin"));
    CHECK(std::filesystem::exists(cache / "1/DATA/MODEL/FRONT/PLAYER/am_w_00.x"));

    result = install(zip, cache, access);  // unchanged zip: cache reused
    CHECK(result.ok && result.cached);
    CHECK((result.roots == std::vector<std::string>{"My Mod", "Optional"}));

    // A changed zip rebuilds the cache.
    std::filesystem::last_write_time(zip, std::filesystem::last_write_time(zip) + std::chrono::hours(1));
    std::filesystem::create_directories(cache / "stale");
    result = install(zip, cache, access);
    CHECK(result.ok && !result.cached && result.changed == 4);
    CHECK(!std::filesystem::exists(cache / "stale"));

    // Damaged archives fail cleanly.
    std::vector<uint8_t> broken(kZip, kZip + sizeof(kZip));
    broken[200] ^= 0x55;  // inside the first compressed file
    const auto bad = scratch / "bad.zip";
    std::ofstream(bad, std::ios::binary).write(reinterpret_cast<const char*>(broken.data()), std::streamsize(broken.size()));
    result = install(bad, scratch / "cache" / "bad", access);
    CHECK(!result.ok && !result.error.empty());
    std::ofstream(scratch / "notzip.zip") << "hello";
    CHECK(!archive.open(scratch / "notzip.zip", error));

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("zip mods: all checks passed\n");
    std::filesystem::remove_all(scratch);
    return 0;
}
