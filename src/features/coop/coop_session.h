// SPDX-License-Identifier: GPL-3.0-or-later
//
// The multiplayer session of this game (docs/coop/architecture.md): the lobby, the start, and while playing the
// partners' bodies, the shared flags, items, doors and scenes, the monsters, death and revival. It answers sh.coop
// (engine/coop/coop_api.h) and the console's coop_* commands.
//
// Nothing of it runs in a single-player game: install() only registers the API and the commands; the network, the
// hooks of the game (engine/coop/coop_link.h, the hook bus) and every per-frame step exist from host() or join() to
// leave().
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "engine/console/registry.h"
#include "engine/coop/coop_api.h"
#include "engine/coop/coop_link.h"
#include "engine/coop/coop_pace.h"
#include "engine/coop/coop_rules.h"
#include "engine/coop/remote_body.h"
#include "engine/coop/shared_view.h"
#include "engine/entities/character_record.h"
#include "engine/game_state/progress_record.h"
#include "engine/hooks/hook_bus.h"
#include "engine/mods/session_mods.h"
#include "features/coop/coop_map_vars.h"
#include "features/coop/coop_reconnect.h"
#include "net/discovery/lan_discovery.h"
#include "net/discovery/stun_ping.h"
#include "net/protocol/messages.h"
#include "render/overlay/overlay.h"

namespace sh::net {
class NetSession;
class RouteSource;
class SignalRoute;
struct IceSettings;
}  // namespace sh::net

namespace sh::features::coop {

class MasterClient;

// Registers sh.coop and the console commands. Nothing else.
void install();
void register_commands(sh::console::Registry& registry);
// Every frame (main_frame.json hook "coop"): returns at once without a session.
void frame();
// After the game's update (hook "coop_screens"): the session's screens drawn in the game's own menu look, into the
// frame the update drew (its pause menu). Nothing without a session.
void draw_screens();

struct Partner {
    int index = 0;
    std::string name;
    std::string character;
    std::string platform;
    bool ready = false;
    bool alive = true;
    std::uint16_t flags = 0;
    std::int32_t health = 0;
    std::string map;
    sh::coop::RemoteBody body;
    std::uint64_t last_state_ms = 0;
    bool drops_sent = false;  // (host) what fallen players left was told to him since his game started
    std::vector<sh::net::KitEntry> items;  // his inventory as he last sent it (the host's save keeps it)
    std::string held;                      // the item in his hands as he last sent it ("" none)
    int paper_map = -1;                    // the paper map page he is on, -1 none
    std::string player_id;                 // (host) his game's id in sessions: a player who comes back is known by it
    std::uint64_t struck_ms = 0;           // when this player's attack last hurt him (friendly fire)
    std::string weapon_bank;               // the sound bank of his weapon, as his last Effects named it
    // Placed inside each other (a new game's start, a revive, an arrival on the map): until the two step apart they
    // pass through each other and are drawn as ghosts. Checked until overlap_check_ms.
    bool overlapping = false;
    std::uint64_t overlap_check_ms = 0;
    int lobby_ping_ms = -1;  // (joiner) his ping to the host, as the host's lobby said; -1 unknown
    // Where his name marker goes, taken when his body was drawn, with the camera that drew it: the point over his
    // head in view space (geometry units), the projection then, his feet (Q12 x, z) and when.
    struct Marker {
        std::uint64_t at_ms = 0;
        double view[3] = {0.0, 0.0, 0.0};
        float h = 0.f, ofs_x = 0.f, ofs_y = 0.f;
        std::int32_t x = 0, z = 0;
    } marker;
};

// One monster as the peers agree on it: its slot and type on the map, and who simulates it.
struct SharedEnemy {
    std::string chara;
    int owner = 0;
    std::uint64_t owner_since_ms = 0;  // (host) when it last changed hands
    // (host) The player who hurt it last and when: it goes for him in preference to a nearer one for a while.
    int hurt_by = -1;
    std::uint64_t hurt_ms = 0;
    sh::net::EnemyState state;  // the owner's newest report
    bool health_rose = false;   // the owner's health rose since his report before: the copy takes it as it is
    bool lived = false;         // a report gave it health: one with none since is dead, not one not yet set up
    std::uint64_t at_ms = 0;
    std::uint64_t since_ms = 0;       // when this game first had it
    std::uint64_t sensed_ms = 0;      // (owner) its AI last saw or heard this game's player
    std::uint64_t hunt_until_ms = 0;  // (owner) taken over from a hunt: it finds this game's player until then
    std::uint64_t apart_ms = 0;       // (copy) since when its behaviour state differs from the owner's report
    std::uint64_t changed_ms = 0;     // (copy) when the owner's reports last changed its behaviour state
    std::uint64_t died_here_ms = 0;   // (copy) since when it is dead here while the owner's still lives
};

struct DebugCommands;

class Session final : public sh::coop::Api {
public:
    Session();
    ~Session() override;

    // sh::coop::Api
    sh::coop::Status status() const override;
    Result<void> host(bool listed) override;
    Result<void> join(const std::string& target) override;
    void leave() override;
    Result<void> download_mods() override;
    Result<void> set_ready(bool ready) override;
    Result<void> pick_character(const std::string& id) override;
    Result<void> set_difficulty(int difficulty) override;
    Result<void> set_story(const std::string& story) override;
    Result<void> start() override;
    std::vector<SaveRow> saves() const override;
    Result<void> start_save(const std::string& slot) override;
    Result<void> continue_game() override;
    void search() override;
    std::vector<sh::coop::FoundGame> games() const override;
    std::vector<Character> characters() const override;
    Result<void> give(const std::string& item, int count) override;
    bool can_give(const std::string& item) const override;
    sh::coop::GiveOffer give_offer() const override;
    Result<void> give_to(int player, int count) override;
    void close_give() override;
    bool giving() const { return !give_item_.empty(); }
    Result<void> rename_room(const std::string& name) override;
    Result<void> kick(int index, bool ban) override;
    Result<void> unban(const std::string& name) override;
    void clear_error() override { error_.clear(); }

    Result<void> set_cheats(bool allowed) override;
    void set_relay(const std::string& region) override;
    std::vector<Region> relay_regions() const override;
    std::vector<StoryRow> stories() const override;
    std::string clipboard() const override;
    void copy(const std::string& text) override;
    void browse(const std::string& source, const std::string& query) override;
    sh::coop::BrowserState browser() const override;
    void stop_browsing() override;
    std::vector<sh::coop::RelayRow> relays() const override;
    void measure_relays() override;
    Result<void> host_room(const sh::coop::HostOptions& options) override;
    Result<void> join_room(const std::string& target, const std::string& password) override;
    Result<void> join_code(const std::string& code) override;
    Result<void> join_address(const std::string& address, const std::string& password) override;
    Result<void> pick_save() override;
    std::string picked_save() const override { return picked_save_; }
    void clear_picked_save() override { picked_save_.clear(); }
    std::string nickname() const override;
    std::string setting(const std::string& key) const override;
    Result<void> set_setting(const std::string& key, const std::string& value) override;
    // The title came back from the load screen that picked a save for Create: the Multiplayer screen opens again.
    void pick_frame();
    Result<void> start_on(const std::string& map);
    void set_next_code(const std::string& canonical) { next_code_ = canonical; }
    bool active() const { return phase_ != Phase::Off && phase_ != Phase::Failed; }
    bool playing() const override { return phase_ == Phase::Playing; }
    int local_player() const override { return local_index_; }
    bool scene_shared() const override;
    Result<void> skip_scene() override;
    Result<void> set_event_play(const std::string& name, const std::string& play) override;
    Result<void> set_skip_mode(const std::string& mode) override;
    Result<void> set_friendly_fire(bool on) override;
    Result<void> set_friendly_fire_percent(int percent) override;
    Result<void> set_monster_health(int percent) override;
    Result<void> set_revive_health(int percent) override;
    bool all_players_near(std::int32_t radius) const override;
    int partners_long_gun_ammo() const override;
    mutable int long_gun_partners_ = -1;  // the count last logged
    bool gather(std::int32_t radius, const std::string& message) override;
    // Something to do each frame: a session, a master answer awaited, a search running.
    bool busy() const { return active() || browser_ != nullptr || scanner_ != nullptr || pending_ != Pending::None; }
    void frame();
    // A start with a session's mods (engine/mods/session_mods.h) joins its host again once the title shows.
    void rejoin_frame();
    // A session has ended: the player's own pace and, after the host's mods switched to without a restart, his own
    // mods again.
    void own_mods_frame();
    // Connect by address with a password: the join again once the host named its salt.
    void retry_frame();
    // A session that ended under a game in progress: its notice once the title shows.
    void title_frame();
    // A joiner's game that stopped without leaving and started again within coop.json's rejoin_s: once the title
    // shows, it joins its room again from the seat file (coop_reconnect.h).
    void seat_frame();
    // (Joiner) The seat file deleted: he left the room (or the game ended cleanly).
    void drop_seat();
    void pump();  // the network alone, from a loop that holds the main loop
    std::string describe() const;

    // Voice, chat and the session's pause menu (coop_voice.cpp, coop_chat.cpp, coop_pause.cpp): attached while the
    // game is played, like the world.
    void attach_comms();
    void detach_comms();
    void comms_frame(std::uint64_t now_ms);
    void comms_overlay();
    std::string comms_describe() const;
    void take_voice(int peer, const sh::net::Voice& v);
    void take_chat(int peer, const sh::net::Chat& c);
    void send_voice(const sh::net::Voice& v);
    Result<void> say(const std::string& text) override;
    std::vector<ChatRow> chat_lines() const override;
    MicLevel mic_level() override;
    bool lobby_closed() const override { return lobby_closed_; }
    Result<void> set_lobby_closed(bool closed) override;
    std::vector<VoiceRow> voices() const override;
    Result<void> set_voice(const std::string& name, int volume, bool muted) override;
    bool hosting() const { return hosting_; }
    int local_index() const { return local_index_; }
    // This game's own player or a partner, by player index ("" when there is none).
    std::string name_of(int index) const;
    std::string character_of(int index) const;
    std::vector<int> partner_indices() const;

    // The game's hooks (coop_link.h): static entries that reach the session.
    static bool gate_event(int event, int sys_state, int param);
    static void draw_partners();
    static bool player_died();
    static bool cheats_blocked();
    static void draw_overlay();
    static std::vector<sh::coop::MapMarker> map_markers();
    static bool player_hidden();
    static void final_view_hook();
    static bool watched_aim_hook(int* style, bool* aiming, bool* gun);
    static bool view_given_hook();
    static void inventory_view_hook(bool open);
    static bool inventory_view_only_hook();
    static float player_see_through();
    // Watch for this player and each partner standing inside each other from now on for a while (overlapping).
    void watch_overlap(std::uint64_t now_ms, int only = -1);
    static int give_max_hook(int item, int count);
    static void give_hook(int item);
    static bool give_open_hook();
    // coop_give_window: the inventory's Give row for `item`, the ring turned to it (scripted checks).
    Result<void> open_give_window(const std::string& item);
    static std::vector<sh::coop::SavedPartner> save_partners_hook();
    static void load_partners_hook(const std::vector<sh::coop::SavedPartner>& partners);
    static std::vector<sh::coop::SavedDrop> save_drops_hook();
    static void load_drops_hook(const std::vector<sh::coop::SavedDrop>& drops);
    static void new_game_flags_hook();
    static bool scene_skip_hook(bool pressed);
    static void player_sound_hook(int sound, int volume, int pitch, int flags, bool step);
    static void door_opened_hook(const char* sound);
    static void player_flash_hook(int attack, int yaw, int pitch);
    static void player_bullet_mark_hook(const std::int32_t* point, const std::int32_t* direction,
                                        const std::int32_t* origin);
    static void player_strike_hook(const std::int32_t* from, const std::int32_t* offset, std::int32_t damage,
                                   int attack);
    static void player_struck_hook(int attack, const std::int32_t* point);
    static void player_hit_hook(int slot, int attack, const std::int32_t* point, std::int32_t damage,
                                const std::int32_t* push);
    static int partner_blow_hook();
    static bool monster_copy_hook(int slot);
    static std::int32_t monster_health_hook(int slot, std::int32_t health);
    static bool monster_senses_hook(int slot, bool sensed);
    static bool monster_target_hook(int slot, sh::coop::StandIn* out);
    // The partner a copy of the monster in `slot` goes for, as he is drawn here; false: none (it is this game's own,
    // or he is not on this map).
    bool stand_in_of(int slot, sh::coop::StandIn* out) const;
    // A copy's behaviour state that stays apart from its owner's report takes the owner's (copy_follow_s).
    void follow_owner(int slot, SharedEnemy& e, std::uint64_t now);
    // Every frame: each copy's behaviour against its owner's (follow_owner), not only when the reports go out.
    void follow_frame(std::uint64_t now);
    // A monster this game runs is in another state or clip than its last report said.
    bool behaviour_news() const;
    // The monster passes to this game from an owner whose report says it hunted: it goes on hunting here.
    void take_over(SharedEnemy& e, const sh::net::EnemyState& last, std::uint64_t now);
    static float pickup_ghost_hook(const char* flag);
    static int pickup_clearance_hook(int flag);
    static bool scene_text_skipped_hook();
    static int scene_text_advance_hook(bool pressed);
    static int scene_text_follow_hook();
    static void scene_page_turned_hook();
    // (A player who is out) the pages the watched partner's text turned in this scene, as his view stream tells; -1
    // when his text is not followed (not in this scene, nothing heard of it lately).
    int followed_pages() const;
    void take_scene_page(int peer, const sh::net::SceneSkip& m);
    bool event_started(const std::string& map, int event) const;
    static void clear_shot_lock();
    std::vector<sh::net::KitEntry> own_items() const;
    void inventory_frame(std::uint64_t now);
    void take_inventory(int peer, const sh::net::Inventory& m);
    void restore_items(const std::vector<sh::net::KitEntry>& items);
    void send_restore(int peer);
    using Dropped = std::map<std::string, sh::coop::SavedPartner, std::less<>>;
    Dropped::iterator dropped_of(const Partner& p);

private:
    // The console's coop_* debug commands (coop_debug.cpp, docs/coop/api.md section 5).
    friend struct DebugCommands;
    enum class Phase { Off, Hosting, Connecting, Lobby, Mods, Playing, Failed };

    Result<void> open_host(std::unique_ptr<sh::net::RouteSource> source, const std::string& lobby_id, bool listed);
    Result<void> open_join(std::shared_ptr<sh::net::SignalRoute> route, const std::string& code,
                           const std::string& lobby_id);
    void fail(const std::string& key, const std::string& detail);
    void pending_frame(std::uint64_t now);
    void network_frame(std::uint64_t now);
    void close_all(const std::string& why_key, const std::string& detail);
    void clear_game();
    void back_to_lobby();
    void lobby_menu_frame(std::uint64_t now);
    void game_lost();
    sh::net::IceSettings ice() const;
    // The relay a host or joiner goes through: a relay id, "auto" resolved to the lowest measured ping (or the master's
    // choice while nothing is measured), "" none.
    std::string chosen_relay() const;
    // The room key of the session's code, lobby and password.
    sh::net::Digest session_key(const std::string& lobby_id) const;
    // The names every player is shown by: duplicates numbered (Harry 1, Harry 2), in the order of the players.
    std::map<int, std::string> shown_names() const;
    void update_master_room();
    // The nickname was changed in the settings: the lobby and the partners' screens show the new one at once.
    void rename_self();
    void report_host_ping();
    // The host's lobby without a master: an 8-symbol code anyone typing it can use, no password.
    void become_direct();
    // A master's refusal while joining as a text key and detail.
    void fail_master(const MasterClient& m);
    // (Joiner) The host's silence: after host_silent_ms the world holds and the screen counts down to host_wait_ms,
    // when the session ends; a word from the host before that and play goes on.
    void host_wait_frame(std::uint64_t now);
    // (Joiner) The seat file kept up to date while he is in a room.
    void keep_seat(std::uint64_t now);
    Result<void> join_seat(const Seat& seat);

    void on_event_joined(int peer);
    void on_event_left(int peer, const std::string& why, sh::net::LeaveReason leave = sh::net::LeaveReason::Quit);
    void on_message(int peer, const sh::net::Message& m);
    // `changed`: who is in it or what they chose changed (the LAN announcement and the master hear of it too), not
    // only the pings.
    void broadcast_lobby(bool changed = true);
    // A player's ping as this game knows it (ms; -1 none): the host its own link to him, a joiner his link to the host
    // or a mesh link, else the ping the host's lobby gave.
    int ping_of(int index) const;
    std::string free_character(const std::string& wanted, int for_index) const;
    // `save_file`: the save the game loads instead of the new game (a session begun from a save).
    void begin_game(const std::string& save_file = {});
    // A joiner's start from the host's save: the snapshot as it arrives, then his own save made of it.
    void take_snapshot_begin(const sh::net::BlobBegin& b);
    void take_snapshot_chunk(const sh::net::BlobChunk& c);
    std::string joiner_save_file(std::uint32_t blob);

    // Mods from the host (coop_mods.cpp): the host serves its guests' requests, a guest fetches and verifies them.
    struct ModServe;
    struct ModFetch;
    bool admit_mod_guest(const sh::net::Hello& hello);
    void on_mods_only();
    void on_mod_guest(int peer);
    bool forget_mod_guest(int peer, const std::string& why);
    void mods_frame();
    bool mods_apply_live(const sh::mods::SessionMods& next) const;
    void apply_mods_live();
    void take_mod_request(int peer, const sh::net::ModRequest& r);
    void take_mod_list(int peer, const sh::net::ModList& m);
    void take_blob_begin(int peer, const sh::net::BlobBegin& b);
    void take_blob_chunk(int peer, const sh::net::BlobChunk& c);
    void request_next_mod();
    void complete_mod();
    void finish_mods();
    void fail_mods(const std::string& detail);
    void mods_status(sh::coop::Status& s) const;
    void reset_mods();

    // World (coop_world.cpp).
    void attach_world();
    void detach_world();
    void world_frame(std::uint64_t now_ms);
    void world_under_screen();
    void send_player_state();
    sh::net::PlayerState own_state() const;
    std::vector<int> watchable() const;
    void follow_to_map(std::uint64_t now_ms);
    void spectate_frame(std::uint64_t now_ms);
    void stop_watching();
    void check_all_down();
    // The watched player's view (docs/coop/architecture.md section 4): whom this player watches told to the host, the
    // host's count of who watches whom, this player's view sent while someone watches him, a watched one's taken.
    void tell_spectating();
    void set_spectating(int player, int target);
    void send_watchers();
    void view_frame(std::uint64_t now_ms);
    void take_camera(int peer, const sh::net::CameraView& v, bool cut, std::uint64_t now_ms);
    void restore_view_inventory();
    void view_inventory_frame();
    void late_start(int peer);
    std::vector<sh::net::KitEntry> late_kit() const;
    static int own_count(int item);
    static bool load_gun(int item, int rounds);
    static void hand_from_slots();
    void take_player_state(int peer, const sh::net::PlayerState& s, std::uint64_t now_ms);
    void on_flag(const std::string& name, bool value);
    void take_flags(int peer, const sh::net::Flags& f);
    // (joiner) The scene every player watches runs here now; the host's flags wait for its end (take_flags).
    bool scene_runs_here() const;
    void release_held_flags(bool scene_over);
    // The flags of coop.json's own_flags become this player's own (kept out of what the games share).
    void adopt_own_flags();
    void on_pickup(sh::hooks::Event& ev);
    void take_give(int peer, const sh::net::Give& g);
    // Hands `count` of `item` to player `to` (a partner near enough), from the Give window or coop_give.
    Result<void> hand_over(const std::string& item, int to, int count);
    // The partners near enough to hand something to now, the nearest first.
    std::vector<int> partners_in_reach() const;
    void take_event_start(int peer, const sh::net::EventStart& e);
    void take_scene_skip(int peer, const sh::net::SceneSkip& s);
    void take_effects(int peer, const sh::net::Effects& m);
    void effects_frame();
    void take_player_hit(int peer, const sh::net::PlayerHit& h);
    void take_player_struck(int peer, const sh::net::PlayerHit& h);
    void take_pickup(int peer, const sh::net::Pickup& p);
    void pickup_frame();
    // The partners as the story gates see them: every living one on this map within `radius` of this player.
    bool everyone_here(std::int32_t radius) const;
    void scene_frame();
    bool gate(int event, int sys_state, int param);
    void run_pending_events();
    void enemies_frame(std::uint64_t now_ms);
    void take_enemies(int peer, const sh::net::EnemyStates& e, std::uint64_t now_ms);
    void take_enemy_hit(int peer, const sh::net::EnemyHit& h);
    void note_hurt(int slot, const std::string& chara, int player);
    void pick_owner(SharedEnemy& e, const sh::entities::Vec3& pos, std::uint64_t now_ms);
    void collide_with_partners();
    void pushed_by_partners(const sh::entities::Vec3& me, const std::string& map, std::uint64_t now);
    void overlap_frame(const sh::entities::Vec3& me, const std::string& map);
    void checksum_frame();
    void take_checksum(int peer, const sh::net::Checksum& c);
    // A cheat another player's console did to this game (coop_debug.cpp); the host passes on those for others.
    void take_cheat(int peer, const sh::net::Cheat& c);
    // coop_status in play: each player's place, health and whom he watches, and the flags' checksums.
    std::string debug_describe() const;
    void send_full_flags(int peer);
    void on_death();
    void take_down(int peer, const sh::net::PlayerDown& d);
    // What fallen players left lying (net::Drops): the host places them, every game shows them as world pickups.
    struct Drop {
        std::string map;
        std::string item;
        int count = 0;
        std::int32_t x = 0, y = 0, z = 0;
        int flag = 0;          // its CoopDrop flag: set when a player took it
        bool failed = false;   // the pickup registry refused it on this map (logged once)
    };
    std::vector<Drop> drops_;
    void take_drops(int peer, const sh::net::Drops& d);
    void place_drops(sh::net::Drops d);
    void add_drops(const sh::net::Drops& d);
    void send_drops(int peer);
    void drops_frame();
    void take_revive(int peer, const sh::net::Revive& r);
    void revive_here();
    void give_kit();
    void draw_partner_bodies(std::vector<const void*>& lights);
    void overlay();
    std::string local_map() const;
    std::uint32_t flags_crc() const;
    std::string glb_of(const std::string& character) const;
    void notice(const char* key, const std::string& value = {});
    // The host's Start waits for every joiner to say he is ready: refused, with a notice naming who is not.
    Result<void> everyone_ready();

    Phase phase_ = Phase::Off;
    bool hosting_ = false;
    std::unique_ptr<sh::net::NetSession> net_;
    std::unique_ptr<MasterClient> master_;
    std::unique_ptr<MasterClient> browser_;   // the public list while searching
    std::uint64_t browser_unseen_ms_ = 0;     // since when no menu shows the browser (0: one does)
    std::string browse_source_ = "internet";  // "internet", "lan" or "all" (coop_search)
    std::string browse_query_;
    std::string browser_error_;  // the master could not even be asked
    std::uint64_t browse_since_ms_ = 0;
    std::unique_ptr<sh::net::StunPinger> pinger_;
    std::vector<std::string> pinged_;  // the relay ids the pinger measures
    // Create's choices: the room's name, its password (host) or the one typed (joiner), the save it begins from.
    std::string room_name_;
    std::string password_;
    std::string password_salt_;
    std::optional<sh::net::Digest> password_key_;
    int requested_max_ = 0;  // 0: coop.json's max_players
    std::string host_save_;
    std::string picked_save_;
    bool pick_pending_ = false;
    std::uint64_t pick_since_ms_ = 0;
    std::string shown_name_;  // a joiner's own name as the host numbered it
    enum class Pending { None, HostLobby, Join };
    Pending pending_ = Pending::None;
    std::unique_ptr<sh::net::RouteSource> pending_source_;
    std::uint64_t pending_since_ms_ = 0;
    bool join_requested_ = false;
    std::string code_;
    std::string next_code_;
    std::string lobby_id_ = "direct";
    std::string address_;
    // Connect by address: the password typed for it, the salt each host asked a password with (its PasswordRequired),
    // and a join to try again with the password once its salt arrived.
    std::string join_password_;
    std::map<std::string, std::string> address_salts_;
    std::string retry_address_;
    std::string error_;
    std::uint16_t port_ = 0;
    bool listed_ = false;
    std::string relay_ = "auto";
    std::string room_relay_;    // the relay the host's room named on the master ("auto": the lowest ping)
    int sent_host_ping_ = -1;   // the host's ping to it as last told to the master
    bool host_pinged_ = false;  // the host measured its relays once
    int checks_ = 0, checks_matched_ = 0, repairs_ = 0;  // the host's checksums a joiner compared
    // The flags' checksums as last heard (coop_status): the host's (a joiner), each joiner's answer (the host).
    std::optional<std::uint32_t> host_flags_crc_;
    std::map<int, std::uint32_t> peer_flags_crc_;
    // coop_flags_diff: a joiner asked the host's whole set; the flags that differed when it came, and when.
    bool flags_diff_asked_ = false;
    std::string flags_diff_;
    std::uint64_t flags_diff_ms_ = 0;
    std::string notice_text_;  // the newest notice, on screen for a few seconds
    // A session that ended under a game in progress sends the player back to the title; why, shown once it is there.
    std::string title_notice_;
    std::uint64_t notice_ms_ = 0;
    std::uint64_t lobby_sent_ms_ = 0;
    // (Joiner) Since when the host is silent past host_silent_ms (0: he is heard), and the seconds the screen shows.
    std::uint64_t host_lost_ms_ = 0;
    int host_seconds_left_ = 0;
    // (Joiner) When the seat file was last written (0: there is none of this session), and whether the title looked
    // for one at this start.
    std::uint64_t seat_written_ms_ = 0;
    bool seat_checked_ = false;

    // The lobby.
    std::string name_;
    std::string character_;
    bool ready_ = false;
    int local_index_ = 0;
    int max_players_ = 4;
    int difficulty_ = 0;
    std::string story_;
    std::string start_map_;
    bool from_save_ = false;  // the session began from the host's save: no starting kit for what the save holds
    // The host's save as a joiner receives it (Start names it by its blob id).
    struct Snapshot {
        std::uint32_t id = 0;
        std::uint32_t size = 0;
        sh::net::Digest hash{};
        std::string bytes;
    };
    Snapshot snapshot_;
    bool allow_cheats_ = false;
    // The host's lobby choices: who skips a scene every player watches, and whether partners hurt each other.
    sh::net::SkipMode skip_mode_ = sh::net::SkipMode::Host;
    bool friendly_fire_ = false;
    int friendly_fire_percent_ = 10;    // the room's, from coop.json until the host picks another
    int monster_health_percent_ = 100;  // the room's: every monster of the game is set up with it
    int revive_health_percent_ = 50;    // the room's: the health a revived player gets up with
    std::map<int, Partner> partners_;
    // (Host) Players whose old link gave its place up to the same game come back (admit): their links' Left events,
    // still to come, are no news.
    std::set<int> replaced_;

    // Finding games.
    std::unique_ptr<sh::net::LanAnnouncer> announcer_;
    std::unique_ptr<sh::net::LanScanner> scanner_;

    // Play.
    bool world_attached_ = false;
    bool kit_given_ = false;
    bool wears_model_ = false;
    std::string worn_model_;  // the as_player model this player wears (empty: Harry's own)
    std::string worn_portrait_;  // Harry's portrait path while the worn character's stands in for it ("" none)
    bool dead_ = false;
    // Every player is down (or the last living one left): the game over runs for all, and its end ends the session.
    bool all_down_ = false;
    // A game everyone lost went back to the room's lobby (cleared by the next start), when the lobby's screen began to
    // open by itself, and the session's last save point the host continues from ("" none: a new game).
    bool lost_ = false;
    std::uint64_t lobby_menu_since_ms_ = 0;
    std::string checkpoint_;
    bool game_over_again_ = false;  // the game over was asked for once more (world_frame)
    bool closing_screen_ = false;  // he is dying under a screen, which was asked to close
    // A dead player watches a living partner: whom, and where he fell (what the others are told while he is out).
    static constexpr int kWatchingNobody = 1000;  // out, and no living partner on this map to watch
    int watching_ = -1;
    std::uint64_t died_ms_ = 0;
    // A player who is out looks at the watched partner's inventory: his own slots wait here meanwhile.
    bool viewing_ = false;
    std::vector<sh::game::SaveItem> view_kept_;
    std::uint8_t view_kept_count_ = 0;
    std::int32_t view_kept_weapon_ = 0;
    sh::net::PlayerState fallen_;
    int spectate_sent_ = -2;                 // whom the host was told this player watches (-1 none, -2 not yet)
    std::map<int, int> spectating_;          // (host) the player each player who is out watches
    std::map<int, std::uint16_t> watchers_sent_;  // (host) each player's watchers as he was told them
    std::uint16_t watchers_ = 0;             // the players watching this one (bit i: player i)
    sh::coop::ViewSender view_sender_;
    sh::coop::ViewTrack watched_view_;       // the view of the partner this player watches
    int camera_on_ = -1;                     // whom the spectator's camera was last put at
    std::uint8_t watched_mode_ = 0;          // its kind (shared_view.h view_mode) as drawn this frame
    // The shared scene whose text the watched partner shows and its pages there (CameraView scene_event,
    // scene_pages), with his clock of the view that told it and this game's clock when it came.
    struct WatchedPages {
        int player = -1;
        std::uint16_t event = sh::net::kNoScene;
        int pages = 0;
        std::uint32_t at_ms = 0;
        std::uint64_t heard_ms = 0;
    };
    WatchedPages watched_pages_;
    std::uint32_t pages_sent_ = 0xFFFFFFFFu;  // this player's scene event and pages as his watchers were last told
    // coop_status: the views this player sent (the cuts among them, their bytes) and took.
    std::uint64_t views_sent_ = 0, view_cuts_sent_ = 0, view_bytes_sent_ = 0, views_taken_ = 0;
    std::optional<sh::net::PlayerState> last_state_;  // what the others were told last, repeated under a menu
    bool applying_remote_ = false;
    // A flag a partner's change set here comes back through the frame's flag compare; that echo is not sent again (two
    // changes crossing on the wire would otherwise bounce between the games for good). Bit -> value and when.
    std::map<int, std::pair<bool, std::uint64_t>> remote_flags_;
    std::vector<sh::hooks::Token> hook_tokens_;
    std::uint32_t last_pose_tick_ = 0;
    std::uint32_t last_enemy_tick_ = 0;
    std::uint32_t last_checksum_tick_ = 0;
    std::set<int> local_flags_;  // pickup flags of items each player takes for himself
    std::vector<sh::net::FlagChange> flag_out_;
    struct PendingEvent {
        std::string map;
        int event = 0;
        std::uint64_t until_ms = 0;
        int by = -1;               // the player whose trigger started it
        bool sequel = false;       // a scene's second part (net::kSceneSequel): runs when this game's first part ended
        std::uint64_t got_ms = 0;  // when the start arrived
        // Where the starter stood when the start arrived: a starter who is far from there right after it was placed
        // by the event's own script (a warp), which then places this player too.
        bool starter_known = false;
        std::int32_t starter_x = 0, starter_z = 0;
        bool door_run = false;  // the door its start needs was gone through here (see run_pending_events)
    };
    // The room doors (map, event) this game's player went through in this game: an event that needs one of them
    // takes a player who did not go through it first.
    std::set<std::pair<std::string, int>> passed_doors_;
    void queue_started_event(const std::string& map, int event, int by);
    // The room door (its event) whose flag `event` needs and that this player did not go through himself, -1 none.
    int door_needed(const std::string& map, int event) const;
    std::deque<PendingEvent> pending_events_;
    // (Host) events on maps he is not on that he started for the players there, until when a request again is the
    // same start.
    std::map<std::pair<std::string, int>, std::uint64_t> forwarded_events_;
    // Whether this game's player may turn the pages of the shared scene on `map` and skip it for everyone: the host
    // when he watches it, anyone when the room says so or when the host is not on that map.
    bool leads_scene(const std::string& map) const;
    std::set<int> allowed_events_;  // events the host started that this game runs now (the gate lets them through)
    // The scene every player watches now (a gathered event) and a skip of it the host sent, kept until this game's
    // script has reached the host's step.
    struct SharedScene {
        std::string map;
        int event = -1;
        bool running = false;  // its script has run here (the event state was seen)
        int pages = 0;         // the pages its text turned here
        int target = 0;        // the page every player's text goes on to (the furthest asked for)
        bool followed = false;  // (a player who is out) its text follows the watched partner's pages now
    };
    std::optional<SharedScene> scene_;
    std::vector<sh::net::Flags> held_flags_;  // (joiner) the host's flags that came while the scene ran here
    std::uint64_t held_since_ms_ = 0;
    bool releasing_held_ = false;
    // The gathered scene whose script last returned to play here, and when (a scene in two parts: see gate()).
    struct EndedScene {
        std::string map;
        int event = -1;
        std::uint64_t at_ms = 0;
    };
    std::optional<EndedScene> ended_scene_;
    std::optional<EndedScene> sequel_ran_;  // (joiner) a scene's second part this game started itself
    std::optional<sh::net::SceneSkip> skip_in_;
    int skip_taken_step_ = -1;  // (joiner) the step at which the host's skip was last given to this game's script
    std::optional<sh::net::SceneSkip> page_in_;  // a page of a shared scene asked for before its scene began here
    int skip_sent_step_ = -1;      // the host's last skip sent for this scene (a script asks more than once a frame)
    int skip_asked_step_ = -1;     // (joiner) the step his own skip was last sent to the host at
    bool skip_requested_ = false;  // sh.coop.skip_scene(): the host's next skip query says yes
    std::map<std::string, sh::coop::EventPlay, std::less<>> script_event_play_;  // sh.coop.set_event_play
    // Where this game's player stood after the last collision step (players cannot walk into each other).
    bool has_last_spot_ = false;
    bool was_in_scene_ = false;
    std::uint64_t follow_ms_ = 0;  // when a player who is out last went after the others to their map  // a scene, a screen or a map change held play the frame before
    std::int32_t last_x_ = 0, last_z_ = 0;
    std::string last_map_;
    // The flags a new game of the session starts with, set by the game when it wipes the save (Link::new_game_flags):
    // a late joiner's copy of the host's words and his own flags, or the base story's done flags.
    std::vector<std::uint32_t> start_words_;
    std::vector<std::uint32_t> start_own_;
    bool start_story_flags_ = false;
    std::uint64_t wait_notice_ms_ = 0;
    std::map<int, SharedEnemy> enemies_;  // by NPC slot
    // A partner's blow this player takes now (friendly fire): his facing and when, until Harry's script reacts.
    int blow_yaw_ = -1;
    std::uint64_t blow_ms_ = 0;
    // What this player's body did since the last frame (sounds, his gun's flash, bullet marks), sent once a frame.
    std::vector<sh::net::Effect> effects_out_;
    // The paper map pages as the partners last heard of them (every player holds the pages any of them found).
    std::uint32_t paper_maps_sent_ = 0;
    // The monsters killed for good this game told or heard of (Flags::enemies_dead), a word per map number.
    std::vector<std::uint32_t> enemies_dead_known_;
    bool note_enemies_dead();
    bool take_enemies_dead(int peer, const std::vector<std::uint32_t>& dead);
    // The saved map variables as the partners last heard of them (Flags::map_vars); a joiner tells his changes only
    // once he took the host's values.
    MapVarSync map_vars_;
    void take_map_vars(int peer, const std::vector<sh::net::MapVarChange>& vars);
    // This player's pickup whose question is open (the others see a ghost of the item), and the items others take
    // now: by flag bit, who and since when.
    struct OwnPickup {
        int flag = -1;
        std::string item;
        bool sent = false;
        int clearance = 1;  // pickup_clearance: 0 while a joiner waits for the host's word, -1 refused
        std::uint64_t asked_ms = 0;
    };
    OwnPickup own_pickup_;
    // The host's word on items taken once that a player reaches for: by pickup flag, who holds it (the first whose
    // pickup the host heard; until his Took or Left).
    struct PickupClaim {
        int player = 0;
        std::uint64_t since_ms = 0;
    };
    std::map<int, PickupClaim> pickup_claims_;
    struct Ghost {
        int player = 0;
        std::uint64_t since_ms = 0;
    };
    std::map<int, Ghost> ghosts_;
    // A partner who dropped out of the game: what he had (by his game's id, else his name), given back when he comes
    // again.
    Dropped dropped_;
    std::optional<std::int32_t> restore_health_;  // (joiner) his health as the host kept it, set once he plays
    std::string enemies_map_;
    std::uint32_t repair_requested_tick_ = 0;
    std::uint64_t last_flag_sent_ms_ = 0;
    bool start_sync_ = false;  // a joiner asked for the host's flags at the start and waits for them
    // A player who joined a game in progress: where he arrives (on the host) and what he is given.
    bool late_ = false;
    std::vector<sh::net::KitEntry> late_kit_;
    std::int32_t late_x_ = 0, late_z_ = 0;
    std::int16_t late_yaw_ = 0;
    // The inventory a joiner last told the host, and what a loaded save gives back (host: by player name; joiner:
    // the items waiting for his game to start).
    std::vector<sh::net::KitEntry> sent_items_;
    std::int32_t sent_health_ = -1;
    std::uint64_t last_inventory_ms_ = 0;
    std::map<std::string, sh::coop::SavedPartner, std::less<>> restore_;
    std::optional<std::vector<sh::net::KitEntry>> restore_items_;
    bool lobby_closed_ = false;  // the host closed the lobby (Lobby Settings): no new players
    // The players the host banned for the room's life (docs/coop/security.md): by the id each game keeps in its
    // config, and by the address of a direct or LAN join.
    struct Ban {
        std::string name, id, address;
    };
    std::vector<Ban> bans_;
    std::string give_item_;  // the item the Give window offers ("" no window)
    bool screen_refresh_ = false;  // the open item screen shows the slots again once its animation is over
    // Mods from the host: what the host serves to each guest, and what this joiner fetches.
    std::map<int, std::unique_ptr<ModServe>> mod_serves_;
    std::unique_ptr<ModFetch> fetch_;
    std::vector<sh::net::ModInfo> own_mods_;  // the host's, as its Hello compares them
    std::uint32_t next_blob_ = 0;
    bool rejoin_checked_ = false;
    // A start with a session's mods joins again: the lobby it comes back to, and whether its screen is open yet.
    struct Rejoin {
        std::string character;
        bool ready = false;
        std::uint64_t since_ms = 0;
        bool menu_open = false;
    };
    std::optional<Rejoin> rejoin_;
    // The player's own mod registry while a session runs the host's mods switched to without a restart.
    std::optional<sh::mods::RegistryConfig> own_mods_config_;
    // A joiner runs at the host's pace while the session lasts (engine/coop/coop_pace.h).
    sh::coop::PaceOverride pace_;
    // The running game's settings, for this run only.
    static sh::coop::PaceStore config_pace();
};

Session& session();
// The colour of a character's name (chat, markers): the hue of his map arrow, light (coop.json map_hue).
sh::overlay::Color character_colour(const std::string& character, float alpha);

}  // namespace sh::features::coop
