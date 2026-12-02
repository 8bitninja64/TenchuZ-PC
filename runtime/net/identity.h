#pragma once
// The player's persistent online identity: an Ed25519 key pair made on the first
// start and kept in the user folder (identity.key). Everything else follows from
// the public key, so it is the same on the LAN, over a VPN and over Steam, and it
// survives address changes:
//   Player ID   BLAKE2b-128 of the public key
//   friend code the Player ID's first 40 bits in Crockford base 32, "XXXX-XXXX"
//   XUID        the title's online player number, from the Player ID
// Presence packets are signed with the key, so nobody else can speak for a player.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace tz::net::identity {

using PublicKey = std::array<uint8_t, 32>;
using PlayerId = std::array<uint8_t, 16>;
using Signature = std::array<uint8_t, 64>;

struct Identity {
    PublicKey publicKey{};
    PlayerId id{};
    std::string code;   // "XXXX-XXXX"
    uint64_t xuid = 0;
    std::string file;   // where the key lives (UTF-8)
    bool created = false;  // made on this start
};

// Loads the key (TENCHU_IDENTITY_FILE, else <user folder>/identity.key), making it on the
// first call when there is none. Thread safe.
const Identity& self();
Signature sign(const void* message, size_t size);
bool verify(const PublicKey& key, const void* message, size_t size, const Signature& signature);

PlayerId idFromKey(const PublicKey& key);
std::string codeFromId(const PlayerId& id);
uint64_t xuidFromId(const PlayerId& id);
// "abcd efgh", "ABCD-EFGH", with I/L read as 1 and O as 0 (Crockford). Empty when invalid.
std::string normalizeCode(const std::string& text);

std::string hex(const uint8_t* data, size_t size);
bool unhex(const std::string& text, uint8_t* out, size_t size);

}  // namespace tz::net::identity
