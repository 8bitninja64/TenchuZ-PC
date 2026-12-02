#include "net/config.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace tz {
void logf(const char* format, ...);
}

namespace tz::net {
namespace {

std::mutex g_mutex;
Resolved g_resolved;
bool g_configured = false;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

bool vpnName(const std::string& name) {
    const std::string n = lower(name);
    for (const char* key : {"tailscale", "zerotier", "radmin", "hamachi", "wireguard", "wg0", "ztn", "zt"})
        if (n.rfind(key, 0) == 0 || (std::strlen(key) > 3 && n.find(key) != std::string::npos)) return true;
    return false;
}

bool vpnAddress(uint32_t networkOrder) {
    const uint32_t a = ntohl(networkOrder);
    return (a & 0xFFC00000u) == 0x64400000u  // 100.64.0.0/10: Tailscale (CGNAT range)
           || (a >> 24) == 26                // Radmin VPN
           || (a >> 24) == 25;               // Hamachi
}

// Online names: what the game's font shows, at most 15 characters.
std::string cleanName(const std::string& text) {
    std::string name;
    for (char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '_' || c == '-' || c == '.') name += c;
        if (name.size() == 15) break;
    }
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    return name;
}

std::string userName() {
#ifdef _WIN32
    char buffer[256]{};
    DWORD size = sizeof(buffer);
    if (GetUserNameA(buffer, &size)) return buffer;
    return {};
#else
    const char* user = std::getenv("USER");
    return user ? user : "";
#endif
}

const char* env(const char* name) {
    const char* value = std::getenv(name);
    return value && *value ? value : nullptr;
}

// The address "auto" stands for: a VPN adapter (reaches friends at home and away), else
// the first LAN adapter.
const Adapter* pickAutomatic(const std::vector<Adapter>& list) {
    for (const auto& a : list)
        if (a.vpn) return &a;
    return list.empty() ? nullptr : &list.front();
}

}  // namespace

bool socketsReady() {
#ifdef _WIN32
    static const bool ready = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
#else
    return true;
#endif
}

std::string addressText(uint32_t address) {
    char text[INET_ADDRSTRLEN]{};
    in_addr ip{};
    ip.s_addr = address;
    inet_ntop(AF_INET, &ip, text, sizeof(text));
    return text;
}

uint32_t parseAddress(const std::string& text) {
    in_addr ip{};
    return inet_pton(AF_INET, text.c_str(), &ip) == 1 ? ip.s_addr : 0;
}

std::vector<Adapter> adapters() {
    std::vector<Adapter> list;
#ifdef _WIN32
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && rc == ERROR_BUFFER_OVERFLOW; ++tries) {
        buffer.resize(size);
        rc = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (rc != NO_ERROR) return list;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        char name[256]{};
        WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof(name) - 1, nullptr, nullptr);
        char description[256]{};
        WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, description, sizeof(description) - 1, nullptr, nullptr);
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
            const uint32_t ip = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr;
            if ((ntohl(ip) >> 16) == 0xA9FE) continue;  // 169.254: no DHCP answer, unusable
            list.push_back({name, ip, vpnName(name) || vpnName(description) || vpnAddress(ip)});
        }
    }
#else
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0) return list;
    for (ifaddrs* a = all; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET) continue;
        if ((a->ifa_flags & IFF_LOOPBACK) || !(a->ifa_flags & IFF_UP)) continue;
        const uint32_t ip = reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr;
        if ((ntohl(ip) >> 16) == 0xA9FE) continue;
        list.push_back({a->ifa_name, ip, vpnName(a->ifa_name) || vpnAddress(ip)});
    }
    freeifaddrs(all);
#endif
    return list;
}

void configure(const Options& options) {
    std::lock_guard lock(g_mutex);
    if (g_configured) return;
    g_configured = true;
    Resolved r;
    const char* systemLink = env("TENCHU_SYSTEM_LINK");
    r.fromEnvironment = systemLink != nullptr;
    r.requested = r.fromEnvironment ? std::strcmp(systemLink, "1") == 0 : options.enabled;
    r.mode = options.mode;
    if (const char* mode = env("TENCHU_NET_MODE")) r.mode = lower(mode) == "steam" ? Mode::Steam : Mode::Lan;
    r.name = cleanName(env("TENCHU_NET_NAME") ? env("TENCHU_NET_NAME") : options.name);
    if (r.name.empty()) r.name = cleanName(userName());
    if (r.name.empty()) r.name = "Ninja";
    if (const char* join = env("TENCHU_NET_JOIN"))
        if (const uint32_t ip = parseAddress(join)) r.joinAddresses.push_back(ip);
    if (r.requested && r.mode == Mode::Lan) {
        const std::string wanted = env("TENCHU_NET_BIND") ? env("TENCHU_NET_BIND") : options.address;
        if (wanted.empty() || lower(wanted) == "auto") {
            const auto list = adapters();
            if (const Adapter* a = pickAutomatic(list)) {
                r.bindAddress = a->address;
                r.bindName = a->name;
            } else {
                r.problem = "No network connection was found.";
            }
        } else if (const uint32_t ip = parseAddress(wanted)) {
            r.bindAddress = ip;
            for (const auto& a : adapters())
                if (a.address == ip) r.bindName = a.name;
            if (r.bindName.empty()) r.bindName = (ntohl(ip) >> 24) == 127 ? "this PC (test)" : "not found on this PC";
        } else {
            r.problem = "The address \"" + wanted + "\" is not an IPv4 address.";
        }
        r.enabled = r.bindAddress != 0;
    }
    // Steam: enabled once the Steam client gave this player its address (setBindAddress).
    g_resolved = r;
    logf("[net] multiplayer %s%s, mode %s, address %s (%s), name \"%s\"%s%s", r.requested ? "on" : "off",
         r.fromEnvironment ? " (launcher)" : "", r.mode == Mode::Steam ? "Steam" : "LAN/VPN",
         addressText(r.bindAddress).c_str(), r.bindName.c_str(), r.name.c_str(), r.problem.empty() ? "" : ": ",
         r.problem.c_str());
}

const Resolved& resolved() {
    {
        std::lock_guard lock(g_mutex);
        if (g_configured) return g_resolved;
    }
    configure({});  // tests and tools without a settings file: environment only
    return g_resolved;
}

void setBindAddress(uint32_t address, const std::string& name) {
    std::lock_guard lock(g_mutex);
    g_resolved.bindAddress = address;
    g_resolved.bindName = name;
    g_resolved.enabled = g_resolved.requested && address != 0;
    g_resolved.problem.clear();
}

void disable(const std::string& problem) {
    std::lock_guard lock(g_mutex);
    g_resolved.enabled = false;
    g_resolved.problem = problem;
    logf("[net] multiplayer off: %s", problem.c_str());
}

}  // namespace tz::net
