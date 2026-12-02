#include "net/steam.h"

#include "net/config.h"
#include "net/identity.h"
#include "net/presence.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstddef>
#include <tuple>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace tz {
void logf(const char* format, ...);
}

namespace tz::net::steam {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;
void closeSocket(Socket s) { closesocket(s); }
using PollFd = WSAPOLLFD;
int pollSockets(PollFd* fds, size_t count, int timeout) { return WSAPoll(fds, ULONG(count), timeout); }
#else
using Socket = int;
constexpr Socket kInvalid = -1;
void closeSocket(Socket s) { close(s); }
using PollFd = pollfd;
int pollSockets(PollFd* fds, size_t count, int timeout) { return poll(fds, nfds_t(count), timeout); }
#endif

constexpr uint32_t kSpacewar = 480;
constexpr uint16_t kUdpPorts[] = {11000, 11001, 11004, presence::kPort};
constexpr uint16_t kTcpPort = 11003;
constexpr int kChannelDatagram = 0, kChannelStream = 1;
enum : uint8_t { kOpen = 1, kData = 2, kFin = 3, kReset = 4 };

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}
void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 3; i >= 0; --i) out.push_back(uint8_t(v >> (8 * i)));
}
uint16_t get16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t get32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// ---- Transports ---------------------------------------------------------------------

struct Message {
    uint64_t from = 0;
    int channel = 0;
    std::vector<uint8_t> data;
};
struct Friend {
    uint64_t id = 0;
    std::string name;
    uint32_t host = 0;  // the fake transport's peer address (network order)
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual uint64_t self() const = 0;
    virtual std::string persona() const = 0;
    virtual bool send(uint64_t to, int channel, const void* data, size_t size, bool reliable) = 0;
    virtual void receive(std::vector<Message>& out) = 0;
    // Callbacks, friends running the game, lookups; called about every 10 ms by the bridge.
    virtual void pump(std::vector<Friend>& found) = 0;
    virtual void findByCode(const std::string& code) = 0;
    virtual int pollSocket() const { return -1; }
    virtual bool findable() const { return false; }
    virtual std::string lookupResult() const { return {}; }
    virtual void accept(uint64_t) {}
};

// The loopback stand-in for tests: datagrams [channel][sender id (8)][payload] between
// UDP 127.0.0.1:(21000 + id).
class FakeTransport : public Transport {
public:
    FakeTransport(uint64_t id, uint32_t host, std::vector<Friend> peers) : id_(id), host_(host), peers_(std::move(peers)) {}
    bool open(std::string& problem) {
        socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        int size = 4 << 20;
        setsockopt(socket_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&size), sizeof(size));
        setsockopt(socket_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&size), sizeof(size));
        sockaddr_in local = address(id_, host_);
        if (socket_ == kInvalid || bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
            problem = "The test transport could not use UDP port " + std::to_string(21000 + id_) + ".";
            return false;
        }
        return true;
    }
    uint64_t self() const override { return id_; }
    std::string persona() const override { return "Fake " + std::to_string(id_); }
    bool send(uint64_t to, int channel, const void* data, size_t size, bool) override {
        std::vector<uint8_t> packet;
        packet.push_back(uint8_t(channel));
        for (int i = 7; i >= 0; --i) packet.push_back(uint8_t(id_ >> (8 * i)));
        packet.insert(packet.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        uint32_t host = htonl(0x7F000001);
        for (const auto& f : peers_)
            if (f.id == to && f.host) host = f.host;
        sockaddr_in remote = address(to, host);
        std::lock_guard lock(mutex_);
        return sendto(socket_, reinterpret_cast<const char*>(packet.data()), int(packet.size()), 0,
                      reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) >= 0;
    }
    void receive(std::vector<Message>& out) override {
        uint8_t buffer[65536];
        for (int i = 0; i < 256; ++i) {
            PollFd fd{socket_, POLLIN, 0};
            if (pollSockets(&fd, 1, 0) <= 0) return;
            const int n = int(recv(socket_, reinterpret_cast<char*>(buffer), sizeof(buffer), 0));
            if (n < 9) continue;
            Message m;
            m.channel = buffer[0];
            for (int b = 0; b < 8; ++b) m.from = m.from << 8 | buffer[1 + b];
            m.data.assign(buffer + 9, buffer + n);
            out.push_back(std::move(m));
        }
    }
    void pump(std::vector<Friend>& found) override { found = peers_; }
    void findByCode(const std::string&) override {}
    int pollSocket() const override { return int(socket_); }

private:
    static sockaddr_in address(uint64_t id, uint32_t host) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(21000 + id % 1000));
        a.sin_addr.s_addr = host ? host : htonl(0x7F000001);
        return a;
    }
    uint64_t id_;
    uint32_t host_;
    std::vector<Friend> peers_;
    Socket socket_ = kInvalid;
    std::mutex mutex_;
};

// The Steam client, called through its interfaces' vtables. Slots: steam_api.json of the
// Steamworks SDK (interface versions named with each); Steam keeps old versions working.
template <typename R, typename... A>
R call(void* object, int slot, A... args) {
    return (*reinterpret_cast<R (***)(void*, A...)>(object))[slot](object, args...);
}
// Member functions returning CSteamID: MSVC (the Windows client) returns any class through a
// hidden pointer after `this`; the Itanium ABI returns this 8-byte class in a register.
template <typename... A>
uint64_t callSteamId(void* object, int slot, A... args) {
#ifdef _WIN32
    uint64_t id = 0;
    (*reinterpret_cast<uint64_t* (***)(void*, uint64_t*, A...)>(object))[slot](object, &id, args...);
    return id;
#else
    return call<uint64_t>(object, slot, args...);
#endif
}

namespace client {  // SteamClient023
constexpr int CreateSteamPipe = 0, ConnectToGlobalUser = 2, GetUser = 5, GetFriends = 8, GetMatchmaking = 10,
              GetGeneric = 12;
}
namespace user {  // SteamUser023
constexpr int LoggedOn = 1, GetSteamID = 2;
}
namespace friends {  // SteamFriends018
constexpr int GetPersonaName = 0, GetFriendCount = 2, GetFriendByIndex = 3, GetFriendPersonaName = 6,
              GetFriendGamePlayed = 7, HasFriend = 16, SetRichPresence = 41, GetFriendRichPresence = 43;
}
namespace matchmaking {  // SteamMatchMaking009
constexpr int RequestLobbyList = 4, AddStringFilter = 5, AddDistanceFilter = 9, AddResultCountFilter = 10,
              GetLobbyByIndex = 12, CreateLobby = 13, GetLobbyData = 19, SetLobbyData = 20;
}
namespace messages {  // SteamNetworkingMessages002
constexpr int Send = 0, Receive = 1, Accept = 2;
}
constexpr int kCallCompleted = 703, kLobbyMatchList = 510, kLobbyCreated = 513, kSessionRequest = 1251;
constexpr int kFriendFlagImmediate = 4, kLobbyInvisible = 3, kDistanceWorldwide = 3, kCompareEqual = 0;
constexpr int kSendUnreliable = 0, kSendNoNagle = 1, kSendReliable = 8, kSendAutoRestart = 32;
// Structures with uint64 after a 32-bit field: Valve packs callbacks to 8 on Windows, 4 elsewhere.
#ifdef _WIN32
constexpr size_t kPackedU64 = 8;
#else
constexpr size_t kPackedU64 = 4;
#endif

#pragma pack(push, 1)
struct Identity {  // SteamNetworkingIdentity
    int32_t type = 16;  // k_ESteamNetworkingIdentityType_SteamID
    int32_t size = 8;
    union {
        uint64_t steamId;
        uint8_t raw[128];
    };
    Identity() { std::memset(raw, 0, sizeof(raw)); }
};
#pragma pack(pop)
static_assert(sizeof(Identity) == 136);
struct NetMessage {  // SteamNetworkingMessage_t
    void* data;
    int size;
    uint32_t connection;
    Identity peer;
    int64_t connectionUserData, timeReceived, messageNumber;
    void (*freeData)(NetMessage*);
    void (*release)(NetMessage*);
    int channel;
    int flags;
};
static_assert(offsetof(NetMessage, release) == 184 && offsetof(NetMessage, channel) == 192);
struct CallbackMsg {  // CallbackMsg_t
    int32_t user;
    int32_t id;
    uint8_t* param;
    int32_t size;
};

class SteamTransport : public Transport {
public:
    explicit SteamTransport(bool findable) : wantFindable_(findable) {}

    bool open(std::string& problem) {
        // The app the client associates with this process (read when the pipe is made).
#ifdef _WIN32
        _putenv_s("SteamAppId", "480");
        _putenv_s("SteamGameId", "480");
        SetEnvironmentVariableA("SteamAppId", "480");
        SetEnvironmentVariableA("SteamGameId", "480");
#else
        setenv("SteamAppId", "480", 1);
        setenv("SteamGameId", "480", 1);
#endif
        if (!load(problem)) return false;
        using CreateInterface = void* (*)(const char*, int*);
        auto create = reinterpret_cast<CreateInterface>(symbol("CreateInterface"));
        getCallback_ = reinterpret_cast<bool (*)(int32_t, CallbackMsg*)>(symbol("Steam_BGetCallback"));
        freeCallback_ = reinterpret_cast<void (*)(int32_t)>(symbol("Steam_FreeLastCallback"));
        callResult_ = reinterpret_cast<bool (*)(int32_t, uint64_t, void*, int, int, bool*)>(symbol("Steam_GetAPICallResult"));
        if (!create || !getCallback_ || !freeCallback_ || !callResult_) {
            problem = "This Steam client is not supported (missing functions).";
            return false;
        }
        client_ = create("SteamClient023", nullptr);
        if (!client_) {
            problem = "This Steam client is too old: update Steam.";
            return false;
        }
        pipe_ = call<int32_t>(client_, client::CreateSteamPipe);
        user_ = pipe_ ? call<int32_t>(client_, client::ConnectToGlobalUser, pipe_) : 0;
        if (!user_) {
            problem = "Steam is not running or not signed in: start Steam, then the game.";
            return false;
        }
        userInterface_ = call<void*>(client_, client::GetUser, user_, pipe_, "SteamUser023");
        friends_ = call<void*>(client_, client::GetFriends, user_, pipe_, "SteamFriends018");
        matchmaking_ = call<void*>(client_, client::GetMatchmaking, user_, pipe_, "SteamMatchMaking009");
        messages_ = call<void*>(client_, client::GetGeneric, user_, pipe_, "SteamNetworkingMessages002");
        if (!userInterface_ || !friends_ || !matchmaking_ || !messages_) {
            problem = "This Steam client does not offer the needed interfaces.";
            return false;
        }
        if (!call<bool>(userInterface_, user::LoggedOn)) {
            problem = "Steam is offline: go online in Steam, then start the game.";
            return false;
        }
        self_ = callSteamId(userInterface_, user::GetSteamID);
        if (const char* name = call<const char*>(friends_, friends::GetPersonaName)) persona_ = name;
        call<bool>(friends_, friends::SetRichPresence, "tenchuz", "1");
        call<bool>(friends_, friends::SetRichPresence, "status", "Tenchu Z Recomp");
        call<bool>(friends_, friends::SetRichPresence, "code", identity::self().code.c_str());
        if (wantFindable_) pending_[call<uint64_t>(matchmaking_, matchmaking::CreateLobby, kLobbyInvisible, 1)] = kLobbyCreated;
        return true;
    }

    uint64_t self() const override { return self_; }
    std::string persona() const override { return persona_; }
    bool findable() const override { return lobby_ != 0; }
    std::string lookupResult() const override {
        std::lock_guard lock(mutex_);
        return lookup_;
    }

    bool send(uint64_t to, int channel, const void* data, size_t size, bool reliable) override {
        Identity id;
        id.steamId = to;
        const int flags = (reliable ? kSendReliable | kSendNoNagle : kSendUnreliable | kSendNoNagle) | kSendAutoRestart;
        std::lock_guard lock(mutex_);
        return call<int>(messages_, messages::Send, static_cast<const Identity*>(&id), data, uint32_t(size), flags,
                         channel) == 1;  // k_EResultOK
    }

    void receive(std::vector<Message>& out) override {
        std::lock_guard lock(mutex_);
        for (int channel : {kChannelDatagram, kChannelStream}) {
            NetMessage* batch[64];
            const int n = call<int>(messages_, messages::Receive, channel, static_cast<NetMessage**>(batch), 64);
            for (int i = 0; i < n; ++i) {
                NetMessage* m = batch[i];
                if (m->peer.type == 16) {
                    Message message;
                    message.from = m->peer.steamId;
                    message.channel = channel;
                    message.data.assign(static_cast<uint8_t*>(m->data), static_cast<uint8_t*>(m->data) + m->size);
                    out.push_back(std::move(message));
                }
                m->release(m);
            }
        }
    }

    void accept(uint64_t id) override {
        Identity identity;
        identity.steamId = id;
        std::lock_guard lock(mutex_);
        call<bool>(messages_, messages::Accept, static_cast<const Identity*>(&identity));
    }

    void pump(std::vector<Friend>& found) override {
        std::lock_guard lock(mutex_);
        CallbackMsg message{};
        while (getCallback_(pipe_, &message)) {
            handleCallback(message);
            freeCallback_(pipe_);
        }
        // Friends running the game: Spacewar with this game's rich presence.
        if (nowMs() - lastFriends_ < 3000) {
            found = playing_;
            return;
        }
        lastFriends_ = nowMs();
        playing_.clear();
        const int count = call<int>(friends_, friends::GetFriendCount, kFriendFlagImmediate);
        for (int i = 0; i < count && i < 2000; ++i) {
            const uint64_t id = callSteamId(friends_, friends::GetFriendByIndex, i, kFriendFlagImmediate);
            uint8_t info[24]{};  // FriendGameInfo_t: CGameID at 0
            if (!call<bool>(friends_, friends::GetFriendGamePlayed, id, static_cast<void*>(info))) continue;
            uint64_t game = 0;
            std::memcpy(&game, info, 8);
            if ((game & 0xFFFFFF) != kSpacewar) continue;
            const char* mark = call<const char*>(friends_, friends::GetFriendRichPresence, id, "tenchuz");
            if (!mark || std::strcmp(mark, "1") != 0) continue;
            const char* name = call<const char*>(friends_, friends::GetFriendPersonaName, id);
            playing_.push_back({id, name ? name : "Steam friend"});
        }
        for (const auto& f : looked_) playing_.push_back(f);
        found = playing_;
    }

    void findByCode(const std::string& code) override {
        std::lock_guard lock(mutex_);
        call<void>(matchmaking_, matchmaking::AddStringFilter, "tenchuz", "1", kCompareEqual);
        call<void>(matchmaking_, matchmaking::AddStringFilter, "code", code.c_str(), kCompareEqual);
        call<void>(matchmaking_, matchmaking::AddDistanceFilter, kDistanceWorldwide);
        call<void>(matchmaking_, matchmaking::AddResultCountFilter, 4);
        const uint64_t request = call<uint64_t>(matchmaking_, matchmaking::RequestLobbyList);
        pending_[request] = kLobbyMatchList;
        lookupCode_ = code;
        lookup_ = "Looking for " + code + " on Steam...";
    }

private:
    bool load(std::string& problem) {
#ifdef _WIN32
        std::wstring path;
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", 0, KEY_READ, &key) == 0) {
            wchar_t value[MAX_PATH]{};
            DWORD size = sizeof(value) - sizeof(wchar_t);
            if (RegQueryValueExW(key, L"SteamClientDll64", nullptr, nullptr, reinterpret_cast<BYTE*>(value), &size) == 0)
                path = value;
            RegCloseKey(key);
        }
        if (path.empty() && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &key) == 0) {
            wchar_t value[MAX_PATH]{};
            DWORD size = sizeof(value) - sizeof(wchar_t);
            if (RegQueryValueExW(key, L"SteamPath", nullptr, nullptr, reinterpret_cast<BYTE*>(value), &size) == 0)
                path = std::wstring(value) + L"\\steamclient64.dll";
            RegCloseKey(key);
        }
        if (path.empty()) {
            problem = "Steam is not installed.";
            return false;
        }
        library_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
#else
        const char* home = std::getenv("HOME");
        for (const std::string candidate : {std::string(home ? home : "") + "/.steam/sdk64/steamclient.so",
                                            std::string(home ? home : "") + "/.local/share/Steam/linux64/steamclient.so",
                                            std::string(home ? home : "") + "/.steam/steam/linux64/steamclient.so"}) {
            if ((library_ = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL))) break;
        }
#endif
        if (!library_) {
            problem = "The Steam client library was not found: is Steam installed?";
            return false;
        }
        return true;
    }
    void* symbol(const char* name) {
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library_), name));
#else
        return dlsym(library_, name);
#endif
    }

    void handleCallback(const CallbackMsg& message) {
        if (message.id == kSessionRequest && message.size >= 16) {
            uint64_t from = 0;
            std::memcpy(&from, message.param + 8, 8);
            // Friends, players looked up by code, and (findable) anyone running the game.
            const bool known = call<bool>(friends_, friends::HasFriend, from, kFriendFlagImmediate) ||
                               std::any_of(looked_.begin(), looked_.end(), [&](const Friend& f) { return f.id == from; }) ||
                               lobby_ != 0;
            Identity identity;
            identity.steamId = from;
            if (known) call<bool>(messages_, messages::Accept, static_cast<const Identity*>(&identity));
            logf("[steam] session request from %llu: %s", (unsigned long long)from, known ? "accepted" : "ignored");
            return;
        }
        if (message.id != kCallCompleted || message.size < 16) return;
        uint64_t request = 0;
        std::memcpy(&request, message.param, 8);
        auto it = pending_.find(request);
        if (it == pending_.end()) return;
        const int expected = it->second;
        pending_.erase(it);
        uint8_t result[64]{};
        bool failed = false;
        const int size = expected == kLobbyCreated ? int(kPackedU64 + 8) : 4;
        if (!callResult_(pipe_, request, result, size, expected, &failed) || failed) {
            if (expected == kLobbyMatchList) lookup_ = "The Steam search failed.";
            logf("[steam] call %d failed", expected);
            return;
        }
        if (expected == kLobbyCreated) {
            int32_t code = 0;
            std::memcpy(&code, result, 4);
            std::memcpy(&lobby_, result + kPackedU64, 8);
            if (code != 1) lobby_ = 0;
            if (lobby_) {
                const std::string sid = std::to_string(self_);
                call<bool>(matchmaking_, matchmaking::SetLobbyData, lobby_, "tenchuz", "1");
                call<bool>(matchmaking_, matchmaking::SetLobbyData, lobby_, "code", identity::self().code.c_str());
                call<bool>(matchmaking_, matchmaking::SetLobbyData, lobby_, "sid", sid.c_str());
                call<bool>(matchmaking_, matchmaking::SetLobbyData, lobby_, "name", resolved().name.c_str());
            }
            logf("[steam] friend code lobby %s (result %d)", lobby_ ? "ready" : "not created", code);
        } else if (expected == kLobbyMatchList) {
            uint32_t count = 0;
            std::memcpy(&count, result, 4);
            bool found = false;
            for (uint32_t i = 0; i < count && i < 4; ++i) {
                const uint64_t lobby = callSteamId(matchmaking_, matchmaking::GetLobbyByIndex, int(i));
                const char* code = call<const char*>(matchmaking_, matchmaking::GetLobbyData, lobby, "code");
                const char* sid = call<const char*>(matchmaking_, matchmaking::GetLobbyData, lobby, "sid");
                const char* name = call<const char*>(matchmaking_, matchmaking::GetLobbyData, lobby, "name");
                if (!code || lookupCode_ != code || !sid) continue;
                const uint64_t id = std::strtoull(sid, nullptr, 10);
                if (!id || id == self_) continue;
                if (std::none_of(looked_.begin(), looked_.end(), [&](const Friend& f) { return f.id == id; }))
                    looked_.push_back({id, name && *name ? name : "Steam player"});
                lastFriends_ = 0;  // report at once
                found = true;
            }
            lookup_ = found ? lookupCode_ + " found on Steam." : lookupCode_ + " is not findable on Steam right now.";
            logf("[steam] %s", lookup_.c_str());
        }
    }

    bool wantFindable_;
    void* library_ = nullptr;
    void* client_ = nullptr;
    void* userInterface_ = nullptr;
    void* friends_ = nullptr;
    void* matchmaking_ = nullptr;
    void* messages_ = nullptr;
    bool (*getCallback_)(int32_t, CallbackMsg*) = nullptr;
    void (*freeCallback_)(int32_t) = nullptr;
    bool (*callResult_)(int32_t, uint64_t, void*, int, int, bool*) = nullptr;
    int32_t pipe_ = 0, user_ = 0;
    uint64_t self_ = 0, lobby_ = 0;
    std::string persona_;
    std::map<uint64_t, int> pending_;  // API call -> expected callback
    std::vector<Friend> playing_, looked_;
    int64_t lastFriends_ = 0;
    std::string lookupCode_, lookup_;
    mutable std::mutex mutex_;
};

// ---- Bridge -------------------------------------------------------------------------

struct Stream {
    uint64_t peer = 0;
    bool mine = false;  // opened by this side
    uint32_t id = 0;
    Socket socket = kInvalid;
    std::atomic<bool> readerDone{false}, closed{false};
    bool gotFin = false;
};

struct Peer {
    uint64_t id = 0;
    uint32_t address = 0;  // virtual, network order
    std::string name;
    std::map<uint16_t, Socket> udp;  // host port -> socket bound at the peer's virtual address
    Socket listener = kInvalid;
};

struct Bridge {
    std::unique_ptr<Transport> transport;
    uint32_t selfAddress = 0;
    std::mutex mutex;  // peers, streams, status
    std::map<uint64_t, Peer> peers;
    std::map<std::tuple<uint64_t, bool, uint32_t>, std::shared_ptr<Stream>> streams;
    std::atomic<uint32_t> nextStream{1};
    std::string persona, lookupQueued;
    bool fake = false;
    std::atomic<bool> running{false};
};
Bridge& bridge() {
    static Bridge* b = new Bridge();
    return *b;
}

Socket udpSocket(uint32_t address, uint16_t port) {
    Socket s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port);
    local.sin_addr.s_addr = address;
    if (s != kInvalid && bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0) return s;
    if (s != kInvalid) closeSocket(s);
    logf("[steam] cannot bind UDP %s:%u", addressText(address).c_str(), unsigned(port));
    return kInvalid;
}

void addPeer(Bridge& b, uint64_t id, const std::string& name) {
    if (b.peers.count(id) || id == b.transport->self() || b.peers.size() >= 32) {
        if (auto it = b.peers.find(id); it != b.peers.end() && !name.empty()) it->second.name = name;
        return;
    }
    Peer peer;
    peer.id = id;
    peer.address = virtualAddress(id);
    peer.name = name;
    for (uint16_t port : kUdpPorts) peer.udp[port] = udpSocket(peer.address, port);
    peer.listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(kTcpPort);
    local.sin_addr.s_addr = peer.address;
    if (bind(peer.listener, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 || listen(peer.listener, 8) != 0) {
        logf("[steam] cannot listen on TCP %s:%u", addressText(peer.address).c_str(), unsigned(kTcpPort));
        closeSocket(peer.listener);
        peer.listener = kInvalid;
    }
    b.transport->accept(id);
    logf("[steam] player %s (%llu) at %s", name.c_str(), (unsigned long long)id, addressText(peer.address).c_str());
    b.peers.emplace(id, std::move(peer));
    std::vector<presence::SteamPeer> list;
    for (const auto& [pid, p] : b.peers) list.push_back({p.address, p.name});
    presence::setSteamPeers(list);
}

void sendStream(Bridge& b, const Stream& s, uint8_t op, const uint8_t* data = nullptr, size_t size = 0,
                uint16_t port = 0) {
    std::vector<uint8_t> out;
    out.push_back(op);
    out.push_back(s.mine ? 1 : 0);
    put32(out, s.id);
    if (op == kOpen) put16(out, port);
    if (data) out.insert(out.end(), data, data + size);
    b.transport->send(s.peer, kChannelStream, out.data(), out.size(), true);
}

// Local socket -> Steam, until the local side closes.
void startReader(std::shared_ptr<Stream> stream) {
    std::thread([stream] {
        Bridge& b = bridge();
        std::vector<uint8_t> buffer(16 * 1024);
        for (;;) {
            const int n = int(recv(stream->socket, reinterpret_cast<char*>(buffer.data()), int(buffer.size()), 0));
            if (n > 0) {
                sendStream(b, *stream, kData, buffer.data(), size_t(n));
                continue;
            }
            if (!stream->closed) sendStream(b, *stream, n == 0 ? kFin : kReset);
            break;
        }
        stream->readerDone = true;
    }).detach();
}

void closeStream(Stream& s) {
    if (s.closed.exchange(true)) return;
    shutdown(s.socket, 2);  // wakes the reader
}

void sendAll(Socket s, const uint8_t* data, size_t size) {
    while (size) {
        const int n = int(send(s, reinterpret_cast<const char*>(data), int(size), 0));
        if (n <= 0) return;
        data += n;
        size -= size_t(n);
    }
}

void handleStream(Bridge& b, uint64_t from, const std::vector<uint8_t>& data) {
    if (data.size() < 6) return;
    const uint8_t op = data[0];
    const bool theirs = data[1] == 1;  // the sender opened it
    const uint32_t id = get32(&data[2]);
    const auto key = std::make_tuple(from, !theirs, id);
    auto peer = b.peers.find(from);
    if (peer == b.peers.end()) return;
    if (op == kOpen && theirs && data.size() >= 8) {
        // Connect to the title from the sender's virtual address.
        auto stream = std::make_shared<Stream>();
        stream->peer = from;
        stream->mine = false;
        stream->id = id;
        stream->socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in local{}, target{};
        local.sin_family = target.sin_family = AF_INET;
        local.sin_addr.s_addr = peer->second.address;
        target.sin_addr.s_addr = b.selfAddress;
        target.sin_port = htons(get16(&data[6]));
        if (bind(stream->socket, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0 ||
            connect(stream->socket, reinterpret_cast<sockaddr*>(&target), sizeof(target)) != 0) {
            sendStream(b, *stream, kReset);
            closeSocket(stream->socket);
            return;
        }
        b.streams[key] = stream;
        startReader(stream);
        return;
    }
    auto it = b.streams.find(key);
    if (it == b.streams.end()) return;
    Stream& s = *it->second;
    if (op == kData) sendAll(s.socket, data.data() + 6, data.size() - 6);
    else if (op == kFin) {
        s.gotFin = true;
        shutdown(s.socket, 1);
    } else if (op == kReset) closeStream(s);
}

void deliverDatagram(Bridge& b, uint64_t from, const std::vector<uint8_t>& data) {
    if (data.size() < 4) return;
    auto peer = b.peers.find(from);
    if (peer == b.peers.end()) return;
    const uint16_t source = get16(&data[0]), destination = get16(&data[2]);
    Socket& s = peer->second.udp[source];
    if (s == kInvalid) s = udpSocket(peer->second.address, source);  // a port the title chose
    if (s == kInvalid) return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(destination);
    to.sin_addr.s_addr = b.selfAddress;
    sendto(s, reinterpret_cast<const char*>(data.data() + 4), int(data.size() - 4), 0, reinterpret_cast<sockaddr*>(&to),
           sizeof(to));
}

void loop() {
    Bridge& b = bridge();
    std::vector<uint8_t> buffer(65536);
    std::vector<Message> messages;
    std::vector<Friend> found;
    int64_t lastPump = 0;
    while (b.running) {
        // Sockets to poll: every peer's UDP ports and TCP listener.
        std::vector<PollFd> fds;
        std::vector<std::pair<uint64_t, uint16_t>> owners;  // port 0 = listener
        {
            std::lock_guard lock(b.mutex);
            for (auto& [id, peer] : b.peers) {
                for (auto& [port, s] : peer.udp)
                    if (s != kInvalid) {
                        fds.push_back({s, POLLIN, 0});
                        owners.push_back({id, port});
                    }
                if (peer.listener != kInvalid) {
                    fds.push_back({peer.listener, POLLIN, 0});
                    owners.push_back({id, 0});
                }
            }
        }
        if (!fds.empty() && pollSockets(fds.data(), fds.size(), 1) > 0) {
            std::lock_guard lock(b.mutex);
            for (size_t i = 0; i < fds.size(); ++i) {
                if (!(fds[i].revents & POLLIN)) continue;
                auto [id, port] = owners[i];
                if (port == 0) {
                    // The title connects to this player: a stream to them.
                    Socket accepted = accept(fds[i].fd, nullptr, nullptr);
                    if (accepted == kInvalid) continue;
                    auto stream = std::make_shared<Stream>();
                    stream->peer = id;
                    stream->mine = true;
                    stream->id = b.nextStream++;
                    stream->socket = accepted;
                    b.streams[std::make_tuple(id, true, stream->id)] = stream;
                    sendStream(b, *stream, kOpen, nullptr, 0, kTcpPort);
                    startReader(stream);
                    continue;
                }
                sockaddr_in from{};
#ifdef _WIN32
                int length = sizeof(from);
#else
                socklen_t length = sizeof(from);
#endif
                const int n = int(recvfrom(fds[i].fd, reinterpret_cast<char*>(buffer.data() + 4), int(buffer.size() - 4), 0,
                                           reinterpret_cast<sockaddr*>(&from), &length));
                if (n < 0 || from.sin_addr.s_addr != b.selfAddress) continue;  // only the title (and presence) here
                const uint16_t source = ntohs(from.sin_port);
                buffer[0] = uint8_t(source >> 8);
                buffer[1] = uint8_t(source);
                buffer[2] = uint8_t(port >> 8);
                buffer[3] = uint8_t(port);
                b.transport->send(id, kChannelDatagram, buffer.data(), size_t(n) + 4, false);
            }
        } else if (fds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        messages.clear();
        b.transport->receive(messages);
        std::lock_guard lock(b.mutex);
        for (const auto& m : messages) {
            if (!b.peers.count(m.from)) addPeer(b, m.from, "");  // the transport accepted them
            if (m.channel == kChannelDatagram) deliverDatagram(b, m.from, m.data);
            else if (m.channel == kChannelStream) handleStream(b, m.from, m.data);
        }
        // Finished streams.
        for (auto it = b.streams.begin(); it != b.streams.end();) {
            Stream& s = *it->second;
            if (s.readerDone && (s.gotFin || s.closed)) {
                closeSocket(s.socket);
                it = b.streams.erase(it);
            } else {
                ++it;
            }
        }
        if (nowMs() - lastPump >= 10) {
            lastPump = nowMs();
            if (!b.lookupQueued.empty()) {
                b.transport->findByCode(b.lookupQueued);
                b.lookupQueued.clear();
            }
            b.transport->pump(found);
            for (const auto& f : found) addPeer(b, f.id, f.name);
        }
    }
}

}  // namespace

uint32_t virtualAddress(uint64_t steamId) {
    // 127.64.0.0/10 from the account (low 32 bits of the SteamID): the same on every PC.
    uint32_t h = uint32_t(steamId) * 2654435761u;
    h ^= h >> 15;
    uint32_t host = h & 0x3FFFFF;
    if ((host & 0xFF) == 0 || (host & 0xFF) == 255) host ^= 0x7F;
    return htonl(0x7F400000u | host);
}

bool start(std::string& problem, bool findable) {
    Bridge& b = bridge();
    if (b.running) return true;
    if (!socketsReady()) {
        problem = "The network could not be started.";
        return false;
    }
    if (const char* fake = std::getenv("TENCHU_STEAM_FAKE"); fake && *fake) {
        const uint64_t id = std::strtoull(fake, nullptr, 10);
        std::vector<Friend> peers;
        if (const char* list = std::getenv("TENCHU_STEAM_FAKE_PEERS")) {
            std::string text = list;
            size_t at = 0;
            while (at < text.size()) {
                const size_t comma = text.find(',', at);
                const std::string item = text.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
                // "id:name" or "id:name@address" (a peer in another network namespace).
                const size_t colon = item.find(':'), atSign = item.find('@');
                if (const uint64_t pid = std::strtoull(item.c_str(), nullptr, 10)) {
                    std::string name = colon == std::string::npos ? "Fake " + item : item.substr(colon + 1);
                    uint32_t host = 0;
                    if (atSign != std::string::npos && colon != std::string::npos) {
                        name = item.substr(colon + 1, atSign - colon - 1);
                        host = parseAddress(item.substr(atSign + 1));
                    }
                    peers.push_back({pid, name, host});
                }
                if (comma == std::string::npos) break;
                at = comma + 1;
            }
        }
        const char* bindText = std::getenv("TENCHU_STEAM_FAKE_BIND");
        auto transport = std::make_unique<FakeTransport>(id, bindText ? parseAddress(bindText) : 0, peers);
        if (!id || !transport->open(problem)) {
            if (problem.empty()) problem = "TENCHU_STEAM_FAKE needs a player number.";
            return false;
        }
        b.transport = std::move(transport);
        b.fake = true;
    } else {
        auto transport = std::make_unique<SteamTransport>(findable);
        if (!transport->open(problem)) {
            logf("[steam] %s", problem.c_str());
            return false;
        }
        b.transport = std::move(transport);
    }
    b.persona = b.transport->persona();
    b.selfAddress = virtualAddress(b.transport->self());
    setBindAddress(b.selfAddress, b.fake ? "Steam (test transport)" : "Steam");
    b.running = true;
    std::thread(loop).detach();
    logf("[steam] signed in as %s (%llu), virtual address %s", b.persona.c_str(),
         (unsigned long long)b.transport->self(), addressText(b.selfAddress).c_str());
    return true;
}

bool running() { return bridge().running; }

Status status() {
    Bridge& b = bridge();
    Status s;
    if (!b.running) return s;
    std::lock_guard lock(b.mutex);
    s.running = true;
    s.fake = b.fake;
    s.persona = b.persona;
    s.steamId = b.transport->self();
    s.address = b.selfAddress;
    s.friendsPlaying = int(b.peers.size());
    s.findable = b.transport->findable();
    s.lookup = b.transport->lookupResult();
    return s;
}

void findByCode(const std::string& code) {
    Bridge& b = bridge();
    if (!b.running) return;
    std::lock_guard lock(b.mutex);
    b.lookupQueued = code;
}

}  // namespace tz::net::steam
