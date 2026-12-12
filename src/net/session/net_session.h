// SPDX-License-Identifier: GPL-3.0-or-later
//
// The connections of one multiplayer session (docs/coop/protocol.md): the host's links to every joiner or the
// joiner's link to the host, the handshake that proves both know the room code and binds their DTLS certificates,
// pings, timeouts and the sequence numbers of the unreliable channel. What the messages mean is the game's
// (features/coop); this layer only hands over messages that decoded and came from a peer that passed the handshake.
//
// The topology is a star: joiners talk to the host, the host forwards what the others must see. In a session made
// through the master server every pair of joiners also gets a link of its own (the mesh), which carries only the
// players' own states and voice; the host stays the only voice of the world. A link that breaks is made again over
// the same signaling route (a new ICE negotiation, which may pick another relay) and proves the room key again.
// Everything runs on the game's frame through update(); the network's own threads only fill queues.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "formats/common/status.h"
#include "net/protocol/messages.h"
#include "net/transport/peer_link.h"

namespace sh::net {

// A way to exchange signaling texts with one peer (a direct WebSocket, or the master server's relay).
class SignalRoute {
public:
    virtual ~SignalRoute() = default;
    virtual bool send(const std::string& text) = 0;
    virtual std::vector<std::string> take() = 0;
    // False once the route is gone (the peer left before the link opened).
    virtual bool alive() const = 0;
    virtual void update() {}
    // The peer's id on the master server ("" on other routes): the host names it to the others for the mesh.
    virtual std::string id() const { return {}; }
    // The peer's network address on a direct route ("" on others): wrong room keys are counted by it.
    virtual std::string address() const { return {}; }

    // A joiner's route that may be made again when its connection breaks (a phone whose Wi-Fi went away for a while
    // closes its sockets, and the link cannot be renewed without signaling): `token` names the route to the host,
    // whose end of it waits kRouteGraceMs for the new connection instead of dropping the player. Routes that cannot
    // be made again ignore it.
    virtual void make_resumable(const std::string& token) { (void)token; }
    // The connection is being made again; alive() stays true meanwhile.
    virtual bool resuming() const { return false; }
    // How many times the connection was made again (the session renews its link after each).
    virtual int resumed() const { return 0; }
    // (Host) the joiner named his route: he may come back after a break the host cannot see (his end of a direct
    // socket went away with his network), so his silence is waited out as a renewal's.
    virtual bool resumable() const { return false; }
    // Tests: the connection breaks as if the network had gone.
    virtual void interrupt() {}
};

// How long a resumable route's broken connection is waited for, and how often a joiner tries to make it again.
constexpr std::uint64_t kRouteGraceMs = 30000;
constexpr std::uint64_t kRouteRetryMs = 2000;

// The signaling texts of a resumable route (docs/coop/protocol.md section 4): {"t":"route","id":<token>} first on a
// joiner's route, {"t":"resume","id":<token>} first on the connection that replaces it. Peers of older versions
// ignore both.
std::string route_text(const std::string& token, bool resume);
// The token of such a text, with `resume` set for the second; "" for any other text.
std::string parse_route_text(const std::string& text, bool& resume);
// A new random token.
std::string new_route_token();
// {"t":"bye"}: the route ends on purpose (the player leaves, the host closes): its other end waits for nothing.
std::string route_bye_text();
bool is_route_bye(const std::string& text);

// Where a host's new joiners come from.
class RouteSource {
public:
    virtual ~RouteSource() = default;
    virtual void update() {}
    virtual std::vector<std::shared_ptr<SignalRoute>> take_new() = 0;
};

// The direct way: the host listens on a port, a joiner connects to it (signal_socket.h).
std::unique_ptr<RouteSource> direct_route_source(std::uint16_t port, std::uint16_t* bound_port);
std::shared_ptr<SignalRoute> direct_route(const std::string& address, std::uint16_t port);

struct LocalInfo {
    std::string game_version;
    Digest data_hash{};
    std::string player_name;
    std::string character;
    std::string platform;
    std::string player_id;  // coop_player_id: what a host's ban holds on to
    std::vector<ModInfo> mods;
};

struct PeerInfo {
    int index = -1;  // player index; 0 is the host
    std::string name;
    std::string character;
    std::string platform;
    int ping_ms = -1;  // the round trip in ms; -1 until the first answer
    std::string path;   // "direct", "relay <address>:<port>"
    bool mesh = false;  // a joiner's direct link to another joiner (states and voice only)
    // (Host) what a ban of this joiner holds on to: his own id, and his address when he came by a direct route.
    std::string player_id;
    std::string address;
};

struct NetEvent {
    // Guest: (host) a joiner who knows the room code but plays with other mods; he may only fetch the host's mods.
    // Link: a link changed (its path, a renewal, a mesh link up or down); `text` says how, for the log.
    enum class Kind { Joined, Left, Message, Refused, Failed, Guest, Link };
    Kind kind = Kind::Message;
    int peer = -1;
    Message message;
    std::string text;  // why (Left, Refused, Failed)
    RefuseReason reason = RefuseReason::Malformed;
    LeaveReason leave = LeaveReason::Quit;
};

// The host's decision on a Hello that passed the key, version and data checks: a refusal, or the character the
// joiner plays and his index.
struct Admission {
    std::optional<Refuse> refuse;
    int index = -1;
    std::string character;
};

class NetSession {
public:
    NetSession();
    ~NetSession();

    // `room_key`: room::room_key(code, lobby id). `lobby_id` goes into the challenge so a joiner sees which salt the
    // host used.
    Result<void> host(std::unique_ptr<RouteSource> source, const Digest& room_key, const std::string& lobby_id,
                      const LocalInfo& local, const IceSettings& ice, NetemSettings netem = {});
    Result<void> join(std::shared_ptr<SignalRoute> route, const Digest& room_key, const LocalInfo& local,
                      const IceSettings& ice, NetemSettings netem = {});

    // A joiner whose host may name another lobby than the one he expected (a direct address of a master host): the key
    // of the lobby id the host's challenge names. Without it the key given to join() is used.
    std::function<Digest(const std::string& lobby_id)> key_for_lobby;

    // A host reached by its address takes joiners who know no invitation code (Connect by address): a Hello that
    // matches `open_key` (room::room_key("", lobby)) over a direct route is let in; for a room with a password, one
    // that matches `open_password_key` (room::room_key("", password key, lobby)), while a Hello with the plain open key
    // is refused PasswordRequired with `password_salt` as its text, so the joiner asks for the password and tries
    // again.
    std::optional<Digest> open_key;
    std::optional<Digest> open_password_key;
    std::string password_salt;

    // A host reached directly: an address that sent this many wrong room keys within kWrongKeyWindowMs is refused at
    // once for kWrongKeyLockMs (an 8-symbol code is short enough to guess at otherwise).
    static constexpr int kWrongKeyLimit = 10;
    static constexpr std::uint64_t kWrongKeyWindowMs = 15ull * 60 * 1000;
    static constexpr std::uint64_t kWrongKeyLockMs = 60ull * 60 * 1000;

    // The host decides each joiner; without it everyone fits (tests).
    std::function<Admission(const Hello& hello)> admit;
    // (Host) a joiner the host banned, by his id or by the address of his direct route (""): refused Banned before
    // anything else, also as a guest for mods.
    std::function<bool(const Hello& hello, const std::string& address)> banned;
    // A joiner whose mods differ from the host's: true takes him as a guest who may only send ModRequest (Welcome
    // with mods_only, then Kind::Guest with his Hello); without it, or false, he is refused (ModsMismatch).
    std::function<bool(const Hello& hello)> admit_for_mods;

    // A joiner in a master session: the signaling route to another member of the lobby by its master id. Without it
    // the session stays a star.
    std::function<std::shared_ptr<SignalRoute>(const std::string& id)> mesh_route;

    void update(std::uint64_t now_ms, std::uint32_t tick);
    std::vector<NetEvent> take_events();

    // To one player (the host: a joiner's index; a joiner: 0, the host).
    bool send(int peer, const Body& body, std::uint32_t tick);
    // To every connected peer but `except`.
    void broadcast(const Body& body, std::uint32_t tick, int except = -1);
    // This player's own state or voice to every other player: the host's to all, a joiner's to the host and over
    // each working mesh link.
    void send_own(const Body& body, std::uint32_t tick);
    // This player's own message to the players of `players` (bit i: player i): the host's directly, a joiner's over
    // his working mesh links and through the host to the rest.
    void send_own_to(std::uint16_t players, const Body& body, std::uint32_t tick);
    // (Host) a joiner's state or voice passed on to the others (of `only`), but not to those he reaches by a mesh link.
    void relay(int from, const Body& body, std::uint32_t tick, std::uint16_t only = 0xFFFF);
    // A peer leaves (the host drops a joiner; a joiner leaves the host).
    void drop(int peer, LeaveReason reason);
    void close(LeaveReason reason = LeaveReason::Quit);

    bool hosting() const;
    bool active() const;
    int local_index() const;
    // The players (guests are not among them); a joiner's mesh links have `mesh` set.
    std::vector<PeerInfo> peers() const;
    // Tests: the link to `peer` breaks as if its network had gone (the renewal follows).
    void break_link(int peer, bool mesh = false);
    // Tests: the signaling connection to `peer` breaks as well (a joiner's own network went away).
    void break_route(int peer);
    // Bytes of the reliable channel to `peer` still waiting to leave.
    std::size_t buffered(int peer) const;
    // Milliseconds since anything (his pings too) last came from player `peer` over his link to this game; the most
    // there is when there is no such player (any more).
    std::uint64_t silent_ms(int peer) const;
    // Bytes sent and received since the session started (statistics).
    std::uint64_t bytes_sent() const;
    std::uint64_t bytes_received() const;
    // (Host) joiners' states and voice passed on to others, and those not passed on because the pair has a mesh link.
    std::uint64_t relayed() const;
    std::uint64_t relays_spared() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Fingerprints as both sides compare them: algorithm and hex digits, case and separators ignored.
std::string canonical_fingerprint(const std::string& text);

}  // namespace sh::net
