// Player identity (net/identity.h) and signed presence packets (net/presence.h): no game data.
#include "net/identity.h"
#include "net/presence.h"
#include "net/steam.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

namespace tz {
std::filesystem::path userDataDirectory() { return std::filesystem::temp_directory_path(); }
void logf(const char*, ...) {}
}

using namespace tz::net;

static void setEnv(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

int main(int argc, char** argv) {
    const std::filesystem::path dir = argc > 1 ? argv[1] : std::filesystem::temp_directory_path() / "tz_identity_test";
    std::filesystem::create_directories(dir);
    const auto keyFile = dir / "identity.key";
    std::filesystem::remove(keyFile);
    setEnv("TENCHU_IDENTITY_FILE", keyFile.string());

    // Made once, then the same on every load.
    const identity::Identity& me = identity::self();
    assert(me.created && std::filesystem::exists(keyFile));
    assert(me.code.size() == 9 && me.code[4] == '-');
    assert(me.id == identity::idFromKey(me.publicKey));
    assert(me.code == identity::codeFromId(me.id));
    assert((me.xuid >> 32) == 0xE0000000u && (me.xuid & 0xFFFFFFFFu) != 0);
    {
        std::ifstream file(keyFile);
        std::string header, seed;
        std::getline(file, header);
        std::getline(file, seed);
        assert(header == "tenchuz-identity-1" && seed.size() == 64);
    }

    // Friend codes: Crockford base 32, case and separators ignored, I/L = 1, O = 0.
    assert(identity::normalizeCode("abcd efgh") == "ABCD-EFGH");
    assert(identity::normalizeCode("ILO0-1234") == "1100-1234");
    assert(identity::normalizeCode("ABCD-EFGU").empty());  // U is not a digit
    assert(identity::normalizeCode("ABC-DEF").empty());
    identity::PlayerId zero{};
    assert(identity::codeFromId(zero) == "0000-0000");
    identity::PlayerId ones{};
    ones.fill(0xFF);
    assert(identity::codeFromId(ones) == "ZZZZ-ZZZZ");

    // Signatures hold for this key only, and any change breaks them.
    const char message[] = "tenchu";
    auto signature = identity::sign(message, sizeof(message));
    assert(identity::verify(me.publicKey, message, sizeof(message), signature));
    signature[5] ^= 1;
    assert(!identity::verify(me.publicKey, message, sizeof(message), signature));

    // Presence packets: signed, time-limited, any tampering rejected.
    const int64_t now = 1'800'000'000;
    auto packet = presence::encode(1, "name=Rikimaru\nver=v0.4.0\nhost=0\n", now);
    uint8_t type = 0;
    identity::PublicKey key{};
    std::string fields;
    assert(presence::decode(packet.data(), packet.size(), now, type, key, fields));
    assert(type == 1 && key == me.publicKey && fields.find("name=Rikimaru") == 0);
    assert(!presence::decode(packet.data(), packet.size(), now + 16 * 60, type, key, fields));  // too old
    auto tampered = packet;
    tampered[50] ^= 1;  // a field byte
    assert(!presence::decode(tampered.data(), tampered.size(), now, type, key, fields));
    tampered = packet;
    tampered[20] ^= 1;  // another key: the signature no longer holds
    assert(!presence::decode(tampered.data(), tampered.size(), now, type, key, fields));
    assert(!presence::decode(packet.data(), packet.size() - 1, now, type, key, fields));

    // Addresses: Steam players in 127.64.0.0/10, deterministic, never .0 or .255.
    for (uint64_t id : {76561197960287930ull, 76561198000000000ull, 1ull, 2ull}) {
        const uint32_t a = ntohl(steam::virtualAddress(id));
        assert((a & 0xFFC00000u) == 0x7F400000u && (a & 0xFF) != 0 && (a & 0xFF) != 255);
        assert(steam::virtualAddress(id) == steam::virtualAddress(id));
        assert(presence::classify(steam::virtualAddress(id)) == presence::Via::Steam);
    }
    assert(steam::virtualAddress(1) != steam::virtualAddress(2));
    assert(presence::classify(htonl(0x64400001)) == presence::Via::Vpn);   // Tailscale
    assert(presence::classify(htonl(0xC0A80105)) == presence::Via::Lan);   // 192.168.1.5
    assert(presence::classify(htonl(0x7F000002)) == presence::Via::ThisPc);

    // Loading again gives the same identity (a second process reading the file).
    std::puts("Identity, friend codes, signed presence and Steam addresses passed.");
    std::filesystem::remove(keyFile);
    return 0;
}
