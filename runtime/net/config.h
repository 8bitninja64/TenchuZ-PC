#pragma once
// How this game takes part in System Link, decided once at start: from the
// launcher's environment (TENCHU_SYSTEM_LINK, TENCHU_NET_BIND, TENCHU_NET_JOIN,
// TENCHU_NET_NAME, TENCHU_NET_MODE) or, without it, from TenchuZ.ini [multiplayer]
// (Esc > Multiplayer). Changes made in the menu apply at the next start.
#include <cstdint>
#include <string>
#include <vector>

namespace tz::net {

enum class Mode { Lan, Steam };

struct Options {
    bool enabled = false;
    Mode mode = Mode::Lan;
    std::string address = "auto";  // "auto" or an IPv4 address of this PC
    std::string name;              // online name; empty = the computer's user name
};

// An IPv4 address of this PC, with what it is.
struct Adapter {
    std::string name;     // the adapter's name ("Wi-Fi", "Tailscale", "eth0")
    uint32_t address = 0; // network order
    bool vpn = false;     // Tailscale, ZeroTier, Radmin VPN, Hamachi (by name or address range)
};
std::vector<Adapter> adapters();
std::string addressText(uint32_t address);  // network order -> "a.b.c.d"
uint32_t parseAddress(const std::string& text);  // "a.b.c.d" -> network order, 0 when invalid

// Winsock started (Windows; nothing elsewhere). Safe to call from any thread, any number of times.
bool socketsReady();

// Called once at start, before the title runs (app/main.cpp), with the [multiplayer] settings.
void configure(const Options& options);

// The resolved configuration (environment first, then configure()). Thread safe after start.
struct Resolved {
    bool requested = false;   // the player (or launcher) turned multiplayer on
    bool enabled = false;     // and it could start
    Mode mode = Mode::Lan;
    uint32_t bindAddress = 0; // network order: the address the title's sockets use
    std::string bindName;     // the adapter (or "Steam")
    std::string name;         // online name, at most 15 characters
    std::vector<uint32_t> joinAddresses;  // TENCHU_NET_JOIN: extra discovery targets
    std::string problem;      // why it could not start, for the menu and the log
    bool fromEnvironment = false;
};
const Resolved& resolved();
// The Steam mode sets the address once Steam has given this player its virtual address.
void setBindAddress(uint32_t address, const std::string& name);
void disable(const std::string& problem);

}  // namespace tz::net
