#pragma once
// Zip file mods: mods/files/<name>.zip is a mod as it was downloaded. Many Tenchu Z mods are
// published for ISO rebuilding: a folder of game files (MODEL/..., DATA/MODEL/..., often under
// a top folder). The files of such an archive that differ from the player's game are extracted
// once into a cache folder, which then works like any other file-mod folder.
// No dependency on the kernel: tools/test_zip_mods.cpp tests this file on its own.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tz::zipmods {

uint32_t crc32(const uint8_t* data, size_t size);
// Raw deflate (RFC 1951) of `size` bytes into `out` (cleared first); false on corrupt data or
// when the result is not `expected` bytes long.
bool inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t expected);

struct Entry {
    std::string name;  // '/' separated
    uint16_t method = 0;  // 0 stored, 8 deflated
    uint16_t flags = 0;
    uint32_t crc = 0;
    uint64_t compressedSize = 0, size = 0, localOffset = 0;
    bool directory() const { return !name.empty() && name.back() == '/'; }
};

class Archive {
public:
    bool open(const std::filesystem::path& path, std::string& error);
    const std::vector<Entry>& entries() const { return entries_; }
    // Decompresses one file and checks its CRC.
    bool extract(const Entry& entry, std::vector<uint8_t>& data, std::string& error) const;

private:
    std::filesystem::path path_;
    std::vector<Entry> entries_;
};

// The game file (path relative to the disc root) an archive entry replaces: the longest
// trailing part of the entry's path that names a game file, as it is or under DATA/.
// "" when there is none (read-me files, pictures, unknown files). `root` receives the part of
// the entry's path before it (the zip's folder for that copy of the file, "" at the top).
std::string gamePathFor(const std::string& entryName, const std::function<bool(const std::string&)>& isGameFile,
                        std::string* root = nullptr);

struct GameAccess {
    std::function<bool(const std::string&)> isFile;  // relative path, any case
    std::function<bool(const std::string&, std::vector<uint8_t>&)> read;
};

struct InstallResult {
    bool ok = false;
    bool cached = false;      // the cache already matched this archive
    size_t gameFiles = 0;     // entries that name a game file
    size_t changed = 0;       // of those, files that differ from the game (extracted)
    size_t duplicates = 0;    // later entries for a game file the same root already gave
    // The zip's folders that hold game files (see gamePathFor): root i's changed files are in
    // <cache>/<i>/<disc path>. Several roots are usually variants ("Optional", "Main").
    std::vector<std::string> roots;
    std::string error;
};

// Makes `cacheDirectory` hold the archive's changed game files, by root, at their disc paths.
// The cache is rebuilt only when the archive's size or time changed (stamp file
// <cacheDirectory>.source next to the folder, which also lists the roots).
InstallResult install(const std::filesystem::path& zip, const std::filesystem::path& cacheDirectory,
                      const GameAccess& game);

}  // namespace tz::zipmods
