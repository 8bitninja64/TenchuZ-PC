// Zip file mods (see zip_mods.h). The inflater is a small canonical-Huffman decoder with a
// 9-bit lookup table for the common short codes.
#include "zip_mods.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

namespace tz::zipmods {

namespace {

std::array<uint32_t, 256> makeCrcTable() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    return table;
}

struct Bits {
    const uint8_t* data;
    size_t size;
    size_t position = 0;
    uint64_t buffer = 0;
    int count = 0;      // bits in buffer, including zero padding past the end
    int padded = 0;     // zero bytes added past the end (lets a lookup always peek)

    void refill() {
        while (count <= 56) {
            if (position < size) buffer |= uint64_t(data[position++]) << count;
            else ++padded;
            count += 8;
        }
    }
    // True once bits past the end of the data were consumed.
    bool overrun() const { return count < padded * 8; }
    bool take(int n, uint32_t& value) {
        if (count < n) refill();
        value = n ? uint32_t(buffer & ((uint64_t(1) << n) - 1)) : 0;
        buffer >>= n;
        count -= n;
        return !overrun();
    }
};

constexpr int kFastBits = 9;

struct Huffman {
    uint16_t counts[16]{};
    uint16_t symbols[288]{};
    uint16_t fast[1 << kFastBits]{};  // symbol << 4 | length, 0 = longer code

    bool build(const uint8_t* lengths, int n) {
        std::memset(counts, 0, sizeof(counts));
        std::memset(fast, 0, sizeof(fast));
        for (int i = 0; i < n; ++i) ++counts[lengths[i]];
        counts[0] = 0;
        int left = 1;
        for (int length = 1; length < 16; ++length) {
            left = (left << 1) - counts[length];
            if (left < 0) return false;  // over-subscribed
        }
        uint16_t offsets[16]{};
        for (int length = 1; length < 15; ++length) offsets[length + 1] = offsets[length] + counts[length];
        for (int i = 0; i < n; ++i)
            if (lengths[i]) symbols[offsets[lengths[i]]++] = uint16_t(i);
        // Canonical codes, bit-reversed into the lookup table.
        uint32_t next[16]{};
        uint32_t code = 0;
        for (int length = 1; length < 16; ++length) {
            code = (code + counts[length - 1]) << 1;
            next[length] = code;
        }
        for (int i = 0; i < n; ++i) {
            const int length = lengths[i];
            if (!length) continue;
            const uint32_t value = next[length]++;
            if (length > kFastBits) continue;
            uint32_t reversed = 0;
            for (int b = 0; b < length; ++b) reversed |= ((value >> b) & 1) << (length - 1 - b);
            for (uint32_t fill = reversed; fill < (1u << kFastBits); fill += 1u << length)
                fast[fill] = uint16_t(i << 4 | length);
        }
        return true;
    }

    int decode(Bits& bits) const {
        if (bits.count < 15) bits.refill();
        if (const uint16_t hit = fast[bits.buffer & ((1u << kFastBits) - 1)]) {
            const int length = hit & 15;
            bits.buffer >>= length;
            bits.count -= length;
            return bits.overrun() ? -1 : hit >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int length = 1; length < 16; ++length) {
            uint32_t bit;
            if (!bits.take(1, bit)) return -1;
            code |= int(bit);
            const int count = counts[length];
            if (code - count < first) return symbols[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }
};

constexpr uint16_t kLengthBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                      35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                      3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistanceBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                        6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

bool inflateCodes(Bits& bits, std::vector<uint8_t>& out, const Huffman& lengths, const Huffman& distances,
                  size_t limit) {
    for (;;) {
        const int symbol = lengths.decode(bits);
        if (symbol < 0) return false;
        if (symbol < 256) {
            if (out.size() >= limit) return false;
            out.push_back(uint8_t(symbol));
            continue;
        }
        if (symbol == 256) return true;
        const int l = symbol - 257;
        if (l >= 29) return false;
        uint32_t extra;
        if (!bits.take(kLengthExtra[l], extra)) return false;
        const size_t length = kLengthBase[l] + extra;
        const int d = distances.decode(bits);
        if (d < 0 || d >= 30) return false;
        if (!bits.take(kDistanceExtra[d], extra)) return false;
        const size_t distance = kDistanceBase[d] + extra;
        if (distance > out.size() || out.size() + length > limit) return false;
        const size_t from = out.size() - distance;
        for (size_t i = 0; i < length; ++i) out.push_back(out[from + i]);
    }
}

uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0] | p[1] << 8 | p[2] << 16) | uint32_t(p[3]) << 24; }

std::string text(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(u8.begin(), u8.end());
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(tolower(c)); });
    return text;
}

}  // namespace

uint32_t crc32(const uint8_t* data, size_t size) {
    static const auto table = makeCrcTable();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

bool inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t expected) {
    out.clear();
    out.reserve(expected);
    Bits bits{data, size};
    uint32_t last = 0;
    do {
        uint32_t type;
        if (!bits.take(1, last) || !bits.take(2, type)) return false;
        if (type == 0) {
            bits.take(bits.count % 8, type);  // to the byte boundary
            uint32_t length, inverse;
            if (!bits.take(16, length) || !bits.take(16, inverse) || (length ^ 0xFFFF) != inverse) return false;
            if (out.size() + length > expected) return false;
            for (uint32_t i = 0; i < length; ++i) {
                uint32_t byte;
                if (!bits.take(8, byte)) return false;
                out.push_back(uint8_t(byte));
            }
        } else if (type == 1) {
            static const auto fixed = [] {
                std::pair<Huffman, Huffman> tables;
                uint8_t lengths[288];
                for (int i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                tables.first.build(lengths, 288);
                uint8_t distances[30];
                std::fill(std::begin(distances), std::end(distances), uint8_t(5));
                tables.second.build(distances, 30);
                return tables;
            }();
            if (!inflateCodes(bits, out, fixed.first, fixed.second, expected)) return false;
        } else if (type == 2) {
            uint32_t literals, distanceCount, codeCount;
            if (!bits.take(5, literals) || !bits.take(5, distanceCount) || !bits.take(4, codeCount)) return false;
            literals += 257;
            distanceCount += 1;
            codeCount += 4;
            if (literals > 286 || distanceCount > 30) return false;
            static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t codeLengths[19]{};
            for (uint32_t i = 0; i < codeCount; ++i) {
                uint32_t length;
                if (!bits.take(3, length)) return false;
                codeLengths[kOrder[i]] = uint8_t(length);
            }
            Huffman codeTable;
            if (!codeTable.build(codeLengths, 19)) return false;
            uint8_t lengths[316]{};
            uint32_t index = 0;
            while (index < literals + distanceCount) {
                const int symbol = codeTable.decode(bits);
                if (symbol < 0) return false;
                if (symbol < 16) {
                    lengths[index++] = uint8_t(symbol);
                    continue;
                }
                uint32_t repeat;
                uint8_t value = 0;
                if (symbol == 16) {
                    if (index == 0 || !bits.take(2, repeat)) return false;
                    value = lengths[index - 1];
                    repeat += 3;
                } else if (symbol == 17) {
                    if (!bits.take(3, repeat)) return false;
                    repeat += 3;
                } else {
                    if (!bits.take(7, repeat)) return false;
                    repeat += 11;
                }
                if (index + repeat > literals + distanceCount) return false;
                while (repeat--) lengths[index++] = value;
            }
            if (!lengths[256]) return false;
            Huffman lengthTable, distanceTable;
            if (!lengthTable.build(lengths, int(literals)) ||
                !distanceTable.build(lengths + literals, int(distanceCount)))
                return false;
            if (!inflateCodes(bits, out, lengthTable, distanceTable, expected)) return false;
        } else {
            return false;
        }
    } while (!last);
    return out.size() == expected;
}

bool Archive::open(const std::filesystem::path& path, std::string& error) {
    path_ = path;
    entries_.clear();
    std::ifstream file(path, std::ios::binary);
    if (!file) { error = "cannot open"; return false; }
    file.seekg(0, std::ios::end);
    const uint64_t size = uint64_t(file.tellg());
    const uint64_t tail = std::min<uint64_t>(size, 0xFFFF + 22);
    std::vector<uint8_t> end(tail);
    file.seekg(std::streamoff(size - tail));
    file.read(reinterpret_cast<char*>(end.data()), std::streamsize(tail));
    if (!file || tail < 22) { error = "not a zip file"; return false; }
    size_t eocd = std::string::npos;
    for (size_t i = tail - 22 + 1; i-- > 0;)
        if (le32(&end[i]) == 0x06054B50) { eocd = i; break; }
    if (eocd == std::string::npos) { error = "not a zip file (no end of central directory)"; return false; }
    const uint8_t* e = &end[eocd];
    const uint32_t count = le16(e + 10), directorySize = le32(e + 12), directoryOffset = le32(e + 16);
    if (count == 0xFFFF || directorySize == 0xFFFFFFFFu || directoryOffset == 0xFFFFFFFFu) {
        error = "ZIP64 archives are not supported (repack it as a normal zip)";
        return false;
    }
    if (uint64_t(directoryOffset) + directorySize > size) { error = "damaged zip (central directory)"; return false; }
    std::vector<uint8_t> directory(directorySize);
    file.seekg(directoryOffset);
    file.read(reinterpret_cast<char*>(directory.data()), directorySize);
    if (!file) { error = "cannot read the central directory"; return false; }
    size_t at = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (at + 46 > directory.size() || le32(&directory[at]) != 0x02014B50) {
            error = "damaged zip (central directory entry)";
            return false;
        }
        const uint8_t* h = &directory[at];
        Entry entry;
        entry.flags = le16(h + 8);
        entry.method = le16(h + 10);
        entry.crc = le32(h + 16);
        entry.compressedSize = le32(h + 20);
        entry.size = le32(h + 24);
        const uint16_t nameLength = le16(h + 28), extraLength = le16(h + 30), commentLength = le16(h + 32);
        entry.localOffset = le32(h + 42);
        if (at + 46 + nameLength > directory.size()) { error = "damaged zip (name)"; return false; }
        entry.name.assign(reinterpret_cast<const char*>(h + 46), nameLength);
        std::replace(entry.name.begin(), entry.name.end(), '\\', '/');
        if (entry.compressedSize == 0xFFFFFFFFu || entry.size == 0xFFFFFFFFu || entry.localOffset == 0xFFFFFFFFu) {
            error = "ZIP64 archives are not supported (repack it as a normal zip)";
            return false;
        }
        entries_.push_back(std::move(entry));
        at += 46 + nameLength + extraLength + commentLength;
    }
    return true;
}

bool Archive::extract(const Entry& entry, std::vector<uint8_t>& data, std::string& error) const {
    if (entry.flags & 1) { error = "encrypted"; return false; }
    if (entry.method != 0 && entry.method != 8) { error = "compression method " + std::to_string(entry.method) + " (only stored and deflate)"; return false; }
    std::ifstream file(path_, std::ios::binary);
    uint8_t local[30];
    file.seekg(std::streamoff(entry.localOffset));
    file.read(reinterpret_cast<char*>(local), 30);
    if (!file || le32(local) != 0x04034B50) { error = "damaged zip (local header)"; return false; }
    file.seekg(std::streamoff(entry.localOffset + 30 + le16(local + 26) + le16(local + 28)));
    std::vector<uint8_t> packed(size_t(entry.compressedSize));
    file.read(reinterpret_cast<char*>(packed.data()), std::streamsize(packed.size()));
    if (!file) { error = "damaged zip (data)"; return false; }
    if (entry.method == 0) {
        if (entry.compressedSize != entry.size) { error = "damaged zip (stored size)"; return false; }
        data = std::move(packed);
    } else if (!inflate(packed.data(), packed.size(), data, size_t(entry.size))) {
        error = "damaged zip (deflate data)";
        return false;
    }
    if (crc32(data.data(), data.size()) != entry.crc) { error = "damaged zip (CRC mismatch)"; return false; }
    return true;
}

std::string gamePathFor(const std::string& entryName, const std::function<bool(const std::string&)>& isGameFile,
                        std::string* root) {
    std::vector<std::string> parts;
    std::stringstream stream(entryName);
    for (std::string part; std::getline(stream, part, '/');) {
        if (part.empty() || part == ".") continue;
        if (part == "..") return {};
        parts.push_back(part);
    }
    for (size_t first = 0; first < parts.size(); ++first) {
        std::string path;
        for (size_t i = first; i < parts.size(); ++i) path += (path.empty() ? "" : "/") + parts[i];
        std::string found;
        if (isGameFile(path)) found = path;
        else if (lower(parts[first]) != "data" && isGameFile("DATA/" + path)) found = "DATA/" + path;
        if (found.empty()) continue;
        if (root) {
            root->clear();
            for (size_t i = 0; i < first; ++i) *root += (root->empty() ? "" : "/") + parts[i];
        }
        return found;
    }
    return {};
}

InstallResult install(const std::filesystem::path& zip, const std::filesystem::path& cacheDirectory,
                      const GameAccess& game) {
    InstallResult result;
    std::error_code ec;
    const auto zipSize = std::filesystem::file_size(zip, ec);
    // 64-bit for the stamp: some C++ libraries (Android's) count file time in __int128.
    const auto zipTime = static_cast<long long>(std::filesystem::last_write_time(zip, ec).time_since_epoch().count());
    if (ec) { result.error = "cannot read: " + ec.message(); return result; }
    std::filesystem::path stampPath = cacheDirectory;
    stampPath += ".source";
    std::ostringstream stamp;
    stamp << "tenchuz-zip-mod 2 " << zipSize << ' ' << zipTime << '\n';
    {
        std::ifstream existing(stampPath, std::ios::binary);
        std::string first;
        if (existing && std::getline(existing, first) && first + '\n' == stamp.str() &&
            std::filesystem::is_directory(cacheDirectory, ec)) {
            for (std::string line; std::getline(existing, line);)
                if (line.rfind("root\t", 0) == 0) result.roots.push_back(line.substr(5));
            result.ok = result.cached = true;
            return result;
        }
    }
    Archive archive;
    if (!archive.open(zip, result.error)) return result;
    std::filesystem::remove(stampPath, ec);
    std::filesystem::remove_all(cacheDirectory, ec);
    if (ec) { result.error = "cannot clear " + text(cacheDirectory) + ": " + ec.message(); return result; }
    std::filesystem::create_directories(cacheDirectory, ec);
    if (ec) { result.error = "cannot create " + text(cacheDirectory) + ": " + ec.message(); return result; }
    std::map<std::string, bool> seen;  // root index + lower-case game path
    std::vector<uint8_t> data, original;
    for (const auto& entry : archive.entries()) {
        if (entry.directory()) continue;
        std::string root;
        const std::string target = gamePathFor(entry.name, game.isFile, &root);
        if (target.empty()) continue;
        size_t index = std::find(result.roots.begin(), result.roots.end(), root) - result.roots.begin();
        if (index == result.roots.size()) result.roots.push_back(root);
        if (!seen.emplace(std::to_string(index) + '/' + lower(target), true).second) { ++result.duplicates; continue; }
        ++result.gameFiles;
        std::string error;
        if (!archive.extract(entry, data, error)) { result.error = entry.name + ": " + error; return result; }
        if (game.read(target, original) && original == data) continue;
        const auto out = cacheDirectory / std::to_string(index) / std::filesystem::path(std::u8string(target.begin(), target.end()));
        std::filesystem::create_directories(out.parent_path(), ec);
        std::ofstream file(out, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        if (!file) { result.error = "cannot write " + text(out); return result; }
        ++result.changed;
    }
    for (const auto& root : result.roots) stamp << "root\t" << root << '\n';
    std::ofstream(stampPath, std::ios::binary) << stamp.str();
    result.ok = true;
    return result;
}

}  // namespace tz::zipmods
