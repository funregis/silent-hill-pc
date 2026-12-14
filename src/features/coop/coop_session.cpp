// SPDX-License-Identifier: GPL-3.0-or-later
#include "features/coop/coop_session.h"

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

#include "engine/chara/chara_library.h"
#include "engine/chara/runtime/chara_data.h"
#include "engine/chara/runtime/chara_models.h"
#include "engine/entities/game/entity_host.h"
#include "engine/config/config_access.h"
#include "engine/config/pc_config.h"
#include "engine/coop/coop_link.h"
#include "engine/debug/commands/command_kit.h"
#include "engine/debug/overlay/debug_overlay.h"
#include "engine/game_state/game_state.h"
#include "engine/log/sh_log.h"
#include "engine/mods/registry.h"
#include "engine/mods/session_mods.h"
#include "engine/mods/stories.h"
#include "engine/version/engine_version.h"
#include "features/coop/coop_comms.h"
#include "features/coop/coop_data.h"
#include "features/coop/coop_master.h"
#include "features/coop/coop_master_refusal.h"
#include "features/coop/coop_portrait.h"
#include "features/coop/coop_reconnect.h"
#include "i18n/localization.h"
#include "net/crypto/room_key.h"
#include "net/discovery/stun_ping.h"
#include "net/session/net_session.h"
#include "net/transport/peer_link.h"
#include "ui/menu/menu_view.h"
#include "ui/menu/pc_debug_menu.h"
#include "ui/screens/save_screen_game.h"

extern "C" int Pc_MapWarp_Request(int map);
extern "C" void Pc_MapWarp_SetStory(const char* story);
extern "C" void Pc_MapWarp_SetDifficulty(int difficulty);
extern "C" void Pc_MapWarp_SetPoint(int point);

namespace sh::features::coop {

namespace net = sh::net;
namespace gs = sh::game_state;
using sh::console::Args;
using sh::console::ArgType;
using sh::console::Context;
using sh::debug::commands::add;
using sh::debug::commands::arg;
using sh::debug::commands::done;

namespace {

template <typename T>
constexpr bool is_play_message =
    std::is_same_v<T, net::PlayerState> || std::is_same_v<T, net::Flags> || std::is_same_v<T, net::Give> ||
    std::is_same_v<T, net::MapChange> || std::is_same_v<T, net::EventStart> || std::is_same_v<T, net::EventEnd> ||
    std::is_same_v<T, net::EnemyStates> || std::is_same_v<T, net::EnemyHit> || std::is_same_v<T, net::PlayerHit> ||
    std::is_same_v<T, net::PlayerDown> || std::is_same_v<T, net::Revive> || std::is_same_v<T, net::Checksum> ||
    std::is_same_v<T, net::RepairRequest> || std::is_same_v<T, net::Pickup> || std::is_same_v<T, net::Inventory> ||
    std::is_same_v<T, net::SceneSkip> || std::is_same_v<T, net::Effects> || std::is_same_v<T, net::Spectate> ||
    std::is_same_v<T, net::Watchers> || std::is_same_v<T, net::CameraView> || std::is_same_v<T, net::CameraCut> ||
    std::is_same_v<T, net::Drops>;

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

const char* platform_name() {
#if defined(__ANDROID__)
    return "android";
#elif defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

std::string game_version() {
    char text[32];
    std::snprintf(text, sizeof(text), "%d.%d.%d", sh::version::kMajor, sh::version::kMinor, sh::version::kPatch);
    return text;
}

// The longest nickname, in characters (the wire allows kNameMax bytes; " 16" may be added to a duplicate).
constexpr std::size_t kNicknameChars = 20;
// How long the browser keeps its connections once no menu shows it.
constexpr std::uint64_t kBrowserIdleMs = 5000;
// How often the host sends the lobby again with nothing changed but the pings.
constexpr std::uint64_t kLobbyPingsMs = 2000;

// A name as others may see it: control characters out, spaces collapsed and trimmed, at most `max_chars` characters
// and net::kNameMax bytes, cut between characters.
std::string clean_name(const std::string& text, std::size_t max_chars) {
    std::string out;
    std::size_t chars = 0;
    bool space = false;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (len == 0 || i + len > text.size()) {
            ++i;  // not UTF-8: dropped
            continue;
        }
        if (len == 1 && (c < 0x20 || c == 0x7F)) {
            ++i;
            continue;
        }
        if (len == 1 && c == ' ') {
            space = !out.empty();
            ++i;
            continue;
        }
        const std::size_t need = len + (space ? 1 : 0);
        if (chars + (space ? 2 : 1) > max_chars || out.size() + need > net::kNameMax) break;
        if (space) {
            out.push_back(' ');
            ++chars;
            space = false;
        }
        out.append(text, i, len);
        ++chars;
        i += len;
    }
    return out;
}

// A character's id as a default player name: a mod's character without its mod's namespace ("cj_player:CJ" -> "CJ").
std::string character_name(const std::string& character) {
    const auto colon = character.rfind(':');
    return colon == std::string::npos ? character : character.substr(colon + 1);
}

// The player's nickname, or his character's name without one.
std::string player_name(const std::string& character) {
    const std::string name = clean_name(sh::config::settings().coopPlayerName, kNicknameChars);
    if (!name.empty()) return name;
    return character.empty() ? std::string("Harry") : character_name(character);
}

// The room's name as the master keeps it (protocol.md section 5.1): at most 32 characters.
std::string clean_room_name(const std::string& text) { return clean_name(text, 32); }

// This game's id in sessions (coop_player_id), made once and kept: a host's ban holds on to it.
std::string player_id() {
    sh::config::Settings& c = sh::config::settings();
    if (c.coopPlayerId[0] == '\0') {
        const std::string id = net::room::new_password_salt();
        std::snprintf(c.coopPlayerId, sizeof c.coopPlayerId, "%s", id.c_str());
        sh::config::save_value("coop_player_id", id.c_str());
    }
    return c.coopPlayerId;
}

// The address of a direct route without its port: a joiner comes back from another port.
std::string address_host(const std::string& address) {
    if (!address.empty() && address.front() == '[') return address.substr(1, address.find(']') - 1);
    const auto colon = address.rfind(':');
    return colon == std::string::npos ? address : address.substr(0, colon);
}

net::NetemSettings netem() {
    const sh::config::Settings& c = sh::config::settings();
    return {c.coopDebugDelayMs, c.coopDebugJitterMs, c.coopDebugLossPercent};
}

// "host[:port]" -> address and port ("[v6]:port" for IPv6).
bool split_address(const std::string& text, std::string& host, std::uint16_t& port, std::uint16_t fallback) {
    port = fallback;
    host = text;
    if (text.empty()) return false;
    std::string port_text;
    if (text.front() == '[') {
        const auto close = text.find(']');
        if (close == std::string::npos) return false;
        host = text.substr(1, close - 1);
        if (close + 1 < text.size() && text[close + 1] == ':') port_text = text.substr(close + 2);
    } else if (std::count(text.begin(), text.end(), ':') == 1) {
        const auto colon = text.find(':');
        host = text.substr(0, colon);
        port_text = text.substr(colon + 1);
    }
    if (!port_text.empty()) {
        char* end = nullptr;
        const long p = std::strtol(port_text.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || p < 1 || p > 65535) return false;
        port = static_cast<std::uint16_t>(p);
    }
    return !host.empty();
}

const char* refuse_key(net::RefuseReason r) {
    switch (r) {
        case net::RefuseReason::ProtocolMismatch: return "ui.coop.error.protocol";
        case net::RefuseReason::VersionMismatch: return "ui.coop.error.version";
        case net::RefuseReason::BadKey: return "ui.coop.error.code";
        case net::RefuseReason::Full: return "ui.coop.error.full";
        case net::RefuseReason::InProgress: return "ui.coop.error.started";
        case net::RefuseReason::DataMismatch: return "ui.coop.error.data";
        case net::RefuseReason::ModsMismatch: return "ui.coop.error.mods";
        case net::RefuseReason::CharacterTaken: return "ui.coop.error.character";
        case net::RefuseReason::Kicked: return "ui.coop.error.kicked";
        case net::RefuseReason::Closed: return "ui.coop.error.closed";
        case net::RefuseReason::PasswordRequired: return "ui.coop.error.password_required";
        case net::RefuseReason::Banned: return "ui.coop.error.banned";
        case net::RefuseReason::Malformed: break;
    }
    return "ui.coop.error.malformed";
}

}  // namespace

sh::coop::PaceStore Session::config_pace() {
    namespace cfg = sh::config;
    return {[](std::string_view key) -> std::optional<std::string> {
                const cfg::Setting* s = cfg::find_setting(key);
                if (s == nullptr) return std::nullopt;
                return cfg::setting_text(*s);
            },
            [](std::string_view key, const std::string& value) {
                if (const cfg::Setting* s = cfg::find_setting(key)) {
                    cfg::store_setting(*s, value.c_str());
                    cfg::apply_live(key);
                }
            }};
}

// The STUN server of coop_stun_server when it is empty: public, free, and answering from near most players.
constexpr const char* kDefaultStun = "stun.cloudflare.com:3478";

// ---- the API's registration -------------------------------------------------------------------------------------

Session& session() {
    static Session s;
    return s;
}

void install() {
    sh::coop::set_api(&session());
    install_comms();
    sh::menu::set_portrait_source([](const std::string& type) {
        const Portrait* p = menu_portrait_of(type);
        return p != nullptr ? sh::menu::PortraitPicture{p->rgba.data(), p->width, p->height}
                            : sh::menu::PortraitPicture{};
    });
}

void frame() {
    Session& s = session();
    s.rejoin_frame();
    s.own_mods_frame();
    s.retry_frame();
    s.pick_frame();
    s.title_frame();
    s.seat_frame();
    if (s.busy()) s.frame();
    portrait_frame();
    voice_idle(now_ms());
}

void draw_screens() {
    if (!session().playing()) return;
    pause_draw();
    give_window_draw();
    chat_keyboard_draw();
}

// ---- opening and closing ----------------------------------------------------------------------------------------

net::IceSettings Session::ice() const {
    net::IceSettings ice;
    ice.relay_only = sh::config::settings().coopRelayOnly != 0;
    // Tests only: a direct path made impossible (docs/coop/api.md).
    const char* block = SDL_getenv("SH_COOP_TEST_BLOCK_DIRECT");
    ice.block_direct = block != nullptr && std::strcmp(block, "1") == 0;
    if (const char* bind = SDL_getenv("SH_COOP_TEST_BIND"); bind != nullptr) ice.bind_address = bind;
    if (master_) master_->add_ice(ice, chosen_relay());
    // Without a master, or a master without relays, the configured public STUN server still finds the address a NAT
    // shows outside.
    if (ice.stun.empty()) {
        std::string stun = sh::config::settings().coopStunServer;
        if (stun.empty()) stun = kDefaultStun;
        if (stun != "off") ice.stun.push_back(stun.starts_with("stun:") ? stun : "stun:" + stun);
    }
    std::string servers;
    for (const std::string& u : ice.stun) servers += " " + u;
    for (const net::TurnServer& t : ice.turn) servers += " " + t.url;
    SH_LOG_INFO(GAME, "[COOP] ICE: %zu STUN, %zu TURN%s%s%s%s;%s", ice.stun.size(), ice.turn.size(),
                ice.relay_only ? ", relay only" : "", ice.block_direct ? ", direct candidates blocked (test)" : "",
                ice.bind_address.empty() ? "" : ", bound to ", ice.bind_address.c_str(), servers.c_str());
    return ice;
}

static net::LocalInfo local_info(const std::string& character) {
    net::LocalInfo info;
    info.game_version = game_version();
    info.data_hash = base_data_hash();
    info.player_name = player_name(character);
    info.character = character;
    info.platform = platform_name();
    info.player_id = player_id();
    info.mods = active_mods();
    return info;
}

static void attach_link() {
    sh::coop::Link& l = sh::coop::link();
    l.cheats_blocked = &Session::cheats_blocked;
    l.draw_overlay = &Session::draw_overlay;
    l.network_pump = [] { session().pump(); };
}

static void detach_link() { sh::coop::link() = sh::coop::Link{}; }

Result<void> Session::host(bool listed) {
    sh::coop::HostOptions o;
    o.listed = listed;
    o.relay = relay_;
    o.story = story_;
    o.difficulty = difficulty_;
    return host_room(o);
}

Result<void> Session::host_room(const sh::coop::HostOptions& o) {
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is hosted from the title");
    reload_rules();
    const std::string url = master_url();
    const bool listed = o.listed;
    if (listed && url.empty()) return Result<void>::fail("public games need a master server (coop_master_url)");
    password_.clear();
    password_salt_.clear();
    password_key_.reset();
    if (listed && !o.password.empty()) {
        const std::optional<std::string> pw = net::room::clean_password(o.password);
        if (!pw) return Result<void>::fail("the password must be 1 to 64 bytes");
        password_ = *pw;
        password_salt_ = net::room::new_password_salt();
        password_key_ = net::room::password_key(password_, password_salt_);
    }
    room_name_ = clean_room_name(o.name);
    // The name typed is offered again next time (Create).
    if (!room_name_.empty()) {
        std::snprintf(sh::config::settings().coopRoomName, sizeof sh::config::settings().coopRoomName, "%s",
                      room_name_.c_str());
        sh::config::save_value("coop_room_name", room_name_.c_str());
    }
    // coop.json's max_players is the most a room may allow (a mod may lower it); the room's own number is the host's.
    requested_max_ = std::clamp(o.max_players, 2, std::max(2, std::min(rules().max_players, net::kMaxPlayers)));
    relay_ = o.relay;
    story_ = o.story;
    difficulty_ = std::clamp(o.difficulty, -1, 1);
    friendly_fire_percent_ = rules().friendly_fire_percent;
    monster_health_percent_ = rules().monster_health_percent;
    revive_health_percent_ = rules().revive_health_percent;
    host_save_ = o.save;
    browser_.reset();
    std::uint16_t bound = 0;
    std::unique_ptr<net::RouteSource> source =
        net::direct_route_source(static_cast<std::uint16_t>(sh::config::settings().coopPort), &bound);
    if (!source && url.empty()) return Result<void>::fail("the port is taken (coop_port)");
    port_ = bound;
    // Public or private, the room's code is the short invitation code: the master hands a public room's to who joins
    // from the list, and anyone can type it.
    code_ = !next_code_.empty() ? next_code_ : net::room::normalize_code(net::room::new_code()).value_or(std::string());
    next_code_.clear();
    name_ = player_name(rules().host_character);
    if (room_name_.empty()) room_name_ = name_;
    if (!url.empty()) master_ = MasterClient::create(url, game_version());
    if (!master_) {
        become_direct();
        return open_host(std::move(source), "direct", false);
    }
    // The master gives the lobby its id, which salts the code's key: the master's own lookup value (from the code
    // alone) never opens the handshake. The rest waits for its answer (frame()).
    MasterClient::Room room;
    room.lookup = net::room::lookup_value(code_);
    room.code = code_;
    room.listed = listed;
    room.name = room_name_;
    room.max_players = requested_max_;
    if (password_key_) {
        room.password_salt = password_salt_;
        room.password_verifier = net::room::password_verifier(password_, password_salt_);
    }
    room.story = story_;
    room.difficulty = difficulty_;
    room.relay = chosen_relay();
    room_relay_ = room.relay;
    sent_host_ping_ = -1;
    host_pinged_ = false;
    for (const net::ModInfo& m : active_mods()) room.mods.push_back({m.id, m.version, net::room::hex(m.hash), true});
    master_->open_lobby(room);
    pending_source_ = std::move(source);
    pending_ = Pending::HostLobby;
    pending_since_ms_ = now_ms();
    listed_ = listed;
    phase_ = Phase::Connecting;
    hosting_ = true;
    error_.clear();
    attach_link();
    return Result<void>::ok();
}

Result<void> Session::open_host(std::unique_ptr<net::RouteSource> source, const std::string& lobby_id, bool listed) {
    const sh::coop::Rules& r = rules();
    character_ = r.host_character;
    name_ = player_name(character_);
    max_players_ = requested_max_ > 0 ? requested_max_ : std::min(r.max_players, net::kMaxPlayers);
    lobby_id_ = lobby_id;
    listed_ = listed;
    net_ = std::make_unique<net::NetSession>();
    net_->admit_for_mods = [this](const net::Hello& hello) { return admit_mod_guest(hello); };
    net_->banned = [this](const net::Hello& hello, const std::string& address) {
        const std::string from = address_host(address);
        for (const Ban& b : bans_) {
            if ((!b.id.empty() && b.id == hello.player_id) || (!b.address.empty() && b.address == from)) {
                SH_LOG_INFO(GAME, "[COOP] %s is banned from this room: refused", hello.player_name.c_str());
                return true;
            }
        }
        return false;
    };
    net_->admit = [this](const net::Hello& hello) {
        net::Admission a;
        // The same game (its player id) again while its old link is still counted: it stopped without leaving
        // (killed, crashed) and came back, which the old link's silence shows. That place is his: the old player
        // leaves first (what he had is kept for him and his character is free), whether the room is full or closed.
        // Two games with one id that both still talk are not taken for one.
        constexpr std::uint64_t kStaleMs = 1500;
        int stale = -1;
        for (const auto& [i, q] : partners_) {
            if (!hello.player_id.empty() && q.player_id == hello.player_id && net_->silent_ms(i) >= kStaleMs) {
                stale = i;
            }
        }
        if (stale >= 0) {
            const std::uint64_t quiet = net_->silent_ms(stale);
            SH_LOG_INFO(GAME, "[COOP] %s comes back: player %d's old link (%s%llu ms silent) gives its place up",
                        hello.player_name.c_str(), stale, quiet > 3600000 ? "gone, " : "",
                        static_cast<unsigned long long>(quiet > 3600000 ? 0 : quiet));
            net_->drop(stale, net::LeaveReason::Timeout);
            on_event_left(stale, "came back", net::LeaveReason::Timeout);
            // The drop's own Left comes before his Joined, by the same index he may now take: it is no news.
            replaced_.insert(stale);
        }
        if (lobby_closed_ && stale < 0) {
            a.refuse = net::Refuse{net::RefuseReason::Closed, "the host closed the lobby"};
            return a;
        }
        // A game in progress takes players too: they arrive where the host stands (late_start).
        if (phase_ != Phase::Hosting && phase_ != Phase::Playing) {
            a.refuse = net::Refuse{net::RefuseReason::InProgress, "the game has started"};
            return a;
        }
        if (static_cast<int>(partners_.size()) + 1 >= max_players_) {
            a.refuse = net::Refuse{net::RefuseReason::Full, "the game is full"};
            return a;
        }
        int index = 1;
        while (partners_.count(index) != 0) ++index;
        const std::string pick = free_character(hello.character, index);
        if (pick.empty()) {
            a.refuse = net::Refuse{net::RefuseReason::CharacterTaken, "no character is free"};
            return a;
        }
        a.index = index;
        a.character = pick;
        Partner p;
        p.index = index;
        p.name = clean_name(hello.player_name, kNicknameChars);
        // A default name follows the character he is given.
        if (p.name.empty() || p.name == character_name(hello.character)) p.name = character_name(pick);
        p.character = pick;
        p.platform = hello.platform;
        partners_[index] = std::move(p);
        return a;
    };
    const net::LocalInfo local = local_info(character_);
    own_mods_ = local.mods;
    // Connect by address needs no invitation code: the room's password, if any, is what keeps others out.
    net_->open_key = net::room::room_key("", lobby_id_);
    if (password_key_) {
        net_->open_password_key = net::room::room_key("", *password_key_, lobby_id_);
        net_->password_salt = password_salt_;
    }
    const Result<void> opened = net_->host(std::move(source), session_key(lobby_id_), lobby_id_, local, ice(), netem());
    if (!opened) {
        net_.reset();
        master_.reset();
        return opened;
    }
    hosting_ = true;
    local_index_ = 0;
    phase_ = Phase::Hosting;
    error_.clear();
    address_ = port_ != 0 ? net::lan_address() + ":" + std::to_string(port_) : std::string();
    if (port_ != 0) {
        announcer_ = std::make_unique<net::LanAnnouncer>();
        net::LanGame g;
        g.port = port_;
        g.name = room_name_.empty() ? name_ : room_name_;
        g.version = game_version();
        g.players = 1;
        g.max_players = max_players_;
        g.lobby = lobby_id_ != "direct" && listed_ ? lobby_id_ : std::string();
        g.locked = password_key_.has_value();
        announcer_->start(g);
    }
    // The browser's room dialog lists the players from the start, the host among them.
    update_master_room();
    attach_link();
    SH_LOG_INFO(GAME, "[COOP] hosting: code %s, %s, lobby %s", net::room::group_code(code_).c_str(),
                address_.empty() ? "no direct port" : address_.c_str(), lobby_id_.c_str());
    return Result<void>::ok();
}

Result<void> Session::join(const std::string& target_text) {
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is joined from the title");
    reload_rules();
    // "<where> <code>" or "<code>" alone (through the master server).
    std::string where = target_text, code_text;
    if (const auto space = target_text.find(' '); space != std::string::npos) {
        where = target_text.substr(0, space);
        code_text = target_text.substr(space + 1);
        while (!code_text.empty() && code_text.front() == ' ') code_text.erase(code_text.begin());
    }
    std::optional<std::string> code;
    if (where.starts_with("public:") || (code_text.empty() && net::room::normalize_code(where))) {
        const std::string url = master_url();
        if (url.empty()) return Result<void>::fail("a code alone or a public game needs a master server");
        std::string lobby;
        if (where.starts_with("public:")) {
            const std::size_t n = static_cast<std::size_t>(std::strtoul(where.c_str() + 7, nullptr, 10));
            const std::vector<sh::coop::FoundGame> found = games();
            std::size_t seen = 0;
            for (const sh::coop::FoundGame& g : found) {
                if (g.where == "public" && seen++ == n) lobby = g.target;
            }
            if (lobby.empty()) return Result<void>::fail("no such public game: search again");
        }
        if (!lobby.empty()) return join_room(lobby, code_text);
        return join_code(where);
    }
    // An address alone: Connect by address (the re-join after a mods restart of such a join, too).
    if (code_text.empty() && !where.starts_with("lan:")) return join_address(where, join_password_);
    code = net::room::normalize_code(code_text);
    if (!code) return Result<void>::fail("the room code is missing or mistyped");
    std::string host;
    std::uint16_t port = 0;
    if (where.starts_with("lan:")) {
        const std::size_t n = static_cast<std::size_t>(std::strtoul(where.c_str() + 4, nullptr, 10));
        const std::vector<sh::coop::FoundGame> found = games();
        std::size_t seen = 0;
        bool hit = false;
        for (const sh::coop::FoundGame& g : found) {
            if (g.where != "lan") continue;
            if (seen++ == n) {
                hit = split_address(g.target, host, port, 0);
                break;
            }
        }
        if (!hit) return Result<void>::fail("no such game on the local network: search again");
    } else if (!split_address(where, host, port, static_cast<std::uint16_t>(sh::config::settings().coopPort))) {
        return Result<void>::fail("the address is not host[:port]");
    }
    std::shared_ptr<net::SignalRoute> route = net::direct_route(host, port);
    if (!route) return Result<void>::fail("cannot reach " + host);
    stop_browsing();
    password_key_.reset();
    address_ = host + ":" + std::to_string(port);
    const Result<void> r = open_join(std::move(route), *code, "direct");
    // A host reached by its address may have a room on the master: its challenge names the lobby that salts the key.
    if (r && net_) {
        net_->key_for_lobby = [code = *code](const std::string& lobby) { return net::room::room_key(code, lobby); };
    }
    return r;
}

Result<void> Session::join_code(const std::string& typed) {
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is joined from the title");
    const std::optional<std::string> code = net::room::normalize_code(typed);
    if (!code) return Result<void>::fail("ui.coop.error.bad_code");
    const std::string url = master_url();
    if (url.empty()) return Result<void>::fail("ui.coop.error.no_master");
    join_password_.clear();
    reload_rules();
    stop_browsing();
    master_ = MasterClient::create(url, game_version());
    if (!master_) return Result<void>::fail("ui.coop.browser.unreachable");
    code_ = *code;
    password_key_.reset();
    master_->find(net::room::lookup_value(code_));
    pending_ = Pending::Join;
    pending_since_ms_ = now_ms();
    phase_ = Phase::Connecting;
    hosting_ = false;
    error_.clear();
    attach_link();
    return Result<void>::ok();
}

Result<void> Session::join_address(const std::string& address, const std::string& password) {
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is joined from the title");
    std::string text = address;
    while (!text.empty() && text.front() == ' ') text.erase(text.begin());
    while (!text.empty() && text.back() == ' ') text.pop_back();
    std::string host;
    std::uint16_t port = 0;
    if (text.empty() || !split_address(text, host, port, static_cast<std::uint16_t>(sh::config::settings().coopPort))) {
        return Result<void>::fail("ui.coop.error.bad_address");
    }
    std::optional<std::string> pw;
    if (!password.empty()) {
        pw = net::room::clean_password(password);
        if (!pw) return Result<void>::fail("ui.coop.error.password_required");
    }
    reload_rules();
    std::shared_ptr<net::SignalRoute> route = net::direct_route(host, port);
    if (!route) return Result<void>::fail("ui.coop.error.bad_address");
    stop_browsing();
    password_key_.reset();
    address_ = host + ":" + std::to_string(port);
    join_password_ = pw.value_or(std::string());
    // The host's salt is known once it asked for the password; until then the plain open key asks it.
    const auto salt = address_salts_.find(address_);
    if (pw && salt != address_salts_.end()) password_key_ = net::room::password_key(*pw, salt->second);
    const Result<void> r = open_join(std::move(route), std::string(), "direct");
    if (r && net_) {
        net_->key_for_lobby = [key = password_key_](const std::string& lobby) {
            return key ? net::room::room_key("", *key, lobby) : net::room::room_key("", lobby);
        };
    }
    return r;
}

void Session::retry_frame() {
    if (retry_address_.empty() || active()) return;
    const std::string address = std::move(retry_address_);
    retry_address_.clear();
    if (const Result<void> r = join_address(address, join_password_); !r) fail("ui.coop.error.connect", r.error());
}

Result<void> Session::join_room(const std::string& target, const std::string& secret) {
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is joined from the title");
    std::optional<sh::coop::FoundGame> room;
    for (const sh::coop::FoundGame& g : games()) {
        if (g.target == target) room = g;
    }
    // A lobby id straight from the console: a public room not in the list.
    if (!room && target.starts_with("l-")) {
        sh::coop::FoundGame g;
        g.where = "public";
        g.target = g.lobby = target;
        room = g;
    }
    if (!room) return Result<void>::fail("ui.coop.error.not_found");
    const std::string url = master_url();
    // A LAN host without a room on the master: its invitation code is the secret.
    if (room->lobby.empty() || url.empty()) {
        if (room->where != "lan") return Result<void>::fail("ui.coop.error.no_master");
        return join_address(room->target, room->locked ? secret : std::string());
    }
    std::string verifier;
    password_key_.reset();
    if (room->locked) {
        const std::optional<std::string> pw = net::room::clean_password(secret);
        if (!pw) return Result<void>::fail("ui.coop.error.password_required");
        if (room->password_salt.empty()) return Result<void>::fail("ui.coop.error.password_required");
        verifier = net::room::password_verifier(*pw, room->password_salt);
        password_key_ = net::room::password_key(*pw, room->password_salt);
    }
    join_password_.clear();
    reload_rules();
    stop_browsing();
    master_ = MasterClient::create(url, game_version());
    if (!master_) return Result<void>::fail("ui.coop.browser.unreachable");
    code_.clear();
    room_name_ = clean_room_name(room->name);
    master_->join_public(room->lobby, verifier);
    join_requested_ = true;
    pending_ = Pending::Join;
    pending_since_ms_ = now_ms();
    phase_ = Phase::Connecting;
    hosting_ = false;
    error_.clear();
    attach_link();
    return Result<void>::ok();
}

Result<void> Session::open_join(std::shared_ptr<net::SignalRoute> route, const std::string& code,
                                const std::string& lobby_id) {
    if (!route) return Result<void>::fail("no way to the host");
    character_ = rules().joiner_character;
    name_ = player_name(character_);
    shown_name_.clear();
    code_ = code;
    lobby_id_ = lobby_id;
    net_ = std::make_unique<net::NetSession>();
    const Result<void> opened =
        net_->join(std::move(route), session_key(lobby_id_), local_info(character_), ice(), netem());
    if (!opened) {
        net_.reset();
        return opened;
    }
    scanner_.reset();
    hosting_ = false;
    phase_ = Phase::Connecting;
    error_.clear();
    attach_link();
    SH_LOG_INFO(GAME, "[COOP] joining %s (lobby %s)", address_.empty() ? "through the master" : address_.c_str(),
                lobby_id_.c_str());
    return Result<void>::ok();
}

// What one game of the session leaves behind (the room, its players and their link stay): cleared when the session
// ends and when a game everyone lost goes back to the room's lobby.
void Session::clear_game() {
    enemies_.clear();
    pending_events_.clear();
    passed_doors_.clear();
    allowed_events_.clear();
    scene_.reset();
    held_flags_.clear();
    ended_scene_.reset();
    skip_in_.reset();
    skip_taken_step_ = -1;
    page_in_.reset();
    skip_sent_step_ = -1;
    skip_requested_ = false;
    script_event_play_.clear();
    has_last_spot_ = false;
    start_words_.clear();
    start_own_.clear();
    start_story_flags_ = false;
    flag_out_.clear();
    local_flags_.clear();
    remote_flags_.clear();
    if (wears_model_) {
        sh::chara::CharaModels::set_model_override(sh::chara::kPlayerChara, {});
        sh::entities::game::wear_player_clips(nullptr);
        wear_portrait(nullptr);
    }
    if (!worn_portrait_.empty()) sh::mods::registry().clear_override(worn_portrait_);
    worn_portrait_.clear();
    wears_model_ = false;
    worn_model_.clear();
    dead_ = false;
    all_down_ = false;
    game_over_again_ = false;
    watching_ = -1;
    spectate_sent_ = -2;
    spectating_.clear();
    watchers_sent_.clear();
    watchers_ = 0;
    view_sender_.restart();
    watched_view_.clear();
    watched_mode_ = 0;
    views_sent_ = view_cuts_sent_ = view_bytes_sent_ = views_taken_ = 0;
    last_state_.reset();
    start_sync_ = false;
    kit_given_ = false;
    late_ = false;
    late_kit_.clear();
    sent_items_.clear();
    last_inventory_ms_ = 0;
    sent_health_ = -1;
    restore_.clear();
    restore_items_.reset();
    restore_health_.reset();
    dropped_.clear();
    effects_out_.clear();
    paper_maps_sent_ = 0;
    enemies_dead_known_.clear();
    map_vars_.clear();
    drops_.clear();
    own_pickup_ = {};
    ghosts_.clear();
    pickup_claims_.clear();
    skip_asked_step_ = -1;
    from_save_ = false;
    snapshot_ = {};
    closing_screen_ = false;
    checks_ = checks_matched_ = repairs_ = 0;
    if (!give_item_.empty()) give_window_close();
    give_item_.clear();
    lost_ = false;
}

void Session::close_all(const std::string& why_key, const std::string& detail) {
    if (world_attached_) detach_world();
    drop_seat();
    host_lost_ms_ = 0;
    // The lobby's voice and chat (the game's went with the world).
    voice_detach();
    chat_clear();
    if (net_) net_->close(hosting_ ? net::LeaveReason::HostClosed : net::LeaveReason::Quit);
    net_.reset();
    reset_mods();
    if (master_) master_->close();
    master_.reset();
    pending_ = Pending::None;
    pending_source_.reset();
    announcer_.reset();
    partners_.clear();
    replaced_.clear();
    hosting_ = false;
    ready_ = false;
    friendly_fire_ = false;
    friendly_fire_percent_ = rules().friendly_fire_percent;
    monster_health_percent_ = rules().monster_health_percent;
    revive_health_percent_ = rules().revive_health_percent;
    allow_cheats_ = false;
    password_key_.reset();
    host_save_.clear();
    shown_name_.clear();
    room_name_.clear();
    lobby_closed_ = false;
    bans_.clear();
    skip_mode_ = net::SkipMode::Host;
    checkpoint_.clear();
    clear_game();
    detach_link();
    if (!why_key.empty()) {
        error_ = why_key + (detail.empty() ? std::string() : "|" + detail);
        SH_LOG_INFO(GAME, "[COOP] session ended: %s %s", why_key.c_str(), detail.c_str());
    }
}

void Session::fail(const std::string& key, const std::string& detail) {
    // The world of a shared game is the session's: a joiner's is the host's copy and a player who is out has no
    // controls, so nobody plays on in it alone. Every game still in it goes back to the title and says why there; a
    // game over everyone lost plays out first (it ends at the title by itself).
    const bool in_game = phase_ == Phase::Playing && key != "ui.coop.game_over" &&
                         static_cast<int>(gs::game_state()) > static_cast<int>(gs::GameState::MainMenu);
    close_all(key, detail);
    phase_ = Phase::Failed;
    if (!in_game) {
        notice(key.c_str(), detail);
        return;
    }
    SH_LOG_INFO(GAME, "[COOP] the session ended under the game: back to the title");
    title_notice_ = key;
    notice_text_.clear();
    gs::request_warm_reset();
}

// Every game of a game everyone lost goes back to the room's lobby by itself when its game over has played out; the
// link stays. A joiner comes back ready (the host starts when every game is back); the host may continue from the
// session's last save point (checkpoint_).
void Session::back_to_lobby() {
    if (world_attached_) detach_world();
    clear_game();
    lost_ = true;
    for (auto& [i, p] : partners_) {
        p.alive = true;
        p.drops_sent = false;
        p.map.clear();
        p.body = {};
    }
    phase_ = hosting_ ? Phase::Hosting : Phase::Lobby;
    if (hosting_) {
        broadcast_lobby();
    } else {
        (void)set_ready(true);
    }
    lobby_menu_since_ms_ = now_ms();
    notice("ui.coop.game_over");
    SH_LOG_INFO(GAME, "[COOP] the game everyone lost is over: back in the room's lobby (checkpoint %s)",
                checkpoint_.empty() ? "none" : checkpoint_.c_str());
}

// The Multiplayer screen opens by itself over the title after a lost game; the title may take a few frames before it
// lets a menu open over it.
void Session::lobby_menu_frame(std::uint64_t now) {
    if (lobby_menu_since_ms_ == 0) return;
    if (Pc_DebugMenu_OpenById("multiplayer") != 0 || now - lobby_menu_since_ms_ > 10000) lobby_menu_since_ms_ = 0;
}

Result<void> Session::continue_game() {
    if (phase_ != Phase::Hosting) return Result<void>::fail("only the host starts, from the lobby");
    if (checkpoint_.empty()) return start();
    const std::string slot = checkpoint_;
    return start_save(slot);
}

// Everyone is down: the host's lobby waits for every game to come back from its game over (each says it is ready).
void Session::game_lost() {
    all_down_ = true;
    if (!hosting_) return;
    for (auto& [i, p] : partners_) p.ready = false;
}

void Session::leave() {
    browser_.reset();
    scanner_.reset();
    if (phase_ == Phase::Off) return;
    close_all({}, {});
    phase_ = Phase::Off;
    error_.clear();
    SH_LOG_INFO(GAME, "[COOP] left the session");
}

// ---- the lobby --------------------------------------------------------------------------------------------------

std::string Session::free_character(const std::string& wanted, int for_index) const {
    const sh::coop::Rules& r = rules();
    const auto taken = [&](const std::string& id) {
        const sh::coop::Playable* p = r.playable(id);
        if (p == nullptr) return true;
        if (!p->unique) return false;
        if (for_index != local_index_ && character_ == id) return true;
        for (const auto& [i, partner] : partners_) {
            if (i != for_index && partner.character == id) return true;
        }
        return false;
    };
    if (!wanted.empty() && !taken(wanted)) return wanted;
    if (!taken(r.joiner_character)) return r.joiner_character;
    for (const sh::coop::Playable& p : r.characters) {
        if (!taken(p.id)) return p.id;
    }
    // More players than characters (up to 16 in a room): one is worn twice, the one worn least, Harry 1, Harry 2.
    if (for_index != local_index_ || hosting_) {
        std::string least;
        int least_count = 1 << 20;
        for (const sh::coop::Playable& p : r.characters) {
            int count = character_ == p.id && for_index != local_index_ ? 1 : 0;
            for (const auto& [i, partner] : partners_) count += i != for_index && partner.character == p.id ? 1 : 0;
            if (count < least_count) {
                least_count = count;
                least = p.id;
            }
        }
        if (!wanted.empty() && r.playable(wanted) != nullptr) return wanted;
        return least;
    }
    return {};
}

void Session::broadcast_lobby(bool changed) {
    if (!net_ || !hosting_) return;
    lobby_sent_ms_ = now_ms();
    net::Lobby lobby;
    lobby.difficulty = static_cast<std::int8_t>(difficulty_);
    lobby.story = story_;
    lobby.started = phase_ == Phase::Playing;
    lobby.allow_cheats = allow_cheats_;
    lobby.room_name = room_name_;
    lobby.skip_mode = skip_mode_;
    lobby.friendly_fire = friendly_fire_;
    lobby.friendly_fire_percent = static_cast<std::uint16_t>(friendly_fire_percent_);
    lobby.monster_health_percent = static_cast<std::uint16_t>(monster_health_percent_);
    lobby.revive_health_percent = static_cast<std::uint8_t>(revive_health_percent_);
    for (auto& [key, value] : sh::coop::pace_of(config_pace())) {
        lobby.pace.push_back({std::move(key), std::move(value)});
    }
    const std::map<int, std::string> shown = shown_names();
    lobby.players.push_back({0, shown.at(0), character_, ready_, 0});
    for (const auto& [i, p] : partners_) {
        const int ping = ping_of(i);
        lobby.players.push_back({static_cast<std::uint8_t>(i), shown.at(i), p.character, p.ready,
                                 static_cast<std::uint16_t>(ping < 0 ? net::kUnknownPing : std::min(ping, 65534))});
    }
    net_->broadcast(lobby, static_cast<std::uint32_t>(gs::tick_count()));
    if (!changed) return;
    if (announcer_) announcer_->update(static_cast<int>(partners_.size()) + 1, phase_ == Phase::Playing);
    update_master_room();
}

void Session::update_master_room() {
    if (!master_ || !hosting_) return;
    std::vector<sh::coop::FoundGame::Player> roster;
    for (const auto& [i, name] : shown_names()) {
        roster.push_back({name, i == 0 ? character_ : partners_.count(i) != 0 ? partners_.at(i).character : ""});
    }
    master_->update_lobby(roster, phase_ == Phase::Playing, phase_ == Phase::Playing ? local_map() : std::string());
}

Result<void> Session::set_ready(bool ready) {
    // A guest fetching the host's mods says now whether he comes back ready from the restart.
    if (phase_ == Phase::Mods && !hosting_) {
        ready_ = ready;
        return Result<void>::ok();
    }
    if (phase_ != Phase::Hosting && phase_ != Phase::Lobby) return Result<void>::fail("not in a lobby");
    ready_ = ready;
    if (hosting_) {
        broadcast_lobby();
    } else if (net_) {
        net_->send(0, net::Ready{ready}, 0);
    }
    return Result<void>::ok();
}

Result<void> Session::pick_character(const std::string& id) {
    if (phase_ != Phase::Hosting && phase_ != Phase::Lobby) return Result<void>::fail("not in a lobby");
    if (rules().playable(id) == nullptr) return Result<void>::fail("no character " + id + " in coop.json");
    if (hosting_) {
        if (free_character(id, 0) != id) return Result<void>::fail(id + " is taken");
        if (name_ == character_) name_ = player_name(id);
        character_ = id;
        broadcast_lobby();
    } else if (net_) {
        net_->send(0, net::PickCharacter{id}, 0);
    }
    return Result<void>::ok();
}

Result<void> Session::set_difficulty(int difficulty) {
    if (phase_ != Phase::Hosting) return Result<void>::fail("only the host chooses, in the lobby");
    difficulty_ = std::clamp(difficulty, -1, 1);
    broadcast_lobby();
    return Result<void>::ok();
}

Result<void> Session::set_story(const std::string& story) {
    if (phase_ != Phase::Hosting) return Result<void>::fail("only the host chooses, in the lobby");
    if (story.size() > net::kIdMax) return Result<void>::fail("story id too long");
    story_ = story;
    broadcast_lobby();
    return Result<void>::ok();
}

Result<void> Session::set_cheats(bool allowed) {
    if (phase_ != Phase::Hosting) return Result<void>::fail("only the host chooses, in the lobby");
    allow_cheats_ = allowed;
    broadcast_lobby();
    return Result<void>::ok();
}

Result<void> Session::start() { return start_on({}); }

Result<void> Session::rename_room(const std::string& name) {
    if (!hosting_ || !net_) return Result<void>::fail("only the host renames the room");
    const std::string clean = clean_room_name(name);
    if (clean.empty()) return Result<void>::fail("ui.coop.error.bad_room_name");
    if (clean == room_name_) return Result<void>::ok();
    room_name_ = clean;
    std::snprintf(sh::config::settings().coopRoomName, sizeof sh::config::settings().coopRoomName, "%s",
                  clean.c_str());
    sh::config::save_value("coop_room_name", clean.c_str());
    if (announcer_) announcer_->rename(clean);
    if (master_) master_->set_name(clean);
    broadcast_lobby();
    SH_LOG_INFO(GAME, "[COOP] the room is now called '%s'", clean.c_str());
    return Result<void>::ok();
}

Result<void> Session::kick(int index, bool ban) {
    if (!hosting_ || !net_) return Result<void>::fail("only the host sends players away");
    const auto it = partners_.find(index);
    if (index == local_index_ || it == partners_.end()) return Result<void>::fail("no such player");
    const std::string name = name_of(index);
    if (ban) {
        Ban b;
        b.name = name;
        for (const net::PeerInfo& info : net_->peers()) {
            if (info.index != index || info.mesh) continue;
            b.id = info.player_id;
            b.address = address_host(info.address);
        }
        bans_.push_back(std::move(b));
    }
    SH_LOG_INFO(GAME, "[COOP] %s player %d (%s)%s", ban ? "banned" : "kicked", index, name.c_str(),
                ban && !bans_.back().address.empty() ? (" at " + bans_.back().address).c_str() : "");
    net_->drop(index, ban ? net::LeaveReason::Banned : net::LeaveReason::Kicked);
    notice(ban ? "ui.coop.banned_notice" : "ui.coop.kicked_notice", name);
    return Result<void>::ok();
}

Result<void> Session::unban(const std::string& name) {
    if (!hosting_) return Result<void>::fail("only the host lifts a ban");
    const auto it = std::find_if(bans_.begin(), bans_.end(), [&](const Ban& b) { return b.name == name; });
    if (it == bans_.end()) return Result<void>::fail("no ban of " + name);
    bans_.erase(it);
    SH_LOG_INFO(GAME, "[COOP] %s may join again", name.c_str());
    return Result<void>::ok();
}

void Session::set_relay(const std::string& region) {
    if (!active()) relay_ = region;
}

std::vector<sh::coop::Api::Region> Session::relay_regions() const {
    if (master_) return master_->regions();
    if (browser_) return browser_->regions();
    return {};
}

std::vector<sh::coop::Api::StoryRow> Session::stories() const {
    std::vector<StoryRow> out;
    for (const sh::mods::Story& st : sh::mods::active_stories()) out.push_back({st.decl.id, st.decl.title});
    return out;
}

std::string Session::clipboard() const {
    char* text = SDL_GetClipboardText();
    std::string out = text != nullptr ? text : "";
    SDL_free(text);
    return out;
}

void Session::copy(const std::string& text) {
    if (!SDL_SetClipboardText(text.c_str())) SH_LOG_WARN(GAME, "[COOP] clipboard: %s", SDL_GetError());
}

Result<void> Session::everyone_ready() {
    std::string names;
    for (const auto& [i, p] : partners_) {
        if (!p.ready) names += (names.empty() ? "" : ", ") + name_of(i);
    }
    if (names.empty()) return Result<void>::ok();
    // A toast over the lobby, which stays open: the host sees who holds the start up.
    notice("ui.coop.start.not_ready", names);
    return Result<void>::fail("ui.coop.start.not_ready|" + names);
}

Result<void> Session::start_on(const std::string& map) {
    if (phase_ != Phase::Hosting) return Result<void>::fail("only the host starts, from the lobby");
    if (!map.empty() && !allow_cheats_) return Result<void>::fail("another map needs cheats allowed (coop_cheats 1)");
    if (!map.empty() && gs::map_find(map.c_str()) < 0) return Result<void>::fail("no map " + map);
    if (const Result<void> ready = everyone_ready(); !ready) return ready;
    net::Start s;
    s.difficulty = static_cast<std::int8_t>(difficulty_);
    s.story = story_;
    s.allow_cheats = allow_cheats_;
    s.map = map;
    start_map_ = map;
    net_->broadcast(s, 0);
    phase_ = Phase::Playing;
    broadcast_lobby();
    begin_game();
    return Result<void>::ok();
}

// Every player's game starts the same new game: the host's difficulty and story, on the story's first map (the base
// story at the cafe door, as after the cafe, coop.json new_game), each player in his own character.
void Session::begin_game(const std::string& save_file) {
    lost_ = false;
    const sh::coop::Rules& r = rules();
    const std::string& name = !save_file.empty() ? save_file : start_map_.empty() ? r.start_map : start_map_;
    const int map = save_file.empty() ? gs::map_find(name.c_str()) : 0;
    if (map < 0) {
        fail("ui.coop.error.start", name);
        return;
    }
    // The lobby's menu closes for everyone, not only for the host who picked Start.
    if (Pc_DebugMenu_IsOpen() != 0) Pc_DebugMenu_Close();
    if (!save_file.empty()) {
        // The save's own map, flags and difficulty come in through the load screen, as a quick load's do.
        PcSaveGame_OpenFileLoad(save_file.c_str());
    } else {
        Pc_MapWarp_SetDifficulty(difficulty_);
        Pc_MapWarp_SetStory(story_.c_str());
        // The base story's shared start: its map point and the story before it done; a late joiner instead takes
        // the host's flags (start_words_), both set before the map loads so that nothing of it plays again.
        start_story_flags_ = !late_ && story_.empty() && start_map_.empty();
        if (start_story_flags_) Pc_MapWarp_SetPoint(r.start_point);
        if (start_story_flags_ || late_) sh::coop::link().new_game_flags = &Session::new_game_flags_hook;
        if (Pc_MapWarp_Request(map) == 0) {
            fail("ui.coop.error.start", "warp");
            return;
        }
    }
    phase_ = Phase::Playing;
    attach_world();
    // The player wears the character he picked (its as_player model); Harry's controls and animations stay.
    const sh::coop::Playable* own = r.playable(character_);
    const int own_type = Pc_CharaIdFind(own != nullptr ? own->chara.c_str() : character_.c_str());
    const sh::chara::CharacterDef* def = own_type > 0 ? sh::chara::type_def(own_type) : nullptr;
    if (def != nullptr && !def->player_model.empty() && own_type != sh::chara::kPlayerChara) {
        sh::chara::CharaModels::set_model_override(sh::chara::kPlayerChara, def->player_model);
        worn_model_ = sh::chara::CharaModels::model_override(sh::chara::kPlayerChara);
        wears_model_ = true;
        // His own clips, when the character brings some, in place of the player's (the partners see them in the
        // pose this game sends).
        sh::entities::game::wear_player_clips(def);
        // A character without a portrait of his own gets one drawn from his model (coop_portrait.h).
        wear_portrait(def);
        // And his portrait on the inventory screen, when the character has one (as sh.player.set_character does).
        const sh::chara::CharacterDef* harry = sh::chara::type_def(sh::chara::kPlayerChara);
        if (harry != nullptr && !harry->portrait.empty() && !def->player_portrait.empty() &&
            sh::mods::registry().set_override(harry->portrait, def->player_portrait)) {
            worn_portrait_ = harry->portrait;
        }
        SH_LOG_INFO(GAME, "[COOP] this player wears %s (portrait %s)", def->player_model.c_str(),
                    worn_portrait_.empty() ? "Harry's: the character has none" : def->player_portrait.c_str());
    }
    SH_LOG_INFO(GAME, "[COOP] the game starts on %s, difficulty %d, story '%s', %d players", name.c_str(),
                difficulty_, story_.c_str(), static_cast<int>(partners_.size()) + 1);
}

// ---- the network of a frame ---------------------------------------------------------------------------------------

void Session::on_event_joined(int peer) {
    if (hosting_) {
        SH_LOG_INFO(GAME, "[COOP] player %d joined: %s as %s", peer, partners_[peer].name.c_str(),
                    partners_[peer].character.c_str());
        notice("ui.coop.joined", partners_[peer].name);
        for (const net::PeerInfo& info : net_->peers()) {
            if (info.index == peer && !info.mesh) partners_[peer].player_id = info.player_id;
        }
        // A player who comes back to the game in progress is the character he was (his Start follows this lobby).
        if (phase_ == Phase::Playing) {
            Partner& p = partners_[peer];
            const auto back = dropped_of(p);
            if (back != dropped_.end() && !back->second.character.empty() && back->second.character != p.character &&
                free_character(back->second.character, peer) == back->second.character) {
                SH_LOG_INFO(GAME, "[COOP] player %d comes back as %s", peer, back->second.character.c_str());
                if (p.name == p.character) p.name = back->second.character;
                p.character = back->second.character;
            }
        }
        broadcast_lobby();
        if (phase_ == Phase::Playing) late_start(peer);
        return;
    }
    // The joiner's link to the host is up: the lobby follows from the host.
    phase_ = Phase::Lobby;
    for (const net::PeerInfo& info : net_->peers()) {
        if (info.index == 0) character_ = character_.empty() ? info.character : character_;
    }
    local_index_ = net_->local_index();
}

void Session::on_event_left(int peer, const std::string& why, net::LeaveReason leave) {
    if (!hosting_ && peer == 0) {
        if (leave == net::LeaveReason::Kicked || leave == net::LeaveReason::Banned) {
            fail(leave == net::LeaveReason::Banned ? "ui.coop.error.banned" : "ui.coop.error.kicked", "");
            return;
        }
        // After a game over for everyone the host's session ends with it: the same end as this game's own.
        fail(all_down_ ? "ui.coop.game_over" : "ui.coop.error.host_left", all_down_ ? std::string() : why);
        return;
    }
    if (forget_mod_guest(peer, why)) return;
    const auto it = partners_.find(peer);
    if (it == partners_.end()) return;
    // A player the host sent away has had his notice (kick).
    if (leave != net::LeaveReason::Kicked && leave != net::LeaveReason::Banned) notice("ui.coop.left", it->second.name);
    SH_LOG_INFO(GAME, "[COOP] player %d (%s) left: %s", peer, it->second.name.c_str(), why.c_str());
    // What he had stays with the host: a player who comes back (the same game, else the same name) gets it again.
    // His story items go to the host at once, so the story never waits for a player who may not come back.
    if (hosting_ && phase_ == Phase::Playing && (!it->second.items.empty() || !it->second.alive)) {
        sh::coop::SavedPartner kept;
        kept.name = it->second.name;
        kept.character = it->second.character;
        // A player who left while down comes back down (his last health is from before he fell).
        kept.health = it->second.alive && it->second.health > 0 ? it->second.health : sh::coop::SavedPartner::kDown;
        for (const net::KitEntry& k : it->second.items) {
            if (item_role(k.item) == sh::coop::ItemRole::Story) {
                take_give(peer, net::Give{static_cast<std::uint8_t>(peer), static_cast<std::uint8_t>(local_index_),
                                          k.item, k.count});
                continue;
            }
            kept.items.push_back({k.item, k.count});
        }
        SH_LOG_INFO(GAME, "[COOP] kept player %d's inventory (%d items, health %d) for his return", peer,
                    static_cast<int>(kept.items.size()), it->second.health);
        dropped_[it->second.player_id.empty() ? "name:" + kept.name : it->second.player_id] = std::move(kept);
    }
    for (auto g = ghosts_.begin(); g != ghosts_.end();) g = g->second.player == peer ? ghosts_.erase(g) : std::next(g);
    for (auto c = pickup_claims_.begin(); c != pickup_claims_.end();) {
        c = c->second.player == peer ? pickup_claims_.erase(c) : std::next(c);
    }
    partners_.erase(it);
    for (auto& [slot, e] : enemies_) {
        if (e.owner == peer) e.owner = 0;
    }
    if (hosting_) {
        watchers_sent_.erase(peer);
        set_spectating(peer, -1);
        broadcast_lobby();
    }
    if (phase_ == Phase::Playing) check_all_down();
}

void Session::on_message(int peer, const net::Message& m) {
    const std::uint64_t now = now_ms();
    std::visit(
        [&](const auto& body) {
            using T = std::decay_t<decltype(body)>;
            // Back in the lobby after a lost game, the play of a game still showing its game over is nothing here.
            if constexpr (is_play_message<T>) {
                if (lost_) return;
            }
            if constexpr (std::is_same_v<T, net::Lobby>) {
                if (hosting_ || peer != 0) return;
                std::map<int, Partner> next;
                for (const net::LobbyPlayer& p : body.players) {
                    if (p.index == local_index_) {
                        character_ = p.character;
                        ready_ = p.ready;
                        shown_name_ = p.name;
                        continue;
                    }
                    Partner q = partners_.count(p.index) != 0 ? std::move(partners_[p.index]) : Partner{};
                    q.index = p.index;
                    q.name = p.name;
                    q.character = p.character;
                    q.ready = p.ready;
                    q.lobby_ping_ms = p.ping_ms == net::kUnknownPing ? -1 : p.ping_ms;
                    next[p.index] = std::move(q);
                }
                partners_ = std::move(next);
                // The last living partner may have left.
                if (phase_ == Phase::Playing) check_all_down();
                if (!body.room_name.empty()) room_name_ = body.room_name;
                difficulty_ = body.difficulty;
                story_ = body.story;
                allow_cheats_ = body.allow_cheats;
                skip_mode_ = body.skip_mode;
                friendly_fire_ = body.friendly_fire;
                friendly_fire_percent_ = body.friendly_fire_percent;
                monster_health_percent_ = body.monster_health_percent;
                revive_health_percent_ = body.revive_health_percent;
                sh::coop::PaceValues pace;
                for (const net::PaceSetting& p : body.pace) pace.emplace_back(p.key, p.value);
                for (const sh::coop::PaceChange& c : pace_.apply(pace, config_pace())) {
                    SH_LOG_INFO(GAME, "[COOP] the host's pace: %s %s -> %s for this session", c.key.c_str(),
                                c.before.c_str(), c.after.c_str());
                }
            } else if constexpr (std::is_same_v<T, net::Ready>) {
                if (!hosting_) return;
                if (auto it = partners_.find(peer); it != partners_.end()) it->second.ready = body.ready;
                broadcast_lobby();
            } else if constexpr (std::is_same_v<T, net::PickCharacter>) {
                if (!hosting_ || phase_ != Phase::Hosting) return;
                if (auto it = partners_.find(peer); it != partners_.end() && free_character(body.character, peer) ==
                                                                                   body.character) {
                    // A default name follows the character.
                    if (it->second.name == it->second.character) it->second.name = body.character;
                    it->second.character = body.character;
                }
                broadcast_lobby();
            } else if constexpr (std::is_same_v<T, net::Rename>) {
                if (!hosting_) return;
                const auto it = partners_.find(peer);
                const std::string name = clean_name(body.name, kNicknameChars);
                if (it == partners_.end() || name.empty() || name == it->second.name) return;
                SH_LOG_INFO(GAME, "[COOP] player %d (%s) is now called '%s'", peer, it->second.name.c_str(),
                            name.c_str());
                it->second.name = name;
                broadcast_lobby();
            } else if constexpr (std::is_same_v<T, net::Start>) {
                if (hosting_ || peer != 0 || phase_ != Phase::Lobby) return;
                difficulty_ = body.difficulty;
                story_ = body.story;
                allow_cheats_ = body.allow_cheats;
                start_map_ = body.allow_cheats || body.late ? body.map : std::string();
                late_ = body.late;
                late_kit_ = body.kit;
                late_x_ = body.x;
                late_z_ = body.z;
                late_yaw_ = body.yaw;
                start_words_ = body.flag_words;
                start_own_ = body.own_flags;
                if (body.snapshot_blob != 0 && !body.late) {
                    const std::string file = joiner_save_file(body.snapshot_blob);
                    if (file.empty()) return;  // joiner_save_file failed the session
                    from_save_ = true;
                    begin_game(file);
                    return;
                }
                begin_game();
            } else if constexpr (std::is_same_v<T, net::PlayerState>) {
                take_player_state(peer, body, now);
            } else if constexpr (std::is_same_v<T, net::CameraView>) {
                take_camera(peer, body, false, now);
            } else if constexpr (std::is_same_v<T, net::CameraCut>) {
                take_camera(peer, body.view, true, now);
            } else if constexpr (std::is_same_v<T, net::Spectate>) {
                if (hosting_ && peer != 0) set_spectating(peer, body.player == net::kNobody ? -1 : body.player);
            } else if constexpr (std::is_same_v<T, net::Watchers>) {
                if (hosting_ || peer != 0) return;
                // A new watcher gets a whole view at once, reliably.
                if ((body.players & ~watchers_) != 0) view_sender_.restart();
                watchers_ = body.players;
            } else if constexpr (std::is_same_v<T, net::Flags>) {
                take_flags(peer, body);
            } else if constexpr (std::is_same_v<T, net::Give>) {
                take_give(peer, body);
            } else if constexpr (std::is_same_v<T, net::EventStart>) {
                take_event_start(peer, body);
            } else if constexpr (std::is_same_v<T, net::SceneSkip>) {
                take_scene_skip(peer, body);
            } else if constexpr (std::is_same_v<T, net::Effects>) {
                take_effects(peer, body);
            } else if constexpr (std::is_same_v<T, net::PlayerHit>) {
                take_player_hit(peer, body);
            } else if constexpr (std::is_same_v<T, net::Pickup>) {
                take_pickup(peer, body);
            } else if constexpr (std::is_same_v<T, net::EnemyStates>) {
                take_enemies(peer, body, now);
            } else if constexpr (std::is_same_v<T, net::EnemyHit>) {
                take_enemy_hit(peer, body);
            } else if constexpr (std::is_same_v<T, net::PlayerDown>) {
                take_down(peer, body);
            } else if constexpr (std::is_same_v<T, net::Drops>) {
                take_drops(peer, body);
            } else if constexpr (std::is_same_v<T, net::Revive>) {
                take_revive(peer, body);
            } else if constexpr (std::is_same_v<T, net::Cheat>) {
                take_cheat(peer, body);
            } else if constexpr (std::is_same_v<T, net::Checksum>) {
                take_checksum(peer, body);
            } else if constexpr (std::is_same_v<T, net::RepairRequest>) {
                if (hosting_ && (body.parts & 1u) != 0) send_full_flags(peer);
            } else if constexpr (std::is_same_v<T, net::Voice>) {
                take_voice(peer, body);
            } else if constexpr (std::is_same_v<T, net::Chat>) {
                take_chat(peer, body);
            } else if constexpr (std::is_same_v<T, net::Inventory>) {
                take_inventory(peer, body);
            } else if constexpr (std::is_same_v<T, net::ModList>) {
                take_mod_list(peer, body);
            } else if constexpr (std::is_same_v<T, net::ModRequest>) {
                take_mod_request(peer, body);
            } else if constexpr (std::is_same_v<T, net::BlobBegin>) {
                if (body.kind == net::BlobKind::Snapshot) {
                    if (!hosting_ && peer == 0) take_snapshot_begin(body);
                } else {
                    take_blob_begin(peer, body);
                }
            } else if constexpr (std::is_same_v<T, net::BlobChunk>) {
                if (!hosting_ && peer == 0 && body.id == snapshot_.id && snapshot_.id != 0) {
                    take_snapshot_chunk(body);
                } else {
                    take_blob_chunk(peer, body);
                }
            }
        },
        m.body);
}

void Session::pump() {
    if (net_ && pending_ == Pending::None) network_frame(now_ms());
}

void Session::title_frame() {
    if (title_notice_.empty() || gs::game_state() != gs::GameState::MainMenu) return;
    // Said on the title, where the player now is: a toast under the reset's fade would pass unseen.
    const std::string line = sh::i18n::ui_text(title_notice_.c_str());
    SH_LOG_INFO(GAME, "[COOP] %s", line.c_str());
    sh::debug::show_toast(line.c_str(), sh::debug::ToastKind::Error);
    title_notice_.clear();
}

// ---- a session kept over a break (coop_reconnect.h) ----------------------------------------------------------------

namespace {

std::int64_t wall_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::optional<net::Digest> digest_of(const std::string& hex) {
    net::Digest d{};
    if (hex.size() != d.size() * 2) return std::nullopt;
    for (std::size_t i = 0; i < d.size(); ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + i * 2, "%2x", &v) != 1) return std::nullopt;
        d[i] = static_cast<std::uint8_t>(v);
    }
    return d;
}

// The seat file's player, kept for the exit: the config may be gone by then.
std::string s_seat_player;

}  // namespace

void Session::host_wait_frame(std::uint64_t now) {
    if (hosting_ || !net_ || (phase_ != Phase::Lobby && phase_ != Phase::Playing)) {
        host_lost_ms_ = 0;
        return;
    }
    const sh::coop::Rules& r = rules();
    const std::uint64_t silent = net_->silent_ms(0);
    const HostSilence s = host_silence(silent, r.host_silent_ms, r.host_wait_ms);
    if (!s.lost) {
        if (host_lost_ms_ != 0) {
            SH_LOG_INFO(GAME, "[COOP] the host is heard again after about %llu ms of silence",
                        static_cast<unsigned long long>(now - host_lost_ms_ + r.host_silent_ms));
            host_lost_ms_ = 0;
            if (phase_ == Phase::Playing) notice("ui.coop.host_back");
        }
        return;
    }
    if (host_lost_ms_ == 0) {
        host_lost_ms_ = now;
        host_seconds_left_ = s.seconds_left;
        SH_LOG_INFO(GAME, "[COOP] nothing from the host for %llu ms: this game plays on and waits %d s at most",
                    static_cast<unsigned long long>(silent), s.seconds_left);
    }
    if (s.seconds_left != host_seconds_left_) {
        host_seconds_left_ = s.seconds_left;
        SH_LOG_DEBUG(GAME, "[COOP] waiting for the host: %d s left", s.seconds_left);
    }
    if (s.over) {
        SH_LOG_INFO(GAME, "[COOP] the host stayed silent for %llu ms: the session is over",
                    static_cast<unsigned long long>(silent));
        fail("ui.coop.error.host_lost", "");
    }
}

void Session::keep_seat(std::uint64_t now) {
    constexpr std::uint64_t kSeatEveryMs = 5000;
    if (hosting_ || !net_ || (phase_ != Phase::Lobby && phase_ != Phase::Playing) || host_lost_ms_ != 0) return;
    if (seat_written_ms_ != 0 && now - seat_written_ms_ < kSeatEveryMs) return;
    seat_written_ms_ = now;
    Seat seat;
    seat.player_id = player_id();
    seat.lobby = lobby_id_;
    seat.code = code_;
    seat.character = character_;
    seat.ready = ready_;
    if (password_key_) seat.password_key = net::room::hex(*password_key_);
    if (master_) {
        seat.seat = master_->seat();
        seat.password_verifier = master_->join_verifier();
    } else {
        // A join by address with a password is not kept: the password itself is never written down.
        if (code_.empty() && password_key_) return;
        seat.lobby = "direct";
        seat.address = address_;
    }
    seat.until_s = wall_s() + rules().rejoin_ms / 1000;
    if (!write_seat(sh::mods::multiplayer_dir(), seat)) {
        SH_LOG_WARN(GAME, "[COOP] the seat file could not be written in %s",
                    sh::mods::multiplayer_dir().string().c_str());
        return;
    }
    if (s_seat_player.empty()) {
        // A clean exit (the game closed, Quit) is a leave too; only a game that stops without one keeps its place.
        std::atexit(+[] {
            if (!s_seat_player.empty()) clear_seat(sh::mods::multiplayer_dir(), s_seat_player);
        });
    }
    s_seat_player = seat.player_id;
}

void Session::drop_seat() {
    if (seat_written_ms_ == 0) return;
    seat_written_ms_ = 0;
    if (s_seat_player.empty()) return;
    clear_seat(sh::mods::multiplayer_dir(), s_seat_player);
    SH_LOG_INFO(GAME, "[COOP] the seat file is deleted: this game left its room");
    s_seat_player.clear();
}

void Session::seat_frame() {
    // The title shows a moment first: a script's settings of this start (its player id) come before the look.
    constexpr std::uint64_t kTitleMs = 1500;
    static std::uint64_t title_since = 0;
    if (seat_checked_) return;
    if (gs::game_state() != gs::GameState::MainMenu) {
        title_since = 0;
        return;
    }
    const std::uint64_t now = now_ms();
    if (title_since == 0) title_since = now;
    if (now - title_since < kTitleMs) return;
    seat_checked_ = true;
    // A start for the host's mods joins again by itself (rejoin_frame); a session already open needs nothing.
    if (sh::mods::running_session() || active()) return;
    const std::string id = sh::config::settings().coopPlayerId;
    if (id.empty()) return;
    std::string why;
    const std::optional<Seat> seat = take_seat(sh::mods::multiplayer_dir(), id, wall_s(), &why);
    if (!seat) {
        if (!why.empty()) SH_LOG_INFO(GAME, "[COOP] the seat file of an earlier start is %s: no join", why.c_str());
        return;
    }
    SH_LOG_INFO(GAME, "[COOP] this game stopped in a room without leaving it: joining %s again (seat %s)",
                seat->lobby == "direct" ? seat->address.c_str() : seat->lobby.c_str(),
                seat->seat.empty() ? "none" : "kept");
    const Result<void> r = join_seat(*seat);
    if (!r) {
        notice("ui.coop.error.connect", r.error());
        return;
    }
    rejoin_ = Rejoin{seat->character, seat->ready, now, false};
}

Result<void> Session::join_seat(const Seat& seat) {
    if (seat.lobby == "direct") {
        return seat.code.empty() ? join_address(seat.address, std::string()) : join(seat.address + " " + seat.code);
    }
    if (active()) return Result<void>::fail("a session is open: leave it first");
    if (!net::transport_available()) return Result<void>::fail("this build has no multiplayer network");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("a game is joined from the title");
    const std::string url = master_url();
    if (url.empty()) return Result<void>::fail("ui.coop.error.no_master");
    reload_rules();
    stop_browsing();
    master_ = MasterClient::create(url, game_version());
    if (!master_) return Result<void>::fail("ui.coop.browser.unreachable");
    code_ = seat.code;
    password_key_.reset();
    if (const std::optional<net::Digest> key = digest_of(seat.password_key)) password_key_ = *key;
    join_password_.clear();
    master_->set_seat(seat.seat);
    master_->join_public(seat.lobby, seat.password_verifier);
    join_requested_ = true;
    pending_ = Pending::Join;
    pending_since_ms_ = now_ms();
    phase_ = Phase::Connecting;
    hosting_ = false;
    error_.clear();
    attach_link();
    return Result<void>::ok();
}

void Session::frame() {
    const std::uint64_t now = now_ms();
    if (browser_) browser_->update();
    if (master_) master_->update();
    // The browser's ping column needs the relays measured once their list has come.
    if (!pinger_ && browser_ && !browser_->relays().empty()) measure_relays();
    // A browser no menu shows (the player went back to the title) lets the master and the LAN go after a while.
    if ((browser_ || scanner_) && !active() && !Pc_DebugMenu_IsOpen() && !PcSaveGame_PickMode()) {
        if (browser_unseen_ms_ == 0) browser_unseen_ms_ = now;
        if (now - browser_unseen_ms_ > kBrowserIdleMs) stop_browsing();
    } else {
        browser_unseen_ms_ = 0;
    }
    if (pending_ != Pending::None) {
        pending_frame(now);
        return;
    }
    if (!net_) return;
    network_frame(now);
    if (!net_) return;
    host_wait_frame(now);
    if (!net_) return;
    keep_seat(now);
    // The game over of a game everyone lost has played out (this game is at the title): the room's lobby again.
    if (phase_ == Phase::Playing && all_down_ &&
        static_cast<int>(gs::game_state()) <= static_cast<int>(gs::GameState::MainMenu)) {
        back_to_lobby();
    }
    lobby_menu_frame(now);
    if (hosting_ && listed_) report_host_ping();
    // The pings each player shows beside the others' names come with the lobby.
    if (net_ && hosting_ && !partners_.empty() && now - lobby_sent_ms_ > kLobbyPingsMs) broadcast_lobby(false);
    if (net_ && (!mod_serves_.empty() || fetch_)) mods_frame();
    if (net_ && phase_ == Phase::Playing) world_frame(now);
    if (net_ && phase_ == Phase::Playing) comms_frame(now);
    // The waiting lobby talks: its voice runs from the first moment (the game's attaches the rest).
    if (net_ && (phase_ == Phase::Hosting || phase_ == Phase::Lobby)) {
        voice_attach();
        voice_frame(now);
    }
}

// The browser's ping of a public room is the joiner's round trip to its relay and the host's own: the host tells
// the master its part once measured, again when it changes noticeably.
void Session::report_host_ping() {
    if (!master_ || !master_->lobby_id() || master_->relays().empty()) return;
    if (!host_pinged_) {
        host_pinged_ = true;
        measure_relays();
        return;
    }
    if (pinger_ && pinger_->running()) return;
    int ms = -1;
    for (const sh::coop::RelayRow& r : relays()) {
        if (r.ping_ms < 0) continue;
        if (r.id == room_relay_ || (room_relay_ == "auto" && (ms < 0 || r.ping_ms < ms))) ms = r.ping_ms;
    }
    if (ms < 0 || (sent_host_ping_ >= 0 && std::abs(ms - sent_host_ping_) < 10)) return;
    sent_host_ping_ = ms;
    master_->set_ping(ms);
}

void Session::network_frame(std::uint64_t now) {
    net_->update(now, static_cast<std::uint32_t>(gs::tick_count()));
    for (net::NetEvent& e : net_->take_events()) {
        switch (e.kind) {
            case net::NetEvent::Kind::Joined: {
                const auto* welcome = std::get_if<net::Welcome>(&e.message.body);
                if (!hosting_ && welcome != nullptr && welcome->mods_only) {
                    // A start that already runs a host's mods and still differs would only restart again.
                    if (sh::mods::running_session()) {
                        fail("ui.coop.error.mods", "the host's mods still differ after the restart");
                        return;
                    }
                    on_mods_only();
                    break;
                }
                on_event_joined(e.peer);
                break;
            }
            case net::NetEvent::Kind::Guest: on_mod_guest(e.peer); break;
            case net::NetEvent::Kind::Link:
                SH_LOG_INFO(GAME, "[COOP] player %d %s", e.peer, e.text.c_str());
                break;
            case net::NetEvent::Kind::Left:
                if (replaced_.erase(e.peer) == 0) on_event_left(e.peer, e.text, e.leave);
                break;
            case net::NetEvent::Kind::Message: on_message(e.peer, e.message); break;
            case net::NetEvent::Kind::Refused:
                if (!hosting_) {
                    if (e.reason == net::RefuseReason::PasswordRequired && !address_.empty()) {
                        const bool known = address_salts_.count(address_) != 0;
                        address_salts_[address_] = e.text;
                        // A password typed before the host named its salt: the same join again, now with the key.
                        if (!known && !join_password_.empty()) {
                            const std::string again = address_;
                            close_all("", "");
                            phase_ = Phase::Off;
                            retry_address_ = again;
                            return;
                        }
                        fail(refuse_key(e.reason), "");
                        return;
                    }
                    // Joined by address with a password: a wrong key can only be the password.
                    if (e.reason == net::RefuseReason::BadKey && code_.empty() && !join_password_.empty()) {
                        fail("ui.coop.error.wrong_password", "");
                        return;
                    }
                    fail(refuse_key(e.reason), e.text);
                    return;
                }
                if (const auto it = partners_.find(e.peer); it != partners_.end()) partners_.erase(it);
                break;
            case net::NetEvent::Kind::Failed:
                if (!hosting_) {
                    fail("ui.coop.error.connect", e.text);
                    return;
                }
                partners_.erase(e.peer);
                break;
        }
        if (!net_) return;
    }
}

// The master's answers a host or a joiner waits for before its own connections open.
void Session::pending_frame(std::uint64_t now) {
    constexpr std::uint64_t kMasterTimeoutMs = 15000;
    const bool late = now - pending_since_ms_ > kMasterTimeoutMs;
    if (pending_ == Pending::HostLobby) {
        if (master_->lobby_id()) {
            pending_ = Pending::None;
            std::unique_ptr<net::RouteSource> source =
                combine_routes(std::move(pending_source_), master_->host_routes());
            const Result<void> r = open_host(std::move(source), *master_->lobby_id(), listed_);
            if (!r) fail("ui.coop.error.connect", r.error());
            return;
        }
        if (late || !master_->error().empty()) {
            // Without the master the game is still open on the host's own port (direct and LAN joins).
            const std::string why = master_->error().empty() ? "no answer" : master_->error();
            SH_LOG_WARN(GAME, "[COOP] master server: %s; hosting on the port only", why.c_str());
            notice("ui.coop.error.master", why);
            pending_ = Pending::None;
            master_.reset();
            if (!pending_source_) {
                fail("ui.coop.error.master", why);
                return;
            }
            become_direct();
            const Result<void> r = open_host(std::move(pending_source_), "direct", false);
            if (!r) fail("ui.coop.error.connect", r.error());
        }
        return;
    }
    if (pending_ == Pending::Join) {
        if (master_->found_lobby() && !master_->joined() && !join_requested_) {
            master_->join_public(*master_->found_lobby());  // a private lobby found by its code: join it
            join_requested_ = true;
        }
        if (master_->joined()) {
            pending_ = Pending::None;
            join_requested_ = false;
            const std::optional<std::string> canonical = master_->public_code()
                                                             ? net::room::normalize_public_code(*master_->public_code())
                                                             : net::room::normalize_code(code_);
            if (!canonical) {
                fail("ui.coop.error.code", "the master gave no code");
                return;
            }
            const Result<void> r = open_join(master_->route_to_host(), *canonical, *master_->found_lobby());
            if (!r) {
                fail("ui.coop.error.connect", r.error());
                return;
            }
            // Through the master every pair of joiners links directly for their own states (the mesh).
            net_->mesh_route = [this](const std::string& id) {
                return master_ ? master_->route_to(id) : std::shared_ptr<net::SignalRoute>();
            };
            return;
        }
        if (!master_->error().empty()) {
            fail_master(*master_);
        } else if (late) {
            fail("ui.coop.error.master", "no answer");
        }
    }
}

void Session::fail_master(const MasterClient& m) {
    const MasterRefusal r = master_refusal(m.error_code(), m.error(), m.error_left(), m.error_retry_s());
    fail(r.key, r.detail);
}

void Session::become_direct() {
    if (code_.size() != static_cast<std::size_t>(net::room::kCodeSymbols)) {
        code_ = net::room::normalize_code(net::room::new_code()).value_or(std::string());
    }
    password_.clear();
    password_salt_.clear();
    password_key_.reset();
    listed_ = false;
}

net::Digest Session::session_key(const std::string& lobby_id) const {
    return password_key_ ? net::room::room_key(code_, *password_key_, lobby_id) : net::room::room_key(code_, lobby_id);
}

std::map<int, std::string> Session::shown_names() const {
    std::vector<int> order{0};
    std::vector<std::string> names{name_};
    for (const auto& [i, p] : partners_) {
        order.push_back(i);
        names.push_back(p.name);
    }
    const std::vector<std::string> shown = sh::coop::numbered_names(names, net::kNameMax);
    std::map<int, std::string> out;
    for (std::size_t k = 0; k < order.size(); ++k) out[order[k]] = shown[k];
    return out;
}

std::string Session::setting(const std::string& key) const {
    const sh::config::Settings& c = sh::config::settings();
    if (key == "nickname") return c.coopPlayerName;
    if (key == "master_url") return c.coopMasterUrl;
    if (key == "default_master_url") return default_master_url();
    if (key == "relay_only") return c.coopRelayOnly != 0 ? "1" : "0";
    if (key == "port") return std::to_string(c.coopPort);
    if (key == "version") return game_version();
    if (key == "room_name") return c.coopRoomName;
    return {};
}

Result<void> Session::set_setting(const std::string& key, const std::string& value) {
    sh::config::Settings& c = sh::config::settings();
    if (key == "nickname") {
        const std::string name = clean_name(value, kNicknameChars);
        std::snprintf(c.coopPlayerName, sizeof c.coopPlayerName, "%s", name.c_str());
        sh::config::save_value("coop_player_name", name.c_str());
        rename_self();
        return Result<void>::ok();
    }
    if (key == "master_url") {
        std::string url = value;
        while (!url.empty() && url.front() == ' ') url.erase(url.begin());
        while (!url.empty() && url.back() == ' ') url.pop_back();
        if (SDL_strcasecmp(url.c_str(), "off") == 0) url = "off";
        if (!url.empty() && url != "off" && url.find("://") == std::string::npos) url = "https://" + url;
        const bool scheme = url.empty() || url == "off" || url.starts_with("http://") || url.starts_with("https://") ||
                            url.starts_with("ws://") || url.starts_with("wss://");
        if (!scheme || url.size() >= sizeof c.coopMasterUrl || url.find(' ') != std::string::npos) {
            return Result<void>::fail("ui.coop.error.bad_url");
        }
        std::snprintf(c.coopMasterUrl, sizeof c.coopMasterUrl, "%s", url.c_str());
        sh::config::save_value("coop_master_url", url.c_str());
        browser_.reset();
        return Result<void>::ok();
    }
    if (key == "relay_only") {
        c.coopRelayOnly = value == "1" ? 1 : 0;
        sh::config::save_value("coop_relay_only", c.coopRelayOnly != 0 ? "1" : "0");
        return Result<void>::ok();
    }
    if (key == "port") {
        char* end = nullptr;
        const long port = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str() || *end != '\0' || port < 1024 || port > 65535) {
            return Result<void>::fail("ui.coop.error.bad_port");
        }
        c.coopPort = static_cast<int>(port);
        sh::config::save_value("coop_port", std::to_string(port).c_str());
        return Result<void>::ok();
    }
    return Result<void>::fail("no multiplayer setting " + key);
}

// A player's ping is his round trip to the host, the same number on every machine: the host measures it on his link,
// a joiner his own on his, and the others' come with the host's lobby (a mesh link's round trip is another one). The
// host has none; -1 is unknown.
int Session::ping_of(int index) const {
    if (!net_ || index == 0) return -1;
    if (hosting_ || index == local_index_) {
        const int link = hosting_ ? index : 0;
        for (const net::PeerInfo& info : net_->peers()) {
            if (info.index == link && !info.mesh) return info.ping_ms;
        }
        return -1;
    }
    const auto it = partners_.find(index);
    return it != partners_.end() ? it->second.lobby_ping_ms : -1;
}

void Session::rename_self() {
    if (!active() || !net_ || phase_ == Phase::Connecting || phase_ == Phase::Mods) return;
    const std::string name = player_name(character_);
    if (name == name_) return;
    name_ = name;
    SH_LOG_INFO(GAME, "[COOP] this player is now called '%s'", name.c_str());
    if (hosting_) {
        broadcast_lobby();
    } else {
        net_->send(0, net::Rename{name}, 0);
    }
}

std::string Session::nickname() const { return player_name(character_.empty() ? rules().host_character : character_); }

std::string Session::chosen_relay() const {
    if (relay_ != "auto") return relay_;
    int best = -1;
    std::string id = "auto";
    for (const sh::coop::RelayRow& r : relays()) {
        if (r.ping_ms >= 0 && (best < 0 || r.ping_ms < best)) {
            best = r.ping_ms;
            id = r.id;
        }
    }
    return id;
}

// ---- finding games ------------------------------------------------------------------------------------------------

void Session::search() {
    browse_source_ = "all";
    if (!scanner_) {
        scanner_ = std::make_unique<net::LanScanner>();
        if (!scanner_->start()) {
            SH_LOG_WARN(GAME, "[COOP] the LAN search port %d is taken; only the master's list is searched",
                        net::kLanPort);
            scanner_.reset();
        }
    }
    const std::string url = master_url();
    if (!url.empty() && !active()) {
        if (!browser_) browser_ = MasterClient::create(url, game_version());
        if (browser_) browser_->request_list();
    }
}

void Session::browse(const std::string& source, const std::string& query) {
    browse_source_ = source == "lan" ? "lan" : "internet";
    browse_query_ = query;
    if (active()) return;
    if (browse_source_ == "lan") {
        if (!scanner_) {
            scanner_ = std::make_unique<net::LanScanner>();
            if (!scanner_->start()) {
                SH_LOG_WARN(GAME, "[COOP] the LAN search port %d is taken", net::kLanPort);
                scanner_.reset();
            }
        }
        return;
    }
    browser_error_.clear();
    const std::string url = master_url();
    if (url.empty()) {
        browser_.reset();
        return;
    }
    if (browser_ && browser_->closed()) browser_.reset();
    if (!browser_) {
        browser_ = MasterClient::create(url, game_version());
        browse_since_ms_ = now_ms();
        if (!browser_) {
            browser_error_ = "cannot open a connection";
            return;
        }
    }
    browser_->clear_error();
    browser_->request_list(query);
    browser_->request_relays();
}

sh::coop::BrowserState Session::browser() const {
    constexpr std::uint64_t kAnswerMs = 10000;
    sh::coop::BrowserState b;
    b.source = browse_source_ == "lan" ? "lan" : "internet";
    if (b.source == "lan") {
        b.state = scanner_ ? "ready" : "failed";
        b.lan_ok = scanner_ != nullptr;
        if (!scanner_) b.error = "port " + std::to_string(net::kLanPort);
        return b;
    }
    if (master_url().empty()) {
        b.state = "no_master";
        return b;
    }
    if (!browser_) {
        b.state = browser_error_.empty() ? "off" : "failed";
        b.error = browser_error_;
        return b;
    }
    if (browser_->closed() || browser_->error_code() == "disconnected") {
        b.state = "failed";
        b.error = browser_->error().empty() ? std::string("no connection") : browser_->error();
        // A refusal of the master with a text of its own (its per-address limits) is shown as that text.
        const std::string& code = browser_->error_code();
        if (code == "too_many_connections" || code == "rate_limited") {
            const MasterRefusal r =
                master_refusal(code, browser_->error(), browser_->error_left(), browser_->error_retry_s());
            b.error = r.key + "|" + r.detail;
        }
        return b;
    }
    if (browser_->welcomed() && browser_->list_arrived()) {
        b.state = "ready";
        return b;
    }
    if (now_ms() - browse_since_ms_ > kAnswerMs) {
        b.state = "failed";
        b.error = "no answer";
        return b;
    }
    b.state = "connecting";
    return b;
}

void Session::stop_browsing() {
    browser_.reset();
    scanner_.reset();
}

std::vector<sh::coop::RelayRow> Session::relays() const {
    std::vector<sh::coop::RelayRow> out;
    if (master_) out = master_->relays();
    if (out.empty() && browser_) out = browser_->relays();
    if (pinger_) {
        const bool running = pinger_->running();
        for (const net::StunPinger::Result& r : pinger_->results()) {
            for (sh::coop::RelayRow& row : out) {
                if (row.id != r.id) continue;
                row.ping_ms = r.ms;
                row.measuring = running && !r.done;
            }
        }
    }
    return out;
}

void Session::measure_relays() {
    std::vector<net::StunPinger::Target> targets;
    pinged_.clear();
    std::vector<sh::coop::RelayRow> rows;
    if (master_) rows = master_->relays();
    if (rows.empty() && browser_) rows = browser_->relays();
    for (const sh::coop::RelayRow& r : rows) {
        if (r.stun.empty()) continue;
        targets.push_back({r.id, r.stun});
        pinged_.push_back(r.id);
    }
    if (targets.empty()) return;
    if (!pinger_) pinger_ = std::make_unique<net::StunPinger>();
    if (pinger_->running()) return;
    pinger_->start(targets);
    SH_LOG_INFO(GAME, "[COOP] measuring the round trip to %zu relays", targets.size());
}

std::vector<sh::coop::FoundGame> Session::games() const {
    std::vector<sh::coop::FoundGame> out;
    const bool lan = browse_source_ == "lan" || browse_source_ == "all";
    const bool internet = browse_source_ == "internet" || browse_source_ == "all";
    if (scanner_ && lan) {
        for (const net::LanGame& g : scanner_->games()) {
            sh::coop::FoundGame f;
            f.where = "lan";
            f.name = g.name;
            f.target = g.address + ":" + std::to_string(g.port);
            f.lobby = g.lobby;
            f.players = g.players;
            f.max_players = g.max_players;
            f.full = g.players >= g.max_players;
            f.version = g.version;
            f.locked = g.locked;
            f.started = g.started;
            f.ping_ms = g.ping_ms;
            out.push_back(std::move(f));
        }
    }
    if (browser_ && internet) {
        const std::vector<sh::coop::RelayRow> pings = relays();
        int best = -1;
        for (const sh::coop::RelayRow& r : pings) {
            if (r.ping_ms >= 0 && (best < 0 || r.ping_ms < best)) best = r.ping_ms;
        }
        const std::vector<net::ModInfo> own = active_mods();
        for (sh::coop::FoundGame g : browser_->listed()) {
            int relay_ms = -1;
            for (const sh::coop::RelayRow& r : pings) {
                if (r.id == g.relay) relay_ms = r.ping_ms;
            }
            // A room that asked for no particular relay goes through the one nearest to whoever joins.
            if (g.relay == "auto" || g.relay.empty() || relay_ms < 0) relay_ms = best;
            if (relay_ms >= 0) g.ping_ms = relay_ms + std::max(0, g.host_ping_ms);
            for (sh::coop::FoundGame::Mod& m : g.mods) {
                for (const net::ModInfo& o : own) m.have = m.have || (o.id == m.id && net::room::hex(o.hash) == m.hash);
            }
            out.push_back(std::move(g));
        }
    }
    if (!browse_query_.empty()) {
        const auto folded = [](std::string s) {
            for (char& c : s) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return s;
        };
        const std::string q = folded(browse_query_);
        std::erase_if(out, [&](const sh::coop::FoundGame& g) { return folded(g.name).find(q) == std::string::npos; });
    }
    return out;
}

Result<void> Session::pick_save() {
    if (active()) return Result<void>::fail("a session is open");
    if (gs::game_state() != gs::GameState::MainMenu) return Result<void>::fail("the saves are picked from the title");
    if (Pc_DebugMenu_IsOpen() != 0) Pc_DebugMenu_Close();
    pick_pending_ = true;
    pick_since_ms_ = now_ms();
    PcSaveGame_OpenPick();
    SH_LOG_INFO(GAME, "[COOP] the load screen opens to pick the room's save");
    return Result<void>::ok();
}

void Session::pick_frame() {
    if (!pick_pending_) return;
    const int picked = PcSaveGame_TakePicked();
    if (picked < 0) return;
    if (picked > 0) {
        picked_save_ = std::to_string(picked);
        SH_LOG_INFO(GAME, "[COOP] the room begins from save %d", picked);
    }
    // The title may take a few frames before it lets a menu open over it.
    if (Pc_DebugMenu_OpenById("multiplayer") == 0) {
        PcSaveGame_Picked(picked);  // asked again next frame
        if (now_ms() - pick_since_ms_ < 60000) return;
    } else {
        Pc_DebugMenu_Enter("multiplayer.create");
    }
    pick_pending_ = false;
}

std::vector<Session::Character> Session::characters() const {
    std::vector<Character> out;
    for (const sh::coop::Playable& p : rules().characters) {
        Character c;
        c.id = p.id;
        c.label = p.label;
        c.taken = p.unique && (character_ == p.id ? false : free_character(p.id, local_index_) != p.id);
        out.push_back(std::move(c));
    }
    return out;
}

// ---- status -------------------------------------------------------------------------------------------------------

sh::coop::Status Session::status() const {
    sh::coop::Status s;
    switch (phase_) {
        case Phase::Off: s.state = "off"; break;
        case Phase::Hosting: s.state = "hosting"; break;
        case Phase::Connecting: s.state = "connecting"; break;
        case Phase::Lobby: s.state = "lobby"; break;
        case Phase::Mods: s.state = "mods"; break;
        case Phase::Playing: s.state = "playing"; break;
        case Phase::Failed: s.state = "failed"; break;
    }
    s.host = hosting_;
    // A code that is not 8 symbols came from an older host; with a password the code alone does not let anyone in.
    const bool invitation =
        code_.size() == static_cast<std::size_t>(net::room::kCodeSymbols) && !password_key_.has_value();
    s.code = code_.empty() || !invitation ? std::string() : net::room::group_code(code_);
    s.room_name = room_name_;
    s.locked = password_key_.has_value();
    s.save = hosting_ ? host_save_ : std::string();
    s.lost = lost_;
    s.checkpoint = hosting_ ? checkpoint_ : std::string();
    s.address = address_;
    s.error = error_;
    s.difficulty = difficulty_;
    s.story = story_;
    s.max_players = max_players_;
    s.public_lobby = listed_;
    s.allow_cheats = allow_cheats_;
    s.relay = relay_;
    s.master = !master_url().empty();
    s.closed = lobby_closed_;
    for (const Ban& b : bans_) s.banned.push_back(b.name);
    s.skip_mode = skip_mode_ == net::SkipMode::Anyone ? "anyone" : "host";
    s.friendly_fire = friendly_fire_;
    s.friendly_fire_percent = friendly_fire_percent_;
    s.monster_health_percent = monster_health_percent_;
    s.friendly_fire_steps = rules().friendly_fire_steps;
    s.monster_health_steps = rules().monster_health_steps;
    s.revive_health_percent = revive_health_percent_;
    s.revive_health_steps = rules().revive_health_steps;
    s.friendly_fire_default = rules().friendly_fire_percent;
    s.monster_health_default = rules().monster_health_percent;
    s.revive_health_default = rules().revive_health_percent;
    mods_status(s);
    if (net_) {
        s.bytes_sent = net_->bytes_sent();
        s.bytes_received = net_->bytes_received();
        for (const net::PeerInfo& info : net_->peers()) {
            if (!hosting_ && info.index == 0) {
                s.ping_ms = info.ping_ms;
                s.path = info.path;
            }
            if (hosting_ && s.path.empty()) s.path = info.path;
        }
    }
    sh::coop::PlayerRow self;
    self.index = local_index_;
    self.name = name_of(local_index_);
    self.character = character_;
    self.ready = ready_ || hosting_;
    self.local = true;
    self.alive = !dead_;
    self.ping_ms = ping_of(local_index_);
    self.map = phase_ == Phase::Playing ? local_map() : std::string();
    s.players.push_back(self);
    std::vector<net::PeerInfo> peers = net_ ? net_->peers() : std::vector<net::PeerInfo>{};
    for (const auto& [i, p] : partners_) {
        sh::coop::PlayerRow row;
        row.index = i;
        row.name = name_of(i);
        row.character = p.character;
        row.ready = p.ready || i == 0;
        row.alive = p.alive;
        row.map = p.map;
        row.ping_ms = ping_of(i);
        for (const net::PeerInfo& info : peers) {
            if (info.index == i) row.path = info.path;
        }
        if (!hosting_ && i != 0 && row.path.empty()) row.path = "via host";
        s.players.push_back(std::move(row));
    }
    std::sort(s.players.begin(), s.players.end(),
              [](const sh::coop::PlayerRow& a, const sh::coop::PlayerRow& b) { return a.index < b.index; });
    return s;
}

std::string Session::describe() const {
    const sh::coop::Status s = status();
    std::string out = "coop: " + s.state + (s.host ? " (host)" : "");
    if (!s.code.empty()) out += ", code " + s.code;
    if (!s.address.empty()) out += ", address " + s.address;
    if (!s.path.empty()) out += ", " + s.path;
    if (!s.error.empty()) out += ", last error " + s.error;
    if (!s.mods_stage.empty()) {
        out += ", host's mods: " + s.mods_stage + " " + std::to_string(s.mods_received) + "/" +
               std::to_string(s.mods_bytes) + " B";
        for (const sh::coop::ModRow& m : s.host_mods) {
            out += "\n  mod " + m.id + " " + m.version + (m.have ? " (here)" : "");
        }
    }
    if (s.session_mods) out += ", running a session's mods";
    if (!s.room_name.empty()) out += ", room '" + s.room_name + "'";
    for (const std::string& b : s.banned) out += ", banned " + b;
    char line[224];
    std::snprintf(line, sizeof(line),
                  ", difficulty %d, friendly fire %s %d%%, monster health %d%%, revive health %d%%, sent %llu B, "
                  "received %llu B",
                  s.difficulty, s.friendly_fire ? "on" : "off", s.friendly_fire_percent, s.monster_health_percent,
                  s.revive_health_percent,
                  static_cast<unsigned long long>(s.bytes_sent), static_cast<unsigned long long>(s.bytes_received));
    out += line;
    if (checks_ > 0) {
        std::snprintf(line, sizeof(line), ", checksums %d (%d matched, %d repairs)", checks_, checks_matched_,
                      repairs_);
        out += line;
    }
    if (net_ && hosting_ && net_->relayed() + net_->relays_spared() > 0) {
        std::snprintf(line, sizeof(line), ", relayed %llu states and voice (%llu spared by mesh links)",
                      static_cast<unsigned long long>(net_->relayed()),
                      static_cast<unsigned long long>(net_->relays_spared()));
        out += line;
    }
    if (views_sent_ + views_taken_ > 0) {
        std::snprintf(line, sizeof(line), ", views sent %llu (%llu cuts, %llu B), taken %llu",
                      static_cast<unsigned long long>(views_sent_), static_cast<unsigned long long>(view_cuts_sent_),
                      static_cast<unsigned long long>(view_bytes_sent_),
                      static_cast<unsigned long long>(views_taken_));
        out += line;
    }
    for (const sh::coop::PlayerRow& p : s.players) {
        const std::string ping = p.index == 0    ? std::string("host")
                                 : p.ping_ms < 0 ? std::string("ping -")
                                                 : "ping " + std::to_string(p.ping_ms) + " ms";
        std::snprintf(line, sizeof(line), "\n  %d %s%s as %s%s%s, %s%s%s%s%s", p.index, p.name.c_str(),
                      p.local ? " (you)" : "", p.character.c_str(), p.ready ? ", ready" : "", p.alive ? "" : ", down",
                      ping.c_str(), p.map.empty() ? "" : ", on ", p.map.c_str(), p.path.empty() ? "" : ", ",
                      p.path.c_str());
        out += line;
    }
    if (phase_ == Phase::Playing) out += debug_describe() + comms_describe();
    return out;
}

void Session::notice(const char* key, const std::string& value) {
    // A text with "{name}" or "{error}" takes the value there, an error keeps its detail for the log, others get it
    // after them.
    std::string line = sh::i18n::ui_text(key);
    const bool error = key != nullptr && std::strncmp(key, "ui.coop.error.", 14) == 0;
    if (const std::size_t at = line.find("{name}"); at != std::string::npos) {
        line.replace(at, 6, value);
    } else if (const std::size_t at_error = line.find("{error}"); at_error != std::string::npos) {
        line.replace(at_error, 7, value);
    } else if (!value.empty() && !error) {
        line += " " + value;
    }
    SH_LOG_INFO(GAME, "%s%s%s%s", line.c_str(), error && !value.empty() ? " (" : "", error ? value.c_str() : "",
                error && !value.empty() ? ")" : "");
    const bool joined = key != nullptr && std::strcmp(key, "ui.coop.joined") == 0;
    // Out of play the browser and the lobby show an error in their own red line: a toast would say it twice.
    if (!error || playing()) {
        sh::debug::show_toast(line.c_str(), error    ? sh::debug::ToastKind::Error
                                            : joined ? sh::debug::ToastKind::Success
                                                     : sh::debug::ToastKind::Info);
    }
    notice_text_ = line;
    notice_ms_ = now_ms();
}

bool Session::cheats_blocked() {
    const Session& s = session();
    return (s.active() || s.playing()) && !s.allow_cheats_;
}

// ---- the console --------------------------------------------------------------------------------------------------

void register_commands(sh::console::Registry& registry) {
    registry.gate = [](const sh::console::CommandSpec& spec, sh::console::Output& out) {
        if (!Session::cheats_blocked() || !sh::coop::cheat_group(spec.group)) return true;
        out.error(std::string(spec.name) + ": " + sh::i18n::ui_text("ui.coop.cheats_off"));
        return false;
    };
    add(registry, "coop_host", "coop", "host a multiplayer game from the title (its code and address are shown)",
        {arg("listed", ArgType::Bool, true, "1: listed among the master server's public games"),
         arg("code", ArgType::String, true, "this room code instead of a new random one (scripted tests)")},
        [](Context& ctx, const Args& args) -> Result<void> {
            if (args.has(1)) {
                const std::optional<std::string> code = net::room::normalize_code(args.str(1));
                if (!code) return Result<void>::fail("coop_host: not a room code");
                session().set_next_code(*code);
            }
            const Result<void> r = session().host(args.boolean(0, false));
            if (!r) {
                ctx.out.error("coop_host: " + r.error());
                return r;
            }
            ctx.out.info(session().describe());
            return done();
        });
    add(registry, "coop_join", "coop",
        "join a multiplayer game: coop_join <address[:port] | lan:<n> | public:<n>> <code>, or the code alone "
        "through the master server",
        {arg("target", ArgType::Rest, false, "where and the room code")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().join(args.joined(0));
            if (!r) {
                ctx.out.error("coop_join: " + r.error());
                return r;
            }
            return done();
        });
    add(registry, "coop_download", "coop",
        "download the host's mods it offered on joining into multiplayer/, then restart with them and join again", {},
        [](Context& ctx, const Args&) -> Result<void> {
            const Result<void> r = session().download_mods();
            if (!r) ctx.out.error("coop_download: " + r.error());
            return r;
        });
    add(registry, "coop_leave", "coop",
        "leave the multiplayer session (from a game: back to the title, as the menu's Leave)", {},
        [](Context&, const Args&) {
            const bool playing = session().playing();
            session().leave();
            if (playing) gs::request_warm_reset();
            return done();
        });
    add(registry, "coop_status", "coop", "the multiplayer session: players, pings, the path, traffic", {},
        [](Context& ctx, const Args&) {
            ctx.out.info(session().describe());
            return done();
        });
    add(registry, "coop_ready", "coop", "say ready (1) or not (0) in the lobby",
        {arg("ready", ArgType::Bool, true, "default 1")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_ready(args.boolean(0, true));
            if (!r) ctx.out.error("coop_ready: " + r.error());
            return r;
        });
    add(registry, "coop_character", "coop", "pick a character of coop.json in the lobby",
        {arg("id", ArgType::String, false, "Harry, Cybil, ...")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().pick_character(args.str(0));
            if (!r) ctx.out.error("coop_character: " + r.error());
            return r;
        });
    add(registry, "coop_difficulty", "coop", "the host's choice of difficulty in the lobby",
        {arg("difficulty", ArgType::Enum, false, "easy, normal or hard", {"easy", "normal", "hard"})},
        [](Context& ctx, const Args& args) -> Result<void> {
            const std::string d = args.str(0);
            const Result<void> r = session().set_difficulty(d == "easy" ? -1 : d == "hard" ? 1 : 0);
            if (!r) ctx.out.error("coop_difficulty: " + r.error());
            return r;
        });
    add(registry, "coop_story", "coop", "the host's choice of story in the lobby (empty: the game's own)",
        {arg("story", ArgType::String, true, "a mod's story id")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_story(args.str(0));
            if (!r) ctx.out.error("coop_story: " + r.error());
            return r;
        });
    add(registry, "coop_cheats", "coop", "the host allows (1) or forbids (0) cheats and debug tools in the session",
        {arg("allowed", ArgType::Bool, false, "default 0")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_cheats(args.boolean(0, false));
            if (!r) ctx.out.error("coop_cheats: " + r.error());
            return r;
        });
    add(registry, "coop_skip", "coop", "who skips a scene for everyone: only the host (host) or any player (anyone)",
        {arg("mode", ArgType::String, false, "host or anyone")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_skip_mode(args.str(0));
            if (!r) ctx.out.error("coop_skip: " + r.error());
            return r;
        });
    add(registry, "coop_friendly_fire", "coop",
        "the host lets (1) or does not let (0) players' attacks hurt players, and with what share of their power",
        {arg("on", ArgType::Bool, false, "default 0"),
         arg("percent", ArgType::Int, true, "a step of coop.json friendly_fire_steps")},
        [](Context& ctx, const Args& args) -> Result<void> {
            Result<void> r = session().set_friendly_fire(args.boolean(0, false));
            if (r && args.has(1)) r = session().set_friendly_fire_percent(static_cast<int>(args.integer(1)));
            if (!r) ctx.out.error("coop_friendly_fire: " + r.error());
            return r;
        });
    add(registry, "coop_monster_health", "coop", "the host sets the monsters' health in percent, in the lobby",
        {arg("percent", ArgType::Int, false, "a step of coop.json monster_health_steps")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_monster_health(static_cast<int>(args.integer(0)));
            if (!r) ctx.out.error("coop_monster_health: " + r.error());
            return r;
        });
    add(registry, "coop_revive_health", "coop", "the host sets the health a revived player gets, in the lobby",
        {arg("percent", ArgType::Int, false, "a step of coop.json revive.health_steps")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_revive_health(static_cast<int>(args.integer(0)));
            if (!r) ctx.out.error("coop_revive_health: " + r.error());
            return r;
        });
    add(registry, "coop_start", "coop", "the host starts the game when every player is ready",
        {arg("map", ArgType::String, true, "test: another first map (needs coop_cheats 1)")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().start_on(args.str(0));
            if (!r) ctx.out.error("coop_start: " + r.error());
            return r;
        });
    add(registry, "coop_start_save", "coop",
        "the host starts the game from one of his saves when every player is ready; alone, list them",
        {arg("slot", ArgType::String, true, "a save's number, or q1 for the quick save")},
        [](Context& ctx, const Args& args) -> Result<void> {
            if (args.str(0).empty()) {
                for (const Session::SaveRow& row : session().saves()) {
                    char line[200];
                    std::snprintf(line, sizeof(line), "%s: %s, %d min, difficulty %d%s%s", row.slot.c_str(),
                                  sh::i18n::ui_text(row.location.c_str()), row.minutes, row.difficulty,
                                  row.story.empty() ? "" : ", story ", row.story.c_str());
                    ctx.out.info(line);
                }
                return Result<void>::ok();
            }
            const Result<void> r = session().start_save(args.str(0));
            if (!r) ctx.out.error("coop_start_save: " + r.error());
            return r;
        });
    add(registry, "coop_continue", "coop",
        "after a game everyone lost, the host starts again from the session's last save point (none: a new game)", {},
        [](Context& ctx, const Args&) -> Result<void> {
            const Result<void> r = session().continue_game();
            if (!r) ctx.out.error("coop_continue: " + r.error());
            return r;
        });
    add(registry, "coop_search", "coop", "look for games on the local network and the master's list", {},
        [](Context& ctx, const Args&) {
            session().search();
            int n = 0;
            for (const sh::coop::FoundGame& g : session().games()) {
                char line[200];
                std::snprintf(line, sizeof(line), "%s:%d %s %s (%d/%d) %s", g.where.c_str(), n++, g.name.c_str(),
                              g.target.c_str(), g.players, g.max_players, g.version.c_str());
                ctx.out.info(line);
            }
            if (n == 0) ctx.out.info("coop_search: nothing yet (LAN games announce themselves every second)");
            return done();
        });
    add(registry, "coop_room", "coop",
        "host a room as Create does: coop_room <public 0|1> <max players> <password or -> [name...]",
        {arg("listed", ArgType::Bool, false, "1: public (in the master's list), 0: private (invitation code)"),
         arg("max", ArgType::Int, false, "2 to 16 players"),
         arg("password", ArgType::String, false, "a public room's password, - for none"),
         arg("name", ArgType::Rest, true, "the room's name")},
        [](Context& ctx, const Args& args) -> Result<void> {
            sh::coop::HostOptions o;
            o.listed = args.boolean(0, true);
            o.max_players = static_cast<int>(args.integer(1, 4));
            o.password = args.str(2) == "-" ? std::string() : args.str(2);
            o.name = args.joined(3);
            const Result<void> r = session().host_room(o);
            if (!r) {
                ctx.out.error("coop_room: " + r.error());
                return r;
            }
            ctx.out.info(session().describe());
            return done();
        });
    add(registry, "coop_browse", "coop", "the room browser: coop_browse <internet|lan> [search], then list its rooms",
        {arg("source", ArgType::Enum, false, "internet or lan", {"internet", "lan"}),
         arg("query", ArgType::Rest, true, "a part of the room's name")},
        [](Context& ctx, const Args& args) {
            session().browse(args.str(0), args.joined(1));
            const sh::coop::BrowserState b = session().browser();
            ctx.out.info("coop_browse: " + b.source + " " + b.state + (b.error.empty() ? "" : " (" + b.error + ")"));
            for (const sh::coop::FoundGame& g : session().games()) {
                char line[256];
                std::snprintf(line, sizeof(line), "%s %s \"%s\" %d/%d %s%s ping %d", g.where.c_str(), g.target.c_str(),
                              g.name.c_str(), g.players, g.max_players, g.started ? "in game" : "waiting",
                              g.locked ? " locked" : "", g.ping_ms);
                ctx.out.info(line);
            }
            return done();
        });
    add(registry, "coop_join_room", "coop", "join a room of the browser by its lobby id, LAN address or #row",
        {arg("target", ArgType::String, false, "the room's target (coop_browse lists it), or #1 for its first row"),
         arg("secret", ArgType::String, true, "its password, or a LAN room's invitation code")},
        [](Context& ctx, const Args& args) -> Result<void> {
            std::string target = args.str(0);
            if (target.size() > 1 && target[0] == '#') {
                const std::vector<sh::coop::FoundGame> rows = session().games();
                const int n = std::atoi(target.c_str() + 1);
                if (n < 1 || n > static_cast<int>(rows.size()))
                    return Result<void>::fail("coop_join_room: no such row");
                target = rows[static_cast<std::size_t>(n - 1)].target;
            }
            const Result<void> r = session().join_room(target, args.str(1));
            if (!r) ctx.out.error("coop_join_room: " + r.error());
            return r;
        });
    add(registry, "coop_join_address", "coop",
        "join a host by its address, without an invitation code (Connect by address)",
        {arg("address", ArgType::String, false, "ip:port or host:port"),
         arg("password", ArgType::String, true, "the room's password, when it has one")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().join_address(args.str(0), args.str(1));
            if (!r) ctx.out.error("coop_join_address: " + r.error());
            return r;
        });
    add(registry, "coop_join_code", "coop", "join a private room by its invitation code (through the master server)",
        {arg("code", ArgType::String, false, "ABCD-EFGH")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().join_code(args.str(0));
            if (!r) ctx.out.error("coop_join_code: " + r.error());
            return r;
        });
    add(registry, "coop_relays", "coop", "the master's relays and their measured pings (measure: 1 measures again)",
        {arg("measure", ArgType::Bool, true, "default 0")}, [](Context& ctx, const Args& args) {
            if (args.boolean(0, false)) session().measure_relays();
            for (const sh::coop::RelayRow& r : session().relays()) {
                char line[256];
                std::snprintf(line, sizeof(line), "%s \"%s\" %s stun %s load %d ping %d%s", r.id.c_str(),
                              r.name.c_str(), r.region.c_str(), r.stun.c_str(), r.load, r.ping_ms,
                              r.measuring ? " (measuring)" : "");
                ctx.out.info(line);
            }
            return done();
        });
    add(registry, "coop_give_window", "coop", "open the inventory's Give window for an item (the inventory is open)",
        {arg("item", ArgType::String, false, "item name")}, [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().open_give_window(args.str(0));
            if (!r) ctx.out.error("coop_give_window: " + r.error());
            return r;
        });
    add(registry, "coop_kick", "coop", "the host sends a player away (he may join again)",
        {arg("player", ArgType::Int, false, "player index (coop_status)")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().kick(static_cast<int>(args.integer(0, -1)), false);
            if (!r) ctx.out.error("coop_kick: " + r.error());
            return r;
        });
    add(registry, "coop_ban", "coop", "the host sends a player away and keeps him out while the room lasts",
        {arg("player", ArgType::Int, false, "player index (coop_status)")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().kick(static_cast<int>(args.integer(0, -1)), true);
            if (!r) ctx.out.error("coop_ban: " + r.error());
            return r;
        });
    add(registry, "coop_unban", "coop", "the host lets a banned player join again",
        {arg("name", ArgType::Rest, false, "his name as coop_status lists the bans")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().unban(args.joined(0));
            if (!r) ctx.out.error("coop_unban: " + r.error());
            return r;
        });
    add(registry, "coop_rename", "coop", "the host gives the room a new name",
        {arg("name", ArgType::Rest, false, "at most 32 characters")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().rename_room(args.joined(0));
            if (!r) ctx.out.error("coop_rename: " + r.error());
            return r;
        });
    add(registry, "coop_nickname", "coop", "this player's nickname, as Settings sets it (in a lobby everyone sees it)",
        {arg("name", ArgType::Rest, true, "at most 20 characters; none: the character's name")},
        [](Context& ctx, const Args& args) -> Result<void> {
            const Result<void> r = session().set_setting("nickname", args.joined(0));
            if (!r) ctx.out.error("coop_nickname: " + r.error());
            return r;
        });
    register_comms_commands(registry);
    register_debug_commands(registry);
    register_portrait_commands(registry);
}

}  // namespace sh::features::coop
