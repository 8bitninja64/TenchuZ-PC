#pragma once
// Presence: finding other players, friends and invites, beside the title's own System Link.
//
// Every game with multiplayer on announces itself on UDP 11010 (HELLO, signed with the
// player's key, net/identity.h) to the LAN broadcast address, its friends' and the known
// players' addresses, and answers what it hears (HERE). Players are kept by Player ID, so
// one player reachable at several addresses (LAN, VPN, Steam) is one entry. The title's
// System Link search then also goes to every known player's address (imports_net.cpp),
// which is how a friend's game appears in Search for Game without typing an address.
// An invite is a signed message to one player: their game shows a notice and, once
// accepted, searches the inviter first.
#include "net/identity.h"

#include <cstdint>
#include <string>
#include <vector>

namespace tz::net::presence {

constexpr uint16_t kPort = 11010;

enum class Via { Lan, Vpn, Steam, ThisPc };
const char* viaName(Via via);
Via classify(uint32_t address);  // network order

struct Endpoint {
    uint32_t address = 0;  // network order
    Via via = Via::Lan;
    int64_t lastSeenMs = 0;
};

struct Player {
    identity::PlayerId id{};
    bool idKnown = false;   // a friend added by code or address is known by code until first heard
    std::string name, code, version;
    std::vector<Endpoint> endpoints;  // freshest first
    bool online = false;    // heard in the last 20 s
    bool hosting = false;   // hosts a System Link game
    bool isFriend = false;
    bool invitedThem = false;  // we invited them and they have not answered
    int64_t lastSeenMs = 0;
};

struct Invite {
    identity::PlayerId from{};
    std::string name, code;
    uint32_t inviteId = 0;
    int64_t receivedMs = 0;
    bool accepted = false;
};

// Starts the service (multiplayer on); version is this build's (sent so players see mismatches).
void start(const std::string& version);
bool running();
void setFast(bool fast);  // Esc > Multiplayer open: announce every 2 s instead of 6 s

std::vector<Player> players();          // friends (also offline) and players heard, by name
std::vector<uint32_t> discoveryTargets();  // where the title's System Link search should go

// A friend code ("ABCD-EFGH") or an IPv4 address typed by the player. A code is added as a
// friend (found once it is heard); an address is greeted at once. Returns what happened.
std::string add(const std::string& codeOrAddress);
void setFriend(const identity::PlayerId& id, const std::string& code, bool isFriend);
std::string invite(const identity::PlayerId& id);

bool pendingInvite(Invite& out);
void answerInvite(bool accept);
// A short message for the screen (invites, answers), and how long ago it was set.
bool notice(std::string& text, int64_t& ageMs);

// The title hosts (it listens on its System Link port) or stopped hosting.
void setHosting(bool hosting);
// Steam players at their virtual addresses (net/steam.h); the list replaces the previous one.
struct SteamPeer {
    uint32_t address = 0;  // virtual, network order
    std::string name;
};
void setSteamPeers(const std::vector<SteamPeer>& peers);

// Packet encoding, exposed for tests.
std::vector<uint8_t> encode(uint8_t type, const std::string& fields, int64_t unixSeconds);
bool decode(const uint8_t* data, size_t size, int64_t nowUnixSeconds, uint8_t& type, identity::PublicKey& key,
            std::string& fields);

}  // namespace tz::net::presence
