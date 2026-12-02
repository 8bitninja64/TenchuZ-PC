#include "net/presence.h"

#include "net/config.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

namespace tz {
std::filesystem::path userDataDirectory();
void logf(const char* format, ...);
}

namespace tz::net::presence {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;
void closeSocket(Socket s) { closesocket(s); }
#else
using Socket = int;
constexpr Socket kInvalid = -1;
void closeSocket(Socket s) { close(s); }
#endif

enum : uint8_t { kHello = 1, kHere = 2, kInvite = 3, kAnswer = 4, kBye = 5 };
constexpr char kMagic[4] = {'T', 'Z', 'P', '1'};
constexpr size_t kHeader = 48, kSignature = 64, kMaxFields = 600;
constexpr int64_t kOnlineMs = 20000, kTargetMs = 60000, kManualMs = 10 * 60000;
constexpr size_t kMaxPlayers = 128;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
int64_t unixSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string idHex(const identity::PlayerId& id) { return identity::hex(id.data(), id.size()); }

std::string cleanText(const std::string& text, size_t max) {
    std::string out;
    for (char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || std::strchr(" _-.()", c)) out += c;
        if (out.size() == max) break;
    }
    return out.empty() ? "?" : out;
}

std::map<std::string, std::string> parseFields(const std::string& text) {
    std::map<std::string, std::string> fields;
    std::istringstream input(text);
    for (std::string line; std::getline(input, line);) {
        const size_t equals = line.find('=');
        if (equals != std::string::npos && fields.size() < 16) fields[line.substr(0, equals)] = line.substr(equals + 1);
    }
    return fields;
}

struct Peer {
    Player player;
    identity::PublicKey key{};
    bool keyKnown = false;
    std::vector<uint32_t> savedAddresses;  // friends: where they were last heard (friends.txt)
    int64_t lastReplyMs = 0;
    uint32_t inviteId = 0;  // our open invite to them
};

struct State {
    std::mutex mutex;
    std::map<std::string, Peer> peers;  // id hex, or "code:XXXX-XXXX" for a friend not heard yet
    std::map<uint32_t, int64_t> manual; // typed addresses not answered yet -> when typed
    std::vector<SteamPeer> steam;
    bool hosting = false;
    bool havePendingInvite = false;
    Invite pending;
    std::string noticeText;
    int64_t noticeMs = 0;
    std::string version;
    Socket socket = kInvalid;
    std::atomic<bool> fast{false}, running{false};
    std::atomic<bool> announceNow{false};
    std::thread thread;
};
State& state() {
    static State* s = new State();  // never destroyed: the thread may outlive static destruction
    return *s;
}

std::filesystem::path friendsFile() { return userDataDirectory() / "friends.txt"; }

void setNotice(State& s, const std::string& text) {
    s.noticeText = text;
    s.noticeMs = nowMs();
    logf("[presence] %s", text.c_str());
}

// friends.txt: one friend per line, "code<TAB>player id or -<TAB>addresses or -<TAB>name".
void saveFriends(State& s) {
    std::ofstream out(friendsFile(), std::ios::binary | std::ios::trunc);
    out << "# Tenchu Z Recomp friends (Esc > Multiplayer): code, player id, last addresses, name\n";
    for (const auto& [key, peer] : s.peers) {
        if (!peer.player.isFriend) continue;
        std::string addresses;
        std::vector<uint32_t> list = peer.savedAddresses;
        for (const auto& e : peer.player.endpoints)
            if (e.via != Via::Steam && std::find(list.begin(), list.end(), e.address) == list.end())
                list.insert(list.begin(), e.address);
        if (list.size() > 4) list.resize(4);
        for (uint32_t a : list) addresses += (addresses.empty() ? "" : ",") + addressText(a);
        out << peer.player.code << '\t' << (peer.player.idKnown ? idHex(peer.player.id) : "-") << '\t'
            << (addresses.empty() ? "-" : addresses) << '\t' << peer.player.name << '\n';
    }
}

void loadFriends(State& s) {
    std::ifstream in(friendsFile());
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> parts;
        std::istringstream fields(line);
        for (std::string part; std::getline(fields, part, '\t');) parts.push_back(part);
        if (parts.size() < 4) continue;
        const std::string code = identity::normalizeCode(parts[0]);
        if (code.empty()) continue;
        Peer peer;
        peer.player.code = code;
        peer.player.name = cleanText(parts[3], 15);
        peer.player.isFriend = true;
        std::string key = "code:" + code;
        if (identity::unhex(parts[1], peer.player.id.data(), peer.player.id.size()) &&
            identity::codeFromId(peer.player.id) == code) {
            peer.player.idKnown = true;
            key = idHex(peer.player.id);
        }
        std::istringstream addresses(parts[2]);
        for (std::string a; std::getline(addresses, a, ',');)
            if (const uint32_t ip = parseAddress(a)) peer.savedAddresses.push_back(ip);
        s.peers[key] = peer;
    }
}

std::vector<uint8_t> encodeFields(uint8_t type, const std::string& fields) {
    return encode(type, fields, unixSeconds());
}

std::string selfFields(const State& s) {
    std::string fields = "name=" + resolved().name + "\nver=" + s.version + "\nhost=" + (s.hosting ? "1" : "0") + "\n";
    return fields;
}

void sendTo(State& s, const std::vector<uint8_t>& packet, uint32_t address) {
    if (s.socket == kInvalid || !address) return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(kPort);
    to.sin_addr.s_addr = address;
    sendto(s.socket, reinterpret_cast<const char*>(packet.data()), int(packet.size()), 0,
           reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

// Everyone to greet: the LAN, the launcher's host, typed addresses, friends, known players.
std::vector<uint32_t> greetTargets(State& s, int64_t now) {
    std::vector<uint32_t> list;
    auto add = [&](uint32_t a) {
        if (a && a != resolved().bindAddress && list.size() < 96 && std::find(list.begin(), list.end(), a) == list.end())
            list.push_back(a);
    };
    if (resolved().mode == Mode::Lan && (ntohl(resolved().bindAddress) >> 24) != 127) add(INADDR_BROADCAST);
    for (uint32_t a : resolved().joinAddresses) add(a);
    for (auto it = s.manual.begin(); it != s.manual.end();) {
        if (now - it->second > kManualMs) it = s.manual.erase(it);
        else add((it++)->first);
    }
    for (const auto& p : s.steam) add(p.address);
    for (const auto& [key, peer] : s.peers) {
        for (const auto& e : peer.player.endpoints)
            if (now - e.lastSeenMs < kTargetMs || peer.player.isFriend) add(e.address);
        for (uint32_t a : peer.savedAddresses) add(a);
    }
    return list;
}

Peer* findById(State& s, const identity::PlayerId& id) {
    auto it = s.peers.find(idHex(id));
    return it == s.peers.end() ? nullptr : &it->second;
}

void handle(State& s, const uint8_t* data, size_t size, uint32_t from) {
    uint8_t type = 0;
    identity::PublicKey key{};
    std::string text;
    if (!decode(data, size, unixSeconds(), type, key, text)) return;
    const identity::PlayerId id = identity::idFromKey(key);
    const identity::Identity& me = identity::self();
    if (id == me.id) return;  // our own broadcast
    const auto fields = parseFields(text);
    const int64_t now = nowMs();
    const std::string hexId = idHex(id);
    auto it = s.peers.find(hexId);
    if (it == s.peers.end()) {
        if (s.peers.size() >= kMaxPlayers) return;
        Peer peer;
        peer.player.id = id;
        peer.player.idKnown = true;
        peer.player.code = identity::codeFromId(id);
        // A friend added by code: this is them.
        if (auto f = s.peers.find("code:" + peer.player.code); f != s.peers.end()) {
            peer.player.isFriend = true;
            peer.savedAddresses = f->second.savedAddresses;
            s.peers.erase(f);
            setNotice(s, "Friend " + peer.player.code + " found.");
        }
        it = s.peers.emplace(hexId, peer).first;
        logf("[presence] player %s (%s) at %s", peer.player.code.c_str(),
             fields.count("name") ? cleanText(fields.at("name"), 15).c_str() : "?", addressText(from).c_str());
    }
    Peer& peer = it->second;
    if (peer.keyKnown && peer.key != key) return;  // cannot happen for one id; guard anyway
    peer.key = key;
    peer.keyKnown = true;
    peer.player.idKnown = true;
    Player& p = peer.player;
    if (fields.count("name")) p.name = cleanText(fields.at("name"), 15);
    if (fields.count("ver")) p.version = cleanText(fields.at("ver"), 24);
    if (fields.count("host")) p.hosting = fields.at("host") == "1";
    p.lastSeenMs = now;
    if (type == kBye) {
        p.lastSeenMs = 0;
        p.hosting = false;
        return;
    }
    // The address it was heard from, freshest first.
    auto e = std::find_if(p.endpoints.begin(), p.endpoints.end(), [&](const Endpoint& x) { return x.address == from; });
    if (e == p.endpoints.end()) p.endpoints.push_back({from, classify(from), now});
    else e->lastSeenMs = now;
    std::sort(p.endpoints.begin(), p.endpoints.end(),
              [](const Endpoint& a, const Endpoint& b) { return a.lastSeenMs > b.lastSeenMs; });
    if (p.endpoints.size() > 6) p.endpoints.resize(6);
    s.manual.erase(from);
    if (p.isFriend) {
        auto& saved = peer.savedAddresses;
        if (classify(from) != Via::Steam && std::find(saved.begin(), saved.end(), from) == saved.end()) {
            saved.insert(saved.begin(), from);
            if (saved.size() > 4) saved.resize(4);
            saveFriends(s);
        }
    }
    const bool forMe = fields.count("to") && fields.at("to") == idHex(me.id);
    if (type == kHello && now - peer.lastReplyMs > 500) {
        peer.lastReplyMs = now;
        sendTo(s, encodeFields(kHere, selfFields(s)), from);
    } else if (type == kInvite && forMe) {
        const uint32_t inviteId = fields.count("inv") ? uint32_t(std::strtoul(fields.at("inv").c_str(), nullptr, 10)) : 0;
        s.pending = {id, p.name, p.code, inviteId, now, false};
        s.havePendingInvite = true;
        setNotice(s, p.name + " invites you to a System Link game: Esc > Multiplayer to answer.");
    } else if (type == kAnswer && forMe) {
        const uint32_t inviteId = fields.count("inv") ? uint32_t(std::strtoul(fields.at("inv").c_str(), nullptr, 10)) : 0;
        if (inviteId && inviteId == peer.inviteId) {
            peer.inviteId = 0;
            p.invitedThem = false;
            const bool accepted = fields.count("acc") && fields.at("acc") == "1";
            setNotice(s, p.name + (accepted ? " accepted: they will find your game in System Link > Search for Game."
                                            : " declined your invite."));
        }
    }
}

void loop() {
    State& s = state();
    int64_t lastHello = 0;
    std::vector<uint8_t> buffer(2048);
    while (s.running) {
        const int64_t now = nowMs();
        const int64_t interval = s.fast ? 2000 : 6000;
        if (now - lastHello >= interval || s.announceNow.exchange(false)) {
            lastHello = now;
            std::vector<uint32_t> targets;
            std::vector<uint8_t> hello;
            {
                std::lock_guard lock(s.mutex);
                targets = greetTargets(s, now);
                hello = encodeFields(kHello, selfFields(s));
            }
            for (uint32_t a : targets) sendTo(s, hello, a);
        }
#ifdef _WIN32
        WSAPOLLFD p{s.socket, POLLIN, 0};
        const int ready = WSAPoll(&p, 1, 200);
#else
        pollfd p{s.socket, POLLIN, 0};
        const int ready = poll(&p, 1, 200);
#endif
        if (ready <= 0) continue;
        sockaddr_in from{};
#ifdef _WIN32
        int length = sizeof(from);
#else
        socklen_t length = sizeof(from);
#endif
        const int n = int(recvfrom(s.socket, reinterpret_cast<char*>(buffer.data()), int(buffer.size()), 0,
                                   reinterpret_cast<sockaddr*>(&from), &length));
        if (n <= 0 || ntohs(from.sin_port) != kPort) continue;
        std::lock_guard lock(s.mutex);
        handle(s, buffer.data(), size_t(n), from.sin_addr.s_addr);
    }
}

}  // namespace

const char* viaName(Via via) {
    switch (via) {
    case Via::Lan: return "LAN";
    case Via::Vpn: return "VPN";
    case Via::Steam: return "Steam";
    case Via::ThisPc: return "this PC";
    }
    return "?";
}

Via classify(uint32_t address) {
    const uint32_t a = ntohl(address);
    if ((a & 0xFFC00000u) == 0x7F400000u) return Via::Steam;  // 127.64.0.0/10 (net/steam.h)
    if ((a >> 24) == 127) return Via::ThisPc;
    if ((a & 0xFFC00000u) == 0x64400000u || (a >> 24) == 26 || (a >> 24) == 25) return Via::Vpn;
    return Via::Lan;
}

std::vector<uint8_t> encode(uint8_t type, const std::string& fields, int64_t seconds) {
    const std::string body = fields.size() > kMaxFields ? fields.substr(0, kMaxFields) : fields;
    std::vector<uint8_t> packet(kHeader + body.size());
    std::memcpy(packet.data(), kMagic, 4);
    packet[4] = type;
    packet[5] = 1;
    packet[6] = uint8_t(body.size() >> 8);
    packet[7] = uint8_t(body.size());
    for (int i = 0; i < 8; ++i) packet[8 + i] = uint8_t(uint64_t(seconds) >> (56 - 8 * i));
    const auto& me = identity::self();
    std::memcpy(packet.data() + 16, me.publicKey.data(), 32);
    std::memcpy(packet.data() + kHeader, body.data(), body.size());
    const identity::Signature signature = identity::sign(packet.data(), packet.size());
    packet.insert(packet.end(), signature.begin(), signature.end());
    return packet;
}

bool decode(const uint8_t* data, size_t size, int64_t now, uint8_t& type, identity::PublicKey& key,
            std::string& fields) {
    if (size < kHeader + kSignature || std::memcmp(data, kMagic, 4) != 0 || data[5] != 1) return false;
    const size_t length = size_t(data[6]) << 8 | data[7];
    if (length > kMaxFields || size != kHeader + length + kSignature) return false;
    int64_t seconds = 0;
    for (int i = 0; i < 8; ++i) seconds = int64_t(uint64_t(seconds) << 8 | data[8 + i]);
    if (seconds < now - 15 * 60 || seconds > now + 15 * 60) return false;  // replayed or a wrong clock
    std::memcpy(key.data(), data + 16, 32);
    identity::Signature signature{};
    std::memcpy(signature.data(), data + kHeader + length, 64);
    if (!identity::verify(key, data, kHeader + length, signature)) return false;
    type = data[4];
    fields.assign(reinterpret_cast<const char*>(data + kHeader), length);
    return type >= kHello && type <= kBye;
}

void start(const std::string& version) {
    State& s = state();
    if (s.running || !resolved().enabled) return;
    s.version = version;
    if (!socketsReady()) {
        logf("[presence] no network (WSAStartup failed)");
        return;
    }
    {
        std::lock_guard lock(s.mutex);
        loadFriends(s);
    }
    s.socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s.socket == kInvalid) {
        logf("[presence] no socket");
        return;
    }
    int on = 1;
    setsockopt(s.socket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(kPort);
    local.sin_addr.s_addr = resolved().bindAddress;
    if (bind(s.socket, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        logf("[presence] cannot use UDP %s:%u (another copy of the game?)", addressText(local.sin_addr.s_addr).c_str(),
             unsigned(kPort));
        closeSocket(s.socket);
        s.socket = kInvalid;
        return;
    }
    s.running = true;
    s.thread = std::thread(loop);
    s.thread.detach();
    logf("[presence] on %s:%u as %s (%s)", addressText(local.sin_addr.s_addr).c_str(), unsigned(kPort),
         identity::self().code.c_str(), resolved().name.c_str());
}

bool running() { return state().running; }
void setFast(bool fast) {
    if (fast && !state().fast) state().announceNow = true;
    state().fast = fast;
}

std::vector<Player> players() {
    State& s = state();
    std::lock_guard lock(s.mutex);
    const int64_t now = nowMs();
    std::vector<Player> list;
    for (const auto& [key, peer] : s.peers) {
        Player p = peer.player;
        p.online = p.lastSeenMs && now - p.lastSeenMs < kOnlineMs;
        if (!p.online) p.hosting = false;
        if (!p.online && !p.isFriend) continue;
        list.push_back(p);
    }
    std::sort(list.begin(), list.end(), [](const Player& a, const Player& b) {
        if (a.online != b.online) return a.online;
        return a.name < b.name;
    });
    return list;
}

std::vector<uint32_t> discoveryTargets() {
    State& s = state();
    if (!s.running) return {};
    std::lock_guard lock(s.mutex);
    const int64_t now = nowMs();
    std::vector<uint32_t> list;
    auto add = [&](uint32_t a) {
        if (a && list.size() < 64 && std::find(list.begin(), list.end(), a) == list.end()) list.push_back(a);
    };
    // The inviter first: its game is the one the player wants to find.
    if (s.havePendingInvite)
        if (Peer* inviter = findById(s, s.pending.from))
            for (const auto& e : inviter->player.endpoints) add(e.address);
    for (const auto& [key, peer] : s.peers)
        for (const auto& e : peer.player.endpoints)
            if (now - e.lastSeenMs < kTargetMs) add(e.address);
    for (const auto& p : s.steam) add(p.address);
    return list;
}

std::string add(const std::string& text) {
    State& s = state();
    if (!s.running) return "Multiplayer is off.";
    std::string trimmed;
    for (char c : text)
        if (c != ' ' && c != '\t') trimmed += c;
    std::lock_guard lock(s.mutex);
    if (const uint32_t ip = parseAddress(trimmed)) {
        if (ip == resolved().bindAddress) return "That is this PC's own address.";
        s.manual[ip] = nowMs();
        sendTo(s, encodeFields(kHello, selfFields(s)), ip);
        return "Greeting " + trimmed + "... the player appears below when their game answers.";
    }
    const std::string code = identity::normalizeCode(trimmed);
    if (code.empty()) return "Enter a friend code (XXXX-XXXX) or an IPv4 address.";
    if (code == identity::self().code) return "That is your own friend code.";
    for (auto& [key, peer] : s.peers)
        if (peer.player.code == code) {
            if (!peer.player.isFriend) {
                peer.player.isFriend = true;
                saveFriends(s);
            }
            return peer.player.name + " (" + code + ") is your friend.";
        }
    Peer peer;
    peer.player.code = code;
    peer.player.name = "Friend " + code;
    peer.player.isFriend = true;
    s.peers["code:" + code] = peer;
    saveFriends(s);
    return "Friend " + code + " added: they show as online once their game is found (same LAN, VPN or Steam, "
           "or add their address too).";
}

void setFriend(const identity::PlayerId& id, const std::string& code, bool isFriend) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    Peer* peer = findById(s, id);
    if (!peer) {
        auto it = s.peers.find("code:" + code);
        if (it == s.peers.end()) return;
        if (!isFriend) {
            s.peers.erase(it);
            saveFriends(s);
            return;
        }
        peer = &it->second;
    }
    peer->player.isFriend = isFriend;
    if (!isFriend) peer->savedAddresses.clear();
    saveFriends(s);
}

std::string invite(const identity::PlayerId& id) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    Peer* peer = findById(s, id);
    if (!peer || peer->player.endpoints.empty()) return "That player is not online.";
    static std::atomic<uint32_t> next{uint32_t(nowMs()) | 1};
    peer->inviteId = next++;
    peer->player.invitedThem = true;
    const std::string fields = selfFields(s) + "to=" + idHex(id) + "\ninv=" + std::to_string(peer->inviteId) + "\n";
    const auto packet = encodeFields(kInvite, fields);
    for (const auto& e : peer->player.endpoints) sendTo(s, packet, e.address);
    const std::string hint = s.hosting ? "" : " Create a System Link game so they can join it.";
    setNotice(s, "Invite sent to " + peer->player.name + "." + hint);
    return s.noticeText;
}

bool pendingInvite(Invite& out) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (!s.havePendingInvite) return false;
    out = s.pending;
    return true;
}

void answerInvite(bool accept) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (!s.havePendingInvite) return;
    // An accepted invite stays: its inviter is searched first until the next invite.
    s.havePendingInvite = accept;
    s.pending.accepted = accept;
    if (Peer* inviter = findById(s, s.pending.from)) {
        const std::string fields = selfFields(s) + "to=" + idHex(s.pending.from) + "\ninv=" +
                                   std::to_string(s.pending.inviteId) + "\nacc=" + (accept ? "1" : "0") + "\n";
        const auto packet = encodeFields(kAnswer, fields);
        for (const auto& e : inviter->player.endpoints) sendTo(s, packet, e.address);
    }
    if (accept) {
        setNotice(s, "Accepted: choose System Link > Search for Game; " + s.pending.name + "'s game is searched first.");
    } else {
        setNotice(s, "Invite from " + s.pending.name + " declined.");
    }
}

bool notice(std::string& text, int64_t& ageMs) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    if (s.noticeText.empty()) return false;
    text = s.noticeText;
    ageMs = nowMs() - s.noticeMs;
    return true;
}

void setHosting(bool hosting) {
    State& s = state();
    {
        std::lock_guard lock(s.mutex);
        if (s.hosting == hosting) return;
        s.hosting = hosting;
    }
    s.announceNow = true;
    logf("[presence] %s", hosting ? "hosting a System Link game" : "no longer hosting");
}

void setSteamPeers(const std::vector<SteamPeer>& peers) {
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.steam = peers;
}

}  // namespace tz::net::presence
