#pragma once
// System Link over Steam, through the Steam client the player already runs: nothing of
// Valve's is built in or shipped. The client library (steamclient64.dll / steamclient.so)
// is loaded from the Steam installation and its versioned interfaces are called through
// their vtables (slots from the Steamworks SDK's steam_api.json, kept in steam.cpp). The
// game runs as Spacewar (app 480), which every Steam account can run.
//
// Every Steam player gets a virtual address in 127.64.0.0/10 made from their SteamID (the
// same on every PC). The title binds its own; for every other player the bridge binds that
// player's address on the System Link ports (UDP 11000, 11001, 11004, presence 11010, TCP
// 11003) and carries what the title sends there through ISteamNetworkingMessages (NAT
// traversal, or Valve's relays): datagrams unreliable on channel 0, each TCP connection as
// a reliable stream on channel 1. On the far side the bridge delivers it from the sender's
// virtual address, so the title sees ordinary System Link peers.
//
// Steam friends running the game are found by rich presence; anyone else by friend code
// through an invisible Spacewar lobby carrying the code (when "findable" is on).
//
// TENCHU_STEAM_FAKE=<id> replaces Steam by a loopback transport for tests on one PC:
// player <id> (1-999) listens on UDP 127.0.0.1:(21000 + id); TENCHU_STEAM_FAKE_PEERS
// lists the others as "id:name,id:name" ("id:name@address" for a peer elsewhere, with
// TENCHU_STEAM_FAKE_BIND this copy's address, e.g. in separate Linux network namespaces).
#include <cstdint>
#include <string>

namespace tz::net::steam {

// Connects to the Steam client (or the fake transport) and starts the bridge. On success the
// title's address is this player's virtual address (net/config.h setBindAddress).
bool start(std::string& problem, bool findable = true);
bool running();

struct Status {
    bool running = false;
    bool fake = false;
    std::string persona;     // this player's Steam name
    uint64_t steamId = 0;
    uint32_t address = 0;    // virtual, network order
    int friendsPlaying = 0;  // Steam friends running the game
    bool findable = false;   // in an invisible lobby with the friend code
    std::string lookup;      // the last friend code search's result
};
Status status();

// Looks a friend code up among findable players (asynchronous; the player is added once found).
void findByCode(const std::string& code);

uint32_t virtualAddress(uint64_t steamId);  // network order

}  // namespace tz::net::steam
