#include "net/identity.h"

#include "third_party/monocypher/monocypher.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>
#include <sys/stat.h>
#endif

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace tz {
std::filesystem::path userDataDirectory();
void logf(const char* format, ...);
}

namespace tz::net::identity {
namespace {

constexpr const char* kHeader = "tenchuz-identity-1";
constexpr const char* kAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  // Crockford base 32

std::mutex g_mutex;
Identity g_self;
std::array<uint8_t, 64> g_secret{};  // Monocypher's secret key: seed + public key
bool g_loaded = false;

void secureRandom(uint8_t* out, size_t size) {
#ifdef _WIN32
    if (BCryptGenRandom(nullptr, out, ULONG(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("BCryptGenRandom failed");
#else
    size_t done = 0;
    while (done < size) {
        const ssize_t n = getrandom(out + done, size - done, 0);
        if (n < 0) throw std::runtime_error("getrandom failed");
        done += size_t(n);
    }
#endif
}

std::filesystem::path keyPath() {
    if (const char* file = std::getenv("TENCHU_IDENTITY_FILE"); file && *file) return std::filesystem::u8path(file);
    return userDataDirectory() / "identity.key";
}

std::string utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

// The seed (32 bytes) from the key file; false when it is missing or unreadable.
bool readSeed(const std::filesystem::path& path, uint8_t seed[32]) {
    std::ifstream file(path);
    std::string header, seedText;
    if (!file || !std::getline(file, header) || !std::getline(file, seedText)) return false;
    while (!header.empty() && (header.back() == '\r' || header.back() == ' ')) header.pop_back();
    while (!seedText.empty() && (seedText.back() == '\r' || seedText.back() == ' ')) seedText.pop_back();
    return header == kHeader && unhex(seedText, seed, 32);
}

void writeSeed(const std::filesystem::path& path, const uint8_t seed[32]) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << kHeader << "\n" << hex(seed, 32) << "\n";
        file << "# Your Tenchu Z Recomp player identity (friend code and online player number).\n";
        file << "# Keep it private and keep a copy: a new file is a new player to your friends.\n";
        if (!file) throw std::runtime_error("cannot write " + utf8(path));
    }
#ifndef _WIN32
    chmod(temporary.c_str(), 0600);
#endif
    std::filesystem::rename(temporary, path, error);
    if (error) throw std::runtime_error("cannot write " + utf8(path) + ": " + error.message());
}

void load() {
    if (g_loaded) return;
    const auto path = keyPath();
    uint8_t seed[32]{};
    bool created = false;
    if (!readSeed(path, seed)) {
        std::error_code error;
        if (std::filesystem::exists(path, error)) {
            // Never overwrite a key file we cannot read: keep it aside.
            auto aside = path;
            aside += ".unreadable";
            std::filesystem::rename(path, aside, error);
            logf("[identity] %s is unreadable; kept as identity.key.unreadable, making a new identity", utf8(path).c_str());
        }
        secureRandom(seed, sizeof(seed));
        writeSeed(path, seed);
        created = true;
    }
    uint8_t seedCopy[32];
    std::memcpy(seedCopy, seed, 32);
    crypto_eddsa_key_pair(g_secret.data(), g_self.publicKey.data(), seedCopy);  // wipes seedCopy
    crypto_wipe(seed, sizeof(seed));
    g_self.id = idFromKey(g_self.publicKey);
    g_self.code = codeFromId(g_self.id);
    g_self.xuid = xuidFromId(g_self.id);
    g_self.file = utf8(path);
    g_self.created = created;
    g_loaded = true;
    logf("[identity] %s %s (friend code %s)", created ? "created" : "loaded", g_self.file.c_str(), g_self.code.c_str());
}

int digit(char c) {
    if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    if (c == 'I' || c == 'L') c = '1';
    if (c == 'O') c = '0';
    const char* at = std::strchr(kAlphabet, c);
    return c && at ? int(at - kAlphabet) : -1;
}

}  // namespace

const Identity& self() {
    std::lock_guard lock(g_mutex);
    load();
    return g_self;
}

Signature sign(const void* message, size_t size) {
    std::lock_guard lock(g_mutex);
    load();
    Signature signature{};
    crypto_eddsa_sign(signature.data(), g_secret.data(), static_cast<const uint8_t*>(message), size);
    return signature;
}

bool verify(const PublicKey& key, const void* message, size_t size, const Signature& signature) {
    return crypto_eddsa_check(signature.data(), key.data(), static_cast<const uint8_t*>(message), size) == 0;
}

PlayerId idFromKey(const PublicKey& key) {
    PlayerId id{};
    crypto_blake2b(id.data(), id.size(), key.data(), key.size());
    return id;
}

std::string codeFromId(const PlayerId& id) {
    // 40 bits = 8 digits of 5 bits, most significant first.
    uint64_t bits = 0;
    for (int i = 0; i < 5; ++i) bits = (bits << 8) | id[i];
    std::string code;
    for (int i = 7; i >= 0; --i) {
        code += kAlphabet[(bits >> (i * 5)) & 31];
        if (i == 4) code += '-';
    }
    return code;
}

uint64_t xuidFromId(const PlayerId& id) {
    // Offline-style XUIDs (0xE...) worked with the title's sessions; the low 32 bits name the player.
    uint32_t low = (uint32_t(id[0]) << 24) | (uint32_t(id[1]) << 16) | (uint32_t(id[2]) << 8) | id[3];
    if (!low) low = 1;
    return 0xE000000000000000ull | low;
}

std::string normalizeCode(const std::string& text) {
    std::string digits;
    for (char c : text) {
        if (c == '-' || c == ' ' || c == '\t') continue;
        const int d = digit(c);
        if (d < 0) return {};
        digits += kAlphabet[d];
    }
    if (digits.size() != 8) return {};
    return digits.substr(0, 4) + "-" + digits.substr(4);
}

std::string hex(const uint8_t* data, size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string text;
    text.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        text += digits[data[i] >> 4];
        text += digits[data[i] & 15];
    }
    return text;
}

bool unhex(const std::string& text, uint8_t* out, size_t size) {
    if (text.size() != size * 2) return false;
    auto value = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < size; ++i) {
        const int high = value(text[2 * i]), low = value(text[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = uint8_t(high << 4 | low);
    }
    return true;
}

}  // namespace tz::net::identity
