// SPDX-License-Identifier: GPL-3.0-or-later
//
// What scripts and menus may ask of a multiplayer session (sh.coop.*, docs/coop/api.md). features/coop implements
// it and registers itself at start; until then api() is null and sh.coop answers "off".
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "formats/common/status.h"

namespace sh::coop {

struct PlayerRow {
    int index = 0;  // 0 the host
    std::string name;
    std::string character;
    bool ready = false;
    bool local = false;
    bool alive = true;
    int ping_ms = -1;  // his round trip to the host (the same on every machine); -1 the host himself or unknown
    std::string map;
    // How this game reaches him: "direct", "relay <address>", or "via host" (a joiner's partner without a mesh link).
    std::string path;
};

// One of the host's mods offered to a joiner whose mods differ (Status::state "mods").
struct ModRow {
    std::string id;
    std::string version;
    std::uint64_t bytes = 0;
    bool have = false;           // already in multiplayer/ with the right hash: nothing to download
    std::uint64_t received = 0;  // of `bytes`, downloaded so far (all of them once it is done)
};

struct Status {
    // "off", "hosting" (the lobby of a host), "connecting", "lobby" (a joiner in the lobby), "mods" (a joiner offered
    // the host's mods), "playing", "failed"
    std::string state = "off";
    bool host = false;
    std::string code;     // the room code (the host and a joiner who used one)
    std::string address;  // where others join a host directly ("192.168.1.5:37017")
    std::string path;     // "direct", "relay <address>", "" before the link
    std::string error;    // why the last session ended or failed: a text key and a detail
    int ping_ms = 0;
    int difficulty = 0;  // -1 easy, 0 normal, 1 hard
    std::string story;   // "" the game's own
    int max_players = 0;
    bool public_lobby = false;
    bool allow_cheats = false;  // console cheats and debug tools in the session (the host's choice, off by default)
    std::string relay;          // the relay asked for: "" none, "auto" or a relay id of the master's list
    std::string room_name;      // the room's name on the master (Create)
    bool locked = false;        // the room has a password
    std::string save;           // the host's save the room begins from ("" a new game)
    bool lost = false;          // the room came back to its lobby from a game everyone lost
    std::string checkpoint;     // (host) the session's last save point a lost game continues from ("" none)
    bool master = false;        // a master server is configured (codes alone, public games, relays)
    std::uint64_t bytes_sent = 0, bytes_received = 0;
    std::vector<PlayerRow> players;
    // State "mods": the host's mods in load order, and the download: "offer" (waiting for the player's answer),
    // "download", "restart" (the game restarts with them), "manual" (the player starts the game again).
    std::vector<ModRow> host_mods;
    std::string mods_stage;
    std::uint64_t mods_bytes = 0, mods_received = 0;
    // This start runs the host's mods of a session from multiplayer/; the player's own come back with a restart.
    bool session_mods = false;
    // The host's room: closed to new players, and the players it banned (by their names as they were shown).
    bool closed = false;
    std::vector<std::string> banned;
    // The host's choices for the game: who skips a scene every player watches ("host": only the host, for everyone;
    // "anyone": any player, for everyone) and friendly fire (a stray shot or swing hurts a partner).
    std::string skip_mode = "host";
    bool friendly_fire = false;
    // The room's percents (coop.json): of an attack's power a partner loses with friendly fire on, of the monsters'
    // and bosses' own health; and the steps the host picks them among.
    int friendly_fire_percent = 10;
    int monster_health_percent = 100;
    int revive_health_percent = 50;  // of the most a player has, the health a revived player gets up with
    std::vector<int> friendly_fire_steps, monster_health_steps, revive_health_steps;
    // What a new room starts with (coop.json), so the lobby can mark it among the steps.
    int friendly_fire_default = 10, monster_health_default = 100, revive_health_default = 50;
};

// The inventory's Give window (docs/coop/rules.md): the item, how many may go, and the partners near enough.
struct GiveOffer {
    struct Player {
        int index = 0;
        std::string name, character;
    };
    std::string item;   // the item's data name ("" while no Give window is asked for)
    std::string label;  // the text key of its name
    int max = 0;        // how many may go at once (a weapon's ammunition or a drink: the stack; else 1)
    std::vector<Player> players;
};

// A game to join: on the local network or listed by the master server (docs/coop/protocol.md section 5.1).
struct FoundGame {
    struct Player {
        std::string name, character;
    };
    struct Mod {
        std::string id, version, hash;
        bool have = false;  // this game runs it, or has it in multiplayer/ with the same hash
    };
    std::string where;   // "lan", "public"
    std::string name;    // the room's name (on the LAN: the host's player name)
    std::string target;  // the master's lobby id, or the LAN host's address:port
    std::string lobby;   // the room on the master ("" for a LAN game the master does not know)
    int players = 0, max_players = 0;
    bool full = false;
    std::string version;
    bool started = false;
    bool locked = false;        // a password is asked
    std::string password_salt;  // a locked public room's
    std::string map;            // a data name, "" in the lobby
    std::string story;          // "" the game's own
    int difficulty = 0;         // -1 easy, 0 normal, 1 hard
    std::string relay, relay_name;
    // The round trip to the host as far as it is known (docs/coop/api.md): on the LAN measured to the host itself;
    // for a public room through its relay, this game's ping to the relay and the host's (host_ping_ms) added. -1
    // unknown.
    int ping_ms = -1;
    int host_ping_ms = -1;  // the host's round trip to the room's relay as it reported it; -1 unknown
    std::vector<Player> roster;
    std::vector<Mod> mods;
};

// A relay the master lists, with the round trip this game measured to it (STUN).
struct RelayRow {
    std::string id, name, region, stun;
    int load = 0;
    int ping_ms = -1;  // -1: not measured yet or no answer
    bool measuring = false;
};

// The room browser (the Multiplayer screen without a session).
struct BrowserState {
    std::string source = "internet";  // "internet" or "lan"
    // "off", "no_master" (no master URL), "connecting", "ready", "failed" (`error` says why)
    std::string state = "off";
    std::string error;
    bool lan_ok = true;  // the LAN search port could be opened
};

// What Create asks for (docs/coop/api.md).
struct HostOptions {
    std::string name;            // the room's name, at most 32 characters
    bool listed = true;          // public: in the master's list; private: joined by invitation code
    std::string password;        // a public room's, "" none
    int max_players = 4;         // 2..16
    std::string relay = "auto";  // "" none, "auto" the lowest ping, or a relay id
    std::string story;           // "" the game's own
    int difficulty = 0;
    std::string save;  // "" a new game, else the number of one of the host's saves
};

class Api {
public:
    virtual ~Api() = default;
    virtual Status status() const = 0;
    // A new session on this computer: a lobby the others join. `listed`: shown in the master server's public list.
    virtual Result<void> host(bool listed) = 0;
    // `target`: a room code, "address[:port]", "lan:<n>" or "public:<n>" from games().
    virtual Result<void> join(const std::string& target) = 0;
    virtual void leave() = 0;
    // State "mods": fetches the host's mods into multiplayer/, then restarts the game with them and joins again.
    virtual Result<void> download_mods() = 0;
    virtual Result<void> set_ready(bool ready) = 0;
    virtual Result<void> pick_character(const std::string& id) = 0;
    virtual Result<void> set_difficulty(int difficulty) = 0;  // the host's lobby only
    virtual Result<void> set_story(const std::string& story) = 0;
    virtual Result<void> start() = 0;
    // The host's saves a session may begin from, newest first: "q1" the quick save, else the save's number.
    struct SaveRow {
        std::string slot;
        std::string location;  // the text key of its save point (ui.save.location.*)
        int minutes = 0;       // play time
        int difficulty = 0;
        std::string story;  // "" the game's own
    };
    virtual std::vector<SaveRow> saves() const = 0;
    // Starts the session from one of saves(): the host loads it, the joiners get its world (docs/coop/rules.md).
    virtual Result<void> start_save(const std::string& slot) = 0;
    // After a game everyone lost: the host starts again from the session's last save point, or anew without one.
    virtual Result<void> continue_game() = 0;
    // Looks for games (LAN beacons, the master's list); the answers arrive over the next frames in games().
    virtual void search() = 0;
    virtual std::vector<FoundGame> games() const = 0;
    // The characters of coop.json: id and text key of the name, and whether another player has it.
    struct Character {
        std::string id, label;
        bool taken = false;
    };
    virtual std::vector<Character> characters() const = 0;
    // Hands `count` of `item` to the nearest partner within reach (Give in the inventory).
    virtual Result<void> give(const std::string& item, int count) = 0;
    // Whether the item can be handed over now (a partner is near and the item's role allows it).
    virtual bool can_give(const std::string& item) const = 0;
    // The host's lobby: console cheats and debug tools for everyone.
    virtual Result<void> set_cheats(bool allowed) = 0;
    // Before host() or join(): the relay to go through, "" none, "auto" the master's choice, or a region id.
    virtual void set_relay(const std::string& region) = 0;
    // The relay regions the master server knows (id and a readable name); asked for by search().
    struct Region {
        std::string id, name;
        bool online = true;
    };
    virtual std::vector<Region> relay_regions() const = 0;
    // The stories the host may pick (the mods' stories; "" is the game's own): id and the text key of its title.
    struct StoryRow {
        std::string id, title;
    };
    virtual std::vector<StoryRow> stories() const = 0;
    // The system clipboard, for codes and addresses (the menus have no text entry).
    virtual std::string clipboard() const = 0;
    virtual void copy(const std::string& text) = 0;

    // The room browser: opens the source ("internet" asks the master, "lan" listens for hosts on the local network)
    // or asks again; games() then holds what it found, filtered by `query` (a part of the name, any case).
    virtual void browse(const std::string& source, const std::string& query) = 0;
    virtual BrowserState browser() const = 0;
    virtual void stop_browsing() = 0;
    // The master's relays with their measured pings; measure_relays() measures them again.
    virtual std::vector<RelayRow> relays() const = 0;
    virtual void measure_relays() = 0;
    // A lobby with what Create chose.
    virtual Result<void> host_room(const HostOptions& options) = 0;
    // A room of games(): its `target`, and the password a locked one asks for.
    virtual Result<void> join_room(const std::string& target, const std::string& password) = 0;
    virtual Result<void> join_code(const std::string& code) = 0;
    // A host by "ip:port" / "host:port" (the port may be left out), directly, without an invitation code; `password`
    // only when the room has one (a join without it fails with ui.coop.error.password_required).
    virtual Result<void> join_address(const std::string& address, const std::string& password) = 0;
    // The Create screen's save: opens the game's own load screen to pick one (the title comes back after it);
    // picked_save() is the number picked ("" none yet), cleared by clear_picked_save().
    virtual Result<void> pick_save() = 0;
    virtual std::string picked_save() const = 0;
    virtual void clear_picked_save() = 0;
    // The name others see: the nickname, or the character's name without one.
    virtual std::string nickname() const = 0;
    // Multiplayer > Settings: "nickname", "master_url", "relay_only" ("0"/"1"), "port" ("room_name", the host's last,
    // is read only); set_setting cleans the value, keeps it in config.cfg and fails on a value it cannot take.
    virtual std::string setting(const std::string& key) const = 0;
    virtual Result<void> set_setting(const std::string& key, const std::string& value) = 0;

    // The session's pause menu (docs/coop/api.md section 4): each other player's voice here, kept by his name for
    // the next sessions, and whether he is heard now.
    struct VoiceRow {
        int index = 0;
        std::string name, character;
        int volume = 100;  // percent, 0..200
        bool muted = false;
        bool talking = false;
    };
    virtual std::vector<VoiceRow> voices() const = 0;
    virtual Result<void> set_voice(const std::string& name, int volume, bool muted) = 0;
    // The host's game during play: closed, it takes no new players and is off the lists.
    virtual bool lobby_closed() const = 0;
    virtual Result<void> set_lobby_closed(bool closed) = 0;
    // The host's Lobby Settings: a new name for the room (the master's list, the LAN and the players' lobby), and a
    // player sent away; `ban` keeps him out for the room's life (docs/coop/security.md), unban lets him back.
    virtual Result<void> rename_room(const std::string& name) = 0;
    virtual Result<void> kick(int index, bool ban) = 0;
    virtual Result<void> unban(const std::string& name) = 0;
    // Forgets why the last session ended or failed (Status::error): the browser shows it once, not forever.
    virtual void clear_error() = 0;
    // The Give window over the inventory: what it offers, the hand-over to one of its players, and its end.
    virtual GiveOffer give_offer() const = 0;
    virtual Result<void> give_to(int player, int count) = 0;
    virtual void close_give() = 0;

    // The game scripts' view of a shared game (docs/coop/api.md): whether one is played, this game's player index,
    // whether the running scene plays for every player, the host's skip of it, and how a script's own event (a
    // handler or a mod's event name) plays: "local" (only the one who starts it), "gather" (everyone) or "door".
    virtual bool playing() const = 0;
    virtual int local_player() const = 0;
    virtual bool scene_shared() const = 0;
    virtual Result<void> skip_scene() = 0;
    virtual Result<void> set_event_play(const std::string& name, const std::string& play) = 0;
    // The host's lobby (and Lobby Settings during the game): "host" or "anyone" skips scenes for everyone, and
    // friendly fire on or off (off by default).
    virtual Result<void> set_skip_mode(const std::string& mode) = 0;
    virtual Result<void> set_friendly_fire(bool on) = 0;
    // The host's room percents: a partner's share of an attack's power with friendly fire on (at any time), and the
    // monsters' health (in the lobby only: every monster of the game is set up with it). A percent between the steps
    // takes the nearest step.
    virtual Result<void> set_friendly_fire_percent(int percent) = 0;
    virtual Result<void> set_monster_health(int percent) = 0;
    // The health a revived player gets up with, in percent of the most a player has (in the lobby only).
    virtual Result<void> set_revive_health(int percent) = 0;
    // The story's gates (docs/coop/rules.md): whether every living player stands on this map within `radius` (Q12
    // metres) of this player; gather() also tells this player, now and then, that the others are awaited (`message`,
    // a text key; "" the rules' own).
    virtual bool all_players_near(std::int32_t radius) const = 0;
    virtual bool gather(std::int32_t radius, const std::string& message) = 0;
    // How many living partners on this map carry a gun with ammunition for it, as their inventories last came (a
    // boss that tires of a fight nobody can win with a handgun keeps fighting while one of them can).
    virtual int partners_long_gun_ammo() const = 0;

    // The text chat, in the waiting lobby too: a line to everyone, and the last lines of everyone, oldest first.
    struct ChatRow {
        int player = 0;
        std::string name, character, text;
    };
    virtual Result<void> say(const std::string& text) = 0;
    virtual std::vector<ChatRow> chat_lines() const = 0;
    // Multiplayer > Settings' microphone test (also in a game): reading it keeps the microphone open for a moment,
    // in or out of a session. `level_db` is its loudness now (dB of full scale), `open` whether voice activation
    // would send now (the threshold and the release delay), `state` "ok", "off" (no voice chat), "waiting" (the
    // permission is asked) or "failed".
    struct MicLevel {
        std::string state;
        float level_db = -96.0f;
        int threshold_db = 0;
        bool open = false;
    };
    virtual MicLevel mic_level() = 0;
};

void set_api(Api* api);
Api* api();

}  // namespace sh::coop
